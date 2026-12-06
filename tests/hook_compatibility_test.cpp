#include "../native/tooling/hook_compatibility.h"
#include "../native/tooling/hook_init_state.h"
#include <cassert>
#include <cstdio>
using namespace hooks::compatibility;
int main() {
    assert(!ProcessLaunchRequested(0,false,false,false,false));
    assert(!ProcessLaunchRequested(1,false,false,false,false));
    assert(ProcessLaunchRequested(1,true,false,false,false));
    assert(ProcessLaunchRequested(2,false,false,false,false));
    assert(ProcessLaunchRequested(0,false,true,false,false));
    assert(ProcessLaunchRequested(0,false,false,true,false));
    assert(ProcessLaunchRequested(0,false,false,false,true));
    Snapshot snapshot;snapshot.requested.fill(true);snapshot.status.fill(Status::Active);
    AlertPolicy policy;
    assert(!policy.Ready(snapshot,0)&&!policy.Ready(snapshot,999999));
    snapshot.status[size_t(Hook::AudioCapture)]=Status::Waiting;
    assert(!policy.Ready(snapshot,1000000));
    snapshot.status[size_t(Hook::AudioCapture)]=Status::Unsupported;
    assert(!policy.Ready(snapshot,1000001));
    assert(policy.Ready(snapshot,1001001));
    const auto text=Report(snapshot,L"1.4.3");
    assert(text==L"Floggfy 1.4.3\r\nHook Status Alert\r\n\r\nAudio capture: failed\r\n");
    snapshot.status[size_t(Hook::ConsoleBridge)]=Status::Retrying;
    assert(Report(snapshot,L"1.4.3")==L"Floggfy 1.4.3\r\nHook Status Alert\r\n\r\nAudio capture: failed\r\nConsole bridge: failed\r\n");
    policy.MarkShown();assert(!policy.Ready(snapshot,9999999));
    AlertPolicy disabled;
    snapshot.requested.fill(false);snapshot.status.fill(Status::Unsupported);
    assert(!disabled.Ready(snapshot,0)&&!disabled.Ready(snapshot,9999999));
    assert(Report(snapshot,L"1.4.3")==L"Floggfy 1.4.3\r\nHook Status Alert\r\n\r\n");
    AlertPolicy retry;
    snapshot.requested.fill(true);snapshot.status.fill(Status::Active);
    snapshot.status[0]=Status::Retrying;
    assert(!retry.Ready(snapshot,10)&&!retry.Ready(snapshot,10009));
    snapshot.status[0]=Status::Active;assert(!retry.Ready(snapshot,10010));
    snapshot.status[0]=Status::Retrying;
    assert(!retry.Ready(snapshot,10011)&&retry.Ready(snapshot,20011));
    AlertPolicy repeated;
    assert(!repeated.Ready(snapshot,0));
    snapshot.status[0]=Status::Installing;assert(!repeated.Ready(snapshot,5000));
    snapshot.status[0]=Status::Retrying;assert(repeated.Ready(snapshot,10000));
    // InitController publishes the actual lifecycle, including retries and a
    // permanent failure, without changing ordinary unnamed controllers.
    hooks::InitController controller(1000,Hook::AudioCapture);
    assert(controller.TryBegin(0));assert(Read()[0]==Status::Installing);
    controller.Retry(0);assert(Read()[0]==Status::Retrying);
    assert(controller.TryBegin(1000));controller.Activate();assert(Read()[0]==Status::Active);
    controller.MarkUnsupported();assert(Read()[0]==Status::Unsupported);
    std::puts("PASS: hook lifecycle reporting, per-hook failure grace, disabled/pending isolation and one alert per session");
}
