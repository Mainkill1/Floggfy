#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cassert>
#include <string>
static bool fail_dispatch=false;
static unsigned alerts=0;
static std::wstring last_alert;
static int WINAPI CaptureAlert(HWND,LPCWSTR text,LPCWSTR title,UINT flags) {
    assert(std::wstring(title)==L"Floggfy compatibility warning");
    assert(flags&MB_ICONWARNING);++alerts;last_alert=text;return IDOK;
}
static HANDLE WINAPI DispatchAlert(LPSECURITY_ATTRIBUTES,SIZE_T,LPTHREAD_START_ROUTINE entry,LPVOID value,DWORD,LPDWORD) {
    if(fail_dispatch)return nullptr;
    const auto event=CreateEventW(nullptr,FALSE,FALSE,nullptr);
    if(event)entry(value);
    return event;
}
#define MessageBoxW CaptureAlert
#define CreateThread DispatchAlert
#include "../native/ui/hook_failure_alert.cpp"
#undef MessageBoxW
#undef CreateThread
int main() {
    using namespace hooks::compatibility;
    Snapshot snapshot;snapshot.requested.fill(true);snapshot.status.fill(Status::Active);
    PollHookFailures(snapshot,0);assert(!alerts);
    snapshot.status[0]=Status::Unsupported;
    PollHookFailures(snapshot,1);assert(!alerts);
    fail_dispatch=true;PollHookFailures(snapshot,1001);assert(!alerts);
    fail_dispatch=false;PollHookFailures(snapshot,1002);assert(alerts==1);
    assert(last_alert.find(L"Audio capture (saves local audio): Unsupported")!=last_alert.npos);
    assert(last_alert.find(L"Console bridge (receives metadata and playlists): Active")!=last_alert.npos);
    for(const auto& description:descriptions)assert(last_alert.find(description)!=last_alert.npos);
    snapshot.status.fill(Status::Unsupported);PollHookFailures(snapshot,999999);assert(alerts==1);
}
