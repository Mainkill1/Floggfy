#pragma once
#include <windows.h>
#include <cwchar>
namespace startup {
enum class StartupWait { Ready,Exited,TimedOut,Failed };
inline StartupWait WaitForStartup(HANDLE ready,HANDLE process,DWORD timeout,DWORD* exit_code=nullptr) noexcept {
  if(exit_code)*exit_code=STILL_ACTIVE;
  if(!ready||!process)return StartupWait::Failed;
  HANDLE handles[]={process,ready};
  const auto result=WaitForMultipleObjects(2,handles,FALSE,timeout);
  if(result==WAIT_OBJECT_0) {
    if(exit_code&&!GetExitCodeProcess(process,exit_code))*exit_code=ERROR_DLL_INIT_FAILED;
    return StartupWait::Exited;
  }
  if(result==WAIT_OBJECT_0+1)return StartupWait::Ready;
  return result==WAIT_TIMEOUT?StartupWait::TimedOut:StartupWait::Failed;
}
inline void ReadyName(DWORD pid,wchar_t (&name)[80]) {
  swprintf(name,80,L"Local\\FloggfyStartupReady-%lu",pid);
}
// Created outside DllMain and retained for the process lifetime so a launcher
// can observe readiness even when the normal adjacent-DLL path already worked.
inline void SignalReady() {
  wchar_t name[80]{};ReadyName(GetCurrentProcessId(),name);
  static HANDLE ready=CreateEventW(nullptr,TRUE,FALSE,name);
  if(ready)SetEvent(ready);
}
}
