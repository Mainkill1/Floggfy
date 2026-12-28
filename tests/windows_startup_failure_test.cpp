// Synthetic child processes only; never loads or controls an installed client.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <atomic>
#include <cassert>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include "../native/tooling/async_log.h"

namespace fixture {
enum class Fault {None,Event,Thread};
static Fault fault=Fault::None;
static std::atomic<ULONGLONG> tick{1000};
static unsigned events=0,threads=0,closed_events=0,owner_lookups=0;
static HANDLE event=nullptr;
static bool Published();
static HANDLE WINAPI Event(LPSECURITY_ATTRIBUTES attributes,BOOL manual,BOOL initial,LPCWSTR name) {
 ++events;
 if(fault==Fault::Event){SetLastError(ERROR_NOT_ENOUGH_MEMORY);return nullptr;}
 event=CreateEventW(attributes,manual,initial,name);return event;
}
static HANDLE WINAPI Thread(LPSECURITY_ATTRIBUTES attributes,SIZE_T stack,LPTHREAD_START_ROUTINE entry,
                            LPVOID context,DWORD flags,LPDWORD id) {
 ++threads;
 assert(!Published()); // Producers must not observe an event before its worker exists.
 if(fault==Fault::Thread){SetLastError(ERROR_MAX_THRDS_REACHED);return nullptr;}
 return CreateThread(attributes,stack,entry,context,flags,id);
}
static BOOL WINAPI Close(HANDLE handle) {
 const bool closing_event=handle&&handle==event;
 const auto result=CloseHandle(handle);
 if(closing_event){assert(result);event=nullptr;++closed_events;SetLastError(ERROR_INVALID_HANDLE);}
 return result;
}
static ULONGLONG WINAPI Tick() {return tick.load(std::memory_order_relaxed);}
static BOOL WINAPI Owner(DWORD flags,LPCWSTR address,HMODULE* module) {
 ++owner_lookups;
 assert(flags==(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT));
 assert(address==reinterpret_cast<LPCWSTR>(&history::StartLogger));
 return GetModuleHandleExW(flags,address,module);
}
}
#define CreateEventW fixture::Event
#define CreateThread fixture::Thread
#define CloseHandle fixture::Close
#define GetTickCount64 fixture::Tick
#define GetModuleHandleExW fixture::Owner
#include "../native/tooling/async_log.cpp"
#undef GetModuleHandleExW
#undef GetTickCount64
#undef CloseHandle
#undef CreateThread
#undef CreateEventW

namespace fixture {
static bool Published(){return history::signal!=nullptr;}
static std::wstring Executable() {
 wchar_t path[32768];const auto size=GetModuleFileNameW(nullptr,path,32768);
 assert(size&&size<32768);return {path,size};
}
static DWORD Run(const std::wstring& executable,const std::wstring& arguments) {
 auto command=L"\""+executable+L"\" "+arguments;
 STARTUPINFOW startup{};startup.cb=sizeof(startup);PROCESS_INFORMATION process{};
 assert(CreateProcessW(executable.c_str(),command.data(),nullptr,nullptr,FALSE,0,nullptr,nullptr,&startup,&process));
 const auto wait=WaitForSingleObject(process.hProcess,15000);
 if(wait!=WAIT_OBJECT_0)TerminateProcess(process.hProcess,ERROR_TIMEOUT);
 DWORD code=ERROR_TIMEOUT;assert(GetExitCodeProcess(process.hProcess,&code));
 CloseHandle(process.hThread);CloseHandle(process.hProcess);
 assert(wait==WAIT_OBJECT_0);return code;
}
static int Child(bool event_failure,bool bypass) {
 // Warm the profile reader before measuring handles. No settings/logger initialization.
 assert(history::ReadStartupProtectionSetting(nullptr)==!bypass);
 (void)history::ReadLogMaxBytesSetting(nullptr);
 DWORD before=0;assert(GetProcessHandleCount(GetCurrentProcess(),&before));
 fault=event_failure?Fault::Event:Fault::Thread;
 history::StartLogger();
 assert(bypass); // Strict policy must terminate this child with ERROR_DLL_INIT_FAILED.
 assert(!history::signal&&!event&&events==1&&threads==unsigned(!event_failure));
 assert(closed_events==unsigned(!event_failure)&&owner_lookups==1);
 DWORD after=0;assert(GetProcessHandleCount(GetCurrentProcess(),&after)&&after==before);
 assert(TryAcquireSRWLockExclusive(&history::logger_start_lock));
 ReleaseSRWLockExclusive(&history::logger_start_lock);
 fault=Fault::None;
 history::StartLogger();tick=1999;history::StartLogger();
 assert(!history::signal&&events==1&&owner_lookups==1);
 tick=2000;history::StartLogger();
 assert(history::signal&&event==history::signal&&events==2&&threads==unsigned(!event_failure)+1);
 assert(history::logger_retry_at==0&&owner_lookups==1);
 history::StartLogger();
 assert(events==2&&threads==unsigned(!event_failure)+1);
 return 0;
}
}

int main(int argc,char** argv) {
 if(argc==3)return fixture::Child(std::string(argv[1])=="event",std::string(argv[2])=="bypass");
 assert(argc==1);
 const auto executable=fixture::Executable();
 const auto directory=executable.substr(0,executable.find_last_of(L'\\'));
 const auto ini=directory+L"\\SpotifyHistory.ini",log=directory+L"\\Floggfy\\Floggfy.log";
 assert(WritePrivateProfileStringW(L"Debug",L"LogLevel",L"1",ini.c_str()));
 for(bool event_failure:{true,false})for(bool bypass:{false,true}) {
  assert(WritePrivateProfileStringW(L"Misc",L"StartupProtection",bypass?L"0":L"1",ini.c_str()));
  DeleteFileW(log.c_str());
  const auto mode=std::wstring(event_failure?L"event ":L"thread ")+(bypass?L"bypass":L"strict");
  assert(fixture::Run(executable,mode)==(bypass?0u:DWORD(ERROR_DLL_INIT_FAILED)));
  std::ifstream file{std::filesystem::path(log)};
  const std::string text{std::istreambuf_iterator<char>(file),{}};
  const auto reason=event_failure?"feature=logger stage=event-create reason=CreateEventW-failed win32_error=8":
      "feature=logger stage=thread-create reason=CreateThread-failed win32_error=164";
  assert(text.find(reason)!=text.npos);
  assert(text.find(bypass?"action=continue-without-protection":"action=stop-startup")!=text.npos);
  const auto first=text.find("feature=logger");assert(first!=text.npos&&text.find("feature=logger",first+1)==text.npos);
 }
 std::puts("PASS: logger event/thread failures obey strict/bypass startup policy, retain Win32 errors, close handles and recover after bounded retry");
}
