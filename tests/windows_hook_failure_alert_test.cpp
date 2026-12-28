#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cassert>
#include <string>
#include <cstdio>
#include "../native/tooling/spotify_hook_discovery.h"
#include "../native/tooling/hook_init_state.h"
#include "fixtures/decoded_output_image.h"
static bool show_real_popup=false;
static BOOL CALLBACK CloseThreadPopup(HWND window,LPARAM) {
    PostMessageW(window,WM_COMMAND,IDOK,0);return TRUE;
}
static DWORD WINAPI CloseTestPopup(void* thread) {
    Sleep(8000);
    EnumThreadWindows(DWORD(reinterpret_cast<ULONG_PTR>(thread)),CloseThreadPopup,0);
    return 0;
}
static bool fail_dispatch=false;
static unsigned alerts=0;
static std::wstring last_alert;
static int WINAPI CaptureAlert(HWND,LPCWSTR text,LPCWSTR title,UINT flags) {
    assert(std::wstring(title)==L"Floggfy compatibility warning");
    assert(flags&MB_ICONWARNING);++alerts;last_alert=text;
    if(show_real_popup) {
        const auto closer=CreateThread(nullptr,0,CloseTestPopup,reinterpret_cast<void*>(ULONG_PTR(GetCurrentThreadId())),0,nullptr);assert(closer);CloseHandle(closer);
        std::printf("Showing bad-search popup in test process %lu\n",GetCurrentProcessId());std::fflush(stdout);
        return MessageBoxW(nullptr,text,L"Floggfy bad-hook search test",flags);
    }
    return IDOK;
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
int main(int argc,char** argv) {
    using namespace hooks::compatibility;
    if(argc==2) {
        if(std::string(argv[1])=="--startup-alerted") {
            startup::alert_launched.store(true);
            Snapshot failed;failed.requested[0]=true;failed.status[0]=Status::Unsupported;
            PollHookFailures(failed,0);PollHookFailures(failed,1000);
            assert(!alerts);return 0;
        }
        assert(std::string(argv[1])=="--bad-search"||std::string(argv[1])=="--show-bad-search");
        show_real_popup=std::string(argv[1])=="--show-bad-search";
        for(bool current:{false,true}) {
            auto data=hook_discovery_fixture::MappedImage(current);
            spotify::DecodedOutputTarget target{};
            assert(spotify::DiscoverDecodedOutputTarget(data.data(),data.size(),target)==spotify::DiscoveryResult::Found);
            // Corrupt the actual searched signature, not a compatibility flag.
            data[hook_discovery_fixture::kDecoder]^=0xff;
            hooks::InitController hook(0,Hook::AudioCapture);assert(hook.TryBegin(0));
            const auto result=spotify::DiscoverDecodedOutputTarget(data.data(),data.size(),target);
            assert(result==spotify::DiscoveryResult::MissingTarget&&!target.rva&&!target.caller_rva&&!target.decoder_offset);
            hook.MarkUnsupported();
            assert(Read()[size_t(Hook::AudioCapture)]==Status::Unsupported);
        }
        Snapshot failed;failed.requested[size_t(Hook::AudioCapture)]=true;failed.status=Read();
        PollHookFailures(failed,0);assert(alerts==0);
        PollHookFailures(failed,1000);assert(alerts==1);
        assert(last_alert.find(L"Audio capture: failed")!=last_alert.npos);
        PollHookFailures(failed,2000);assert(alerts==1);
        std::puts("PASS: bad legacy/current hook search data rejects targets and dispatches one compatibility alert");
        return 0;
    }
    assert(argc==1);
    Snapshot snapshot;snapshot.requested.fill(true);snapshot.status.fill(Status::Active);
    PollHookFailures(snapshot,0);assert(!alerts);
    snapshot.status[0]=Status::Unsupported;
    PollHookFailures(snapshot,1);assert(!alerts);
    fail_dispatch=true;PollHookFailures(snapshot,1001);assert(!alerts);
    fail_dispatch=false;PollHookFailures(snapshot,1002);assert(alerts==1);
    assert(last_alert.find(L"Audio capture: failed")!=last_alert.npos);
    assert(last_alert==L"Floggfy " FLOGGFY_VERSION_W L"\r\nHook Status Alert\r\n\r\nAudio capture: failed\r\n");
    snapshot.status.fill(Status::Unsupported);PollHookFailures(snapshot,999999);assert(alerts==1);
}
