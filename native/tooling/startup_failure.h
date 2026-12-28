#pragma once
#include <windows.h>
#include <atomic>

namespace startup {
// The external alert worker acknowledged the payload (or an existing alert).
// CreateProcess success alone never selects this private launcher exit code.
inline constexpr DWORD kStartupAlertExitCode=0xE0460001u;
inline std::atomic<bool> alert_launched{false};
inline bool AlertLaunched() noexcept {return alert_launched.load(std::memory_order_acquire);}
struct Failure {
    const char* stage="none";
    const char* reason="none";
    DWORD win32_error=ERROR_SUCCESS;
    const char* minhook_status="not-called";
};
// Startup failures use a synchronous local record, independent of the logger
// thread and settings lock. Ordinary callback diagnostics stay asynchronous.
void ReportFailure(HMODULE owner,const char* feature,const Failure& failure,bool stopping) noexcept;
// Returns false for StartupProtection=0; the default logs and stops Spotify.
bool HandleFailure(HMODULE owner,const char* feature,const Failure& failure) noexcept;
}
extern "C" void CALLBACK FloggfyStartupAlertW(HWND,HINSTANCE,LPWSTR,int);
