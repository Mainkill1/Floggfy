#include "telemetry_crash.h"
#include "../tooling/windows_last_error.h"
#include "../tooling/spotify_child_process.h"
#include "telemetry_crash_command.h"
#include "../vendor/minhook/include/MinHook.h"
#include <windows.h>
#include <atomic>
#include <cstring>

// Launcher child loading and crash filtering share the Kernel32 entry point.
// Spotify's core DLL can also call the KernelBase entry through an API set.
// Crashpad handler_main.cc creates its upload thread only when options.url is
// nonempty, while its local exception handler/database still initialize:
// https://chromium.googlesource.com/crashpad/crashpad/+/refs/heads/main/handler/handler_main.cc
// The installed Spotify handler's --help confirms these documented URL, database
// and initial-client-data options. This hook changes no on-disk settings.
namespace privacy {
namespace {
using CreateProcess=decltype(&CreateProcessW);
std::atomic<CreateProcess> original_create{nullptr},original_native_create{nullptr};
std::atomic<bool> requested{false},active{false},block_dumps{false};
std::atomic<std::uint64_t> sanitized{0},without_url{0},failures{0},unmatched{0},local_dumps_blocked{0};
std::wstring expected_handler,expected_spotify;
void* hook_target=nullptr;
void* native_hook_target=nullptr;
bool attempted=false,prepared=false;
startup::Failure startup_failure;
bool StartupFailed(DWORD error,const char* stage,const char* reason,const char* minhook="not-called") noexcept {
 startup_failure={stage,reason,error?error:ERROR_INVALID_DATA,minhook};return false;
}
std::wstring_view Filename(std::wstring_view path) {
 const auto slash=path.find_last_of(L"/\\");
 return slash==path.npos?path:path.substr(slash+1);
}
std::wstring LaunchExecutable(LPCWSTR application,LPCWSTR command) {
 if(application&&*application)return application;
 return command?crash_command::ExecutableArgument(command):L"";
}
bool IsCrashpadLaunch(std::wstring_view executable,LPCWSTR command) {
 return crash_command::ExactExecutable(expected_handler,executable)||
  (command&&crash_command::ExactExecutable(expected_spotify,executable)&&crash_command::EmbeddedHandler(command));
}
BOOL BlockCrashpadLaunch(win32::LastError& error) {
 ++local_dumps_blocked;
 error.value=ERROR_ACCESS_DISABLED_BY_POLICY;
 return FALSE;
}
BOOL WINAPI CreateCrashProcess(LPCWSTR application,LPWSTR command,
 LPSECURITY_ATTRIBUTES process_attributes,LPSECURITY_ATTRIBUTES thread_attributes,
 BOOL inherit,DWORD flags,LPVOID environment,LPCWSTR directory,
 LPSTARTUPINFOW startup,LPPROCESS_INFORMATION process) {
 win32::LastError error;
 std::wstring replacement;
 bool changed=false,no_url=false;
 const bool strip_urls=requested.load(std::memory_order_acquire);
 const bool suppress_dumps=block_dumps.load(std::memory_order_acquire);
 if(strip_urls||suppress_dumps){
  try{
   const auto executable=LaunchExecutable(application,command);
   if(suppress_dumps&&IsCrashpadLaunch(executable,command))return BlockCrashpadLaunch(error);
   if(strip_urls&&crash_command::ExactExecutable(expected_handler,executable)){
    if(command){
     const auto result=crash_command::StripUploadUrl(command,replacement);
     changed=result==crash_command::Rewrite::Changed;
     no_url=result==crash_command::Rewrite::Unchanged;
     if(result==crash_command::Rewrite::Invalid)++failures;
    }else no_url=true;
   }else if(strip_urls&&crash_command::ExactExecutable(L"crashpad_handler.exe",Filename(executable)))++unmatched;
  }catch(...){++failures;}
 }
 // For allowed launches, everything apart from the handler URL is forwarded,
 // including caller-owned startup/process structures and native failure codes.
 SetLastError(error.value);
 const BOOL result=spotify_child::Create(original_create.load(std::memory_order_acquire),application,changed?replacement.data():command,
  process_attributes,thread_attributes,inherit,flags,environment,directory,startup,process);
 error.value=GetLastError();
 if(result){if(changed)++sanitized;else if(no_url)++without_url;}
 return result;
}
BOOL WINAPI CreateNativeCrashProcess(LPCWSTR application,LPWSTR command,
 LPSECURITY_ATTRIBUTES process_attributes,LPSECURITY_ATTRIBUTES thread_attributes,
 BOOL inherit,DWORD flags,LPVOID environment,LPCWSTR directory,
 LPSTARTUPINFOW startup,LPPROCESS_INFORMATION process) {
 win32::LastError error;
 try {
  if(IsCrashpadLaunch(LaunchExecutable(application,command),command))return BlockCrashpadLaunch(error);
 }catch(...){++failures;}
 SetLastError(error.value);
 const BOOL result=original_native_create.load(std::memory_order_acquire)(application,command,
  process_attributes,thread_attributes,inherit,flags,environment,directory,startup,process);
 error.value=GetLastError();
 return result;
}
bool QueueLaunchHook(FARPROC address,CreateProcess detour,void*& target,std::atomic<CreateProcess>& entry,const char* name) {
 if(!address)return StartupFailed(ERROR_PROC_NOT_FOUND,"export",name);
 void* candidate=nullptr;
 static_assert(sizeof(address)==sizeof(candidate));
 std::memcpy(&candidate,&address,sizeof(candidate));
 void* trampoline=nullptr;
 auto status=MH_CreateHook(candidate,reinterpret_cast<void*>(detour),&trampoline);
 if(status!=MH_OK)return StartupFailed(ERROR_INVALID_FUNCTION,"hook-create",name,MH_StatusToString(status));
 CreateProcess original=nullptr;
 static_assert(sizeof(original)==sizeof(trampoline));
 std::memcpy(&original,&trampoline,sizeof(original));
 entry.store(original,std::memory_order_release);
 target=candidate;
 status=MH_QueueEnableHook(candidate);
 if(status!=MH_OK){
  MH_QueueDisableHook(candidate);MH_DisableHook(candidate);
  return StartupFailed(ERROR_DLL_INIT_FAILED,"hook-queue",name,MH_StatusToString(status));
 }
 return true;
}
void DisablePreparedLaunchHooks() noexcept {
 for(auto* target:{hook_target,native_hook_target})if(target){
  MH_QueueDisableHook(target);MH_DisableHook(target);
 }
}
}
bool PrepareCrash(bool preference,HMODULE floggfy_module,int child_mode,bool block_local_dumps) noexcept {
 win32::LastError error;
 if(attempted)return false;
 startup_failure={};
 attempted=true;requested.store(preference,std::memory_order_release);
 block_dumps.store(block_local_dumps,std::memory_order_release);
 const int mode=child_mode<0?spotify_child::ConfiguredMode(floggfy_module):child_mode;
 const bool load_children=spotify_child::Configure(floggfy_module,mode);
 try{
  bool children_required=mode==2;
  if(mode==1&&floggfy_module){
   wchar_t dll[32768]{};const auto size=GetModuleFileNameW(floggfy_module,dll,32768);
   if(!size||size>=32768)return StartupFailed(size?ERROR_FILENAME_EXCED_RANGE:GetLastError(),"child-loader","module-path");
   children_required=crash_command::ExactExecutable(L"Floggfy.dll",Filename({dll,size}));
  }
  if(children_required&&!load_children)return StartupFailed(ERROR_DLL_INIT_FAILED,"child-loader","configure-failed");
  if(!preference&&!load_children&&!block_local_dumps)return false;
  wchar_t module[32768];
  const DWORD length=GetModuleFileNameW(nullptr,module,32768);
  if(!length||length>=32768)return StartupFailed(length?ERROR_FILENAME_EXCED_RANGE:GetLastError(),"host-path","module-path");
  const std::wstring_view host(module,length);
  if(!load_children&&!crash_command::ExactExecutable(L"Spotify.exe",Filename(host)))
   return StartupFailed(ERROR_NOT_SUPPORTED,"host-path","non-spotify-host");
  const auto slash=host.find_last_of(L"/\\");
  if(slash==host.npos)return StartupFailed(ERROR_INVALID_NAME,"host-path","parent-directory");
  if(preference||block_local_dumps){
   const std::wstring folder(host.substr(0,slash+1));
   expected_handler=folder+L"crashpad_handler.exe";
   expected_spotify=folder+L"Spotify.exe";
  }
  const auto initialized=MH_Initialize();
  if(initialized!=MH_OK&&initialized!=MH_ERROR_ALREADY_INITIALIZED)
   return StartupFailed(ERROR_DLL_INIT_FAILED,"initialization","minhook",MH_StatusToString(initialized));
  const auto address=GetProcAddress(GetModuleHandleW(L"kernel32.dll"),"CreateProcessW");
  if(!QueueLaunchHook(address,CreateCrashProcess,hook_target,original_create,"kernel32.CreateProcessW"))return false;
  if(block_local_dumps){
   const auto native=GetModuleHandleW(L"KernelBase.dll");
   const auto direct=native?GetProcAddress(native,"CreateProcessW"):nullptr;
   // The native route only screens Crashpad, so an allowed launch can never
   // re-enter the launcher's child-loading path through both entry points.
   if(direct!=address&&!QueueLaunchHook(direct,CreateNativeCrashProcess,native_hook_target,original_native_create,"KernelBase.CreateProcessW")){
    DisablePreparedLaunchHooks();return false;
   }
  }
  prepared=true;return true;
 }catch(...){DisablePreparedLaunchHooks();return StartupFailed(ERROR_NOT_ENOUGH_MEMORY,"preparation","exception");}
}
void FinalizeCrash(bool applied) noexcept {
 win32::LastError error;
 if(!prepared)return;
 prepared=false;
 if(applied){active.store(true,std::memory_order_release);return;}
 // A failed shared application may have activated an earlier hook. Clear its
 // queued intent and disable it, retaining the trampoline for in-flight calls.
 DisablePreparedLaunchHooks();
 if(!startup_failure.win32_error)StartupFailed(ERROR_DLL_INIT_FAILED,"hook-apply","queued-hooks");
 active.store(false,std::memory_order_release);
}
CrashStatus GetCrashStatus() noexcept {
 const auto child=spotify_child::GetStatus();
 return {requested.load(std::memory_order_acquire),active.load(std::memory_order_acquire),
  sanitized.load(std::memory_order_relaxed),without_url.load(std::memory_order_relaxed),
  failures.load(std::memory_order_relaxed),unmatched.load(std::memory_order_relaxed),
  child.enabled&&active.load(std::memory_order_acquire),child.loaded,child.failed,child.unsupported_debug,local_dumps_blocked.load(std::memory_order_relaxed)};
}
startup::Failure StartupFailure() noexcept {return startup_failure;}
}
