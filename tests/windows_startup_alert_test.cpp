// Real reporting and alert IPC; only process creation and dialogs are substituted.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include "../native/tooling/startup_failure.h"
namespace fixture {
enum class Mode {Acknowledged,SpawnFailed,Unacknowledged};
static Mode mode=Mode::SpawnFailed;
static bool dll_owner=true,export_present=true,strict=false;
static unsigned spawns=0,dialogs=0;
static std::wstring ini,log,last_text;
static DWORD WINAPI Module(HMODULE module,LPWSTR path,DWORD capacity) {
    const auto size=GetModuleFileNameW(module,path,capacity);
    if(size&&size<capacity&&dll_owner) {
        auto* dot=wcsrchr(path,L'.');assert(dot&&capacity>size+1);wcscpy(dot,L".dll");
        return wcslen(path);
    }
    return size;
}
[[maybe_unused]] static FARPROC WINAPI Export(HMODULE module,LPCSTR name) {
    if(!strcmp(name,"FloggfyStartupAlertW")) {
        FARPROC result=nullptr;const auto callback=&FloggfyStartupAlertW;
        static_assert(sizeof(result)==sizeof(callback));
        if(export_present)std::memcpy(&result,&callback,sizeof(result));
        return result;
    }
    return GetProcAddress(module,name);
}
static int WINAPI Dialog(HWND,LPCWSTR text,LPCWSTR title,UINT flags) {
    ++dialogs;last_text=text;
    assert(!wcscmp(title,L"Floggfy startup protection")&&(flags&MB_SETFOREGROUND));
    assert(last_text.find(L"Feature: test protection")!=last_text.npos);
    assert(last_text.find(L"Stage: hook-create")!=last_text.npos&&last_text.find(L"Reason: fixture")!=last_text.npos);
    assert(last_text.find(L"Windows error: 1")!=last_text.npos&&last_text.find(L"MH_ERROR_ALREADY_CREATED")!=last_text.npos);
    assert(last_text.find(log)!=last_text.npos);
    if(strict)assert((flags&MB_ICONERROR)&&last_text.find(L"StartupProtection=0")!=last_text.npos);
    else assert((flags&MB_ICONWARNING)&&last_text.find(L"continuing with incomplete protection")!=last_text.npos);
    return IDOK;
}
[[maybe_unused]] static BOOL WINAPI Spawn(LPCWSTR application,LPWSTR command,LPSECURITY_ATTRIBUTES,LPSECURITY_ATTRIBUTES,
                         BOOL inherit,DWORD flags,LPVOID,LPCWSTR,LPSTARTUPINFOW,LPPROCESS_INFORMATION process) {
    ++spawns;assert(!inherit&&(flags&CREATE_BREAKAWAY_FROM_JOB));
    const auto size=wcslen(application);assert(size>12&&!_wcsicmp(application+size-12,L"rundll32.exe"));
    std::ifstream file{std::filesystem::path(log)};
    const std::string record{std::istreambuf_iterator<char>(file),{}};
    assert(record.find("feature=test protection stage=hook-create reason=fixture")!=record.npos); // Durable before handoff.
    if(mode==Mode::SpawnFailed){SetLastError(ERROR_ACCESS_DENIED);return FALSE;}
    process->hProcess=CreateEventW(nullptr,TRUE,TRUE,nullptr); // Already exited: ready must have priority.
    process->hThread=CreateEventW(nullptr,TRUE,FALSE,nullptr);assert(process->hProcess&&process->hThread);
    if(mode==Mode::Acknowledged) {
        auto* argument=wcsrchr(command,L' ');assert(argument);
        FloggfyStartupAlertW(nullptr,GetModuleHandleW(nullptr),argument+1,0);
    }
    return TRUE;
}
}
#define GetModuleFileNameW fixture::Module
#define GetProcAddress fixture::Export
#define CreateProcessW fixture::Spawn
#define MessageBoxW fixture::Dialog
#include "../native/tooling/async_log.cpp"
#undef MessageBoxW
#undef CreateProcessW
#undef GetProcAddress
#undef GetModuleFileNameW
namespace fixture {
static void Reset() {
    mode=Mode::Acknowledged;dll_owner=export_present=true;spawns=dialogs=0;last_text.clear();
    startup::alert_launched=false;
#ifndef FLOGGFY_TEST_KNOWN_FOLDER
    startup::alert_attempt=0;
#endif
}
static void Configure(bool stopping) {
    assert(WritePrivateProfileStringW(L"Misc",L"StartupProtection",stopping?L"1":L"0",ini.c_str()));
    assert(WritePrivateProfileStringW(L"Debug",L"LogLevel",L"1",ini.c_str()));
}
static bool Handle() {
    return startup::HandleFailure(GetModuleHandleW(nullptr),"test protection",{"hook-create","fixture",1,"MH_ERROR_ALREADY_CREATED"});
}
#ifndef FLOGGFY_TEST_KNOWN_FOLDER
static bool Alert() {
    return startup::TryStartupAlert(GetModuleHandleW(nullptr),"test protection",{"hook-create","fixture",1,"MH_ERROR_ALREADY_CREATED"},true);
}
#endif
static DWORD Child(const std::wstring& executable,const wchar_t* argument) {
    auto command=L"\""+executable+L"\" "+argument;
    STARTUPINFOW info{};info.cb=sizeof(info);PROCESS_INFORMATION process{};
    assert(CreateProcessW(executable.c_str(),command.data(),nullptr,nullptr,FALSE,0,nullptr,nullptr,&info,&process));
    assert(WaitForSingleObject(process.hProcess,10000)==WAIT_OBJECT_0);
    DWORD code=0;assert(GetExitCodeProcess(process.hProcess,&code));CloseHandle(process.hThread);CloseHandle(process.hProcess);return code;
}
}
int main(int argc,char** argv) {
    wchar_t path[32768]{};assert(GetModuleFileNameW(nullptr,path,32768));
    const std::wstring executable=path;auto* slash=wcsrchr(path,L'\\');assert(slash);slash[1]=0;
    fixture::ini=std::wstring(path)+L"SpotifyHistory.ini";fixture::log=std::wstring(path)+L"Floggfy\\Floggfy.log";
    if(argc==2) {
        fixture::strict=true;fixture::mode=fixture::Mode::Acknowledged;
        if(!strcmp(argv[1],"strict-failed"))fixture::mode=fixture::Mode::SpawnFailed;
        if(!strcmp(argv[1],"strict-unacknowledged"))fixture::mode=fixture::Mode::Unacknowledged;
        if(!strcmp(argv[1],"strict-exe"))fixture::dll_owner=false;
        fixture::Handle();assert(false);return 99;
    }
    assert(argc==1);fixture::Configure(false);fixture::Reset();
    assert(!fixture::Handle()&&!fixture::spawns&&!fixture::dialogs&&!startup::AlertLaunched());
    std::ifstream file{std::filesystem::path(fixture::log)};
    const std::string record{std::istreambuf_iterator<char>(file),{}};
    assert(record.find("action=continue-without-protection")!=record.npos);
#ifdef FLOGGFY_TEST_KNOWN_FOLDER
    assert(!fixture::Handle()&&!fixture::spawns&&!startup::AlertLaunched());
    fixture::Configure(true);
    assert(fixture::Child(executable,L"strict-acknowledged")==ERROR_DLL_INIT_FAILED);
    puts("PASS: isolated proxy build suppresses automatic startup alert spawning");
#else
    fixture::strict=true;
    fixture::mode=fixture::Mode::SpawnFailed;assert(!fixture::Alert());
    assert(fixture::spawns==1&&!startup::AlertLaunched());fixture::Alert();assert(fixture::spawns==1);
    fixture::Reset();fixture::mode=fixture::Mode::Unacknowledged;assert(!fixture::Alert()&&!startup::AlertLaunched());
    assert(fixture::spawns==1&&!fixture::dialogs);
    fixture::Reset();fixture::dll_owner=false;assert(!fixture::Alert()&&!fixture::spawns&&!startup::AlertLaunched());
    fixture::Reset();fixture::export_present=false;assert(!fixture::Alert()&&!fixture::spawns&&!startup::AlertLaunched());
    fixture::Reset();assert(fixture::Alert()&&startup::AlertLaunched());
    assert(fixture::spawns==1&&fixture::dialogs==1);fixture::Alert();assert(fixture::spawns==1&&fixture::dialogs==1);
    fixture::Reset();startup::ReportFailure(GetModuleHandleW(nullptr),"optional",{},false);
    assert(!fixture::spawns&&!startup::AlertLaunched());
    // Hold the actual module mutex in another thread; the receiver must acknowledge without another dialog.
    struct Held {std::wstring name;HANDLE ready,release;} held{
        startup::AlertMutexName(startup::AlertModule(GetModuleHandleW(nullptr))),CreateEventW(nullptr,TRUE,FALSE,nullptr),CreateEventW(nullptr,TRUE,FALSE,nullptr)};
    assert(held.ready&&held.release);
    const auto thread=CreateThread(nullptr,0,[](LPVOID value)->DWORD {
        auto& state=*static_cast<Held*>(value);const auto mutex=CreateMutexW(nullptr,TRUE,state.name.c_str());assert(mutex);
        SetEvent(state.ready);assert(WaitForSingleObject(state.release,5000)==WAIT_OBJECT_0);
        ReleaseMutex(mutex);CloseHandle(mutex);return 0;
    },&held,0,nullptr);assert(thread&&WaitForSingleObject(held.ready,5000)==WAIT_OBJECT_0);
    assert(fixture::Alert()&&startup::AlertLaunched()&&fixture::spawns==1&&!fixture::dialogs);
    SetEvent(held.release);assert(WaitForSingleObject(thread,5000)==WAIT_OBJECT_0);
    CloseHandle(thread);CloseHandle(held.ready);CloseHandle(held.release);
    fixture::Configure(true);
    assert(fixture::Child(executable,L"strict-acknowledged")==startup::kStartupAlertExitCode);
    assert(fixture::Child(executable,L"strict-failed")==ERROR_DLL_INIT_FAILED);
    assert(fixture::Child(executable,L"strict-unacknowledged")==ERROR_DLL_INIT_FAILED);
    assert(fixture::Child(executable,L"strict-exe")==ERROR_DLL_INIT_FAILED);
    puts("PASS: bypass logs without popups; strict alert content, durable log ordering, acknowledged exit, spawn/no-ack fallback, once-per-process and helper coalescing");
#endif
}
