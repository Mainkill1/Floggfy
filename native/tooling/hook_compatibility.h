#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <string>

namespace hooks::compatibility {
enum class Hook : unsigned {
    AudioCapture,PlaybackIdentity,AppObserver,DisplayGetter,LoadGetter,ConsoleBridge,
    Loading,LoadEnd,LoadStart,Menu,Submenu,Telemetry,TelemetryHandler,TelemetryResource,
    TelemetryBefore,Updates,Network,ProcessLaunch,Connectivity,ConnectMessages,QueueExit,Count
};
enum class Status : unsigned char {Waiting,Installing,Active,Unsupported,Retrying};
constexpr size_t count=size_t(Hook::Count);
inline constexpr std::array<const wchar_t*,count> hook_names{{
    L"Audio capture",
    L"Playback identity",
    L"App observer",
    L"Display handler",
    L"Load handler",
    L"Console bridge",
    L"Page loading",
    L"Page loaded",
    L"Page navigation",
    L"Menu creation",
    L"Menu construction",
    L"URL requests",
    L"Request handler",
    L"Resource handler",
    L"Before-load handler",
    L"Update protection",
    L"Network controls",
    L"Process launch",
    L"Network compatibility",
    L"Connect diagnostics",
    L"Telemetry exit cleanup"
}};
inline std::array<std::atomic<Status>,count> states{};
inline void Publish(Hook hook,Status status) noexcept {
    if(size_t(hook)<count)states[size_t(hook)].store(status,std::memory_order_release);
}
inline std::array<Status,count> Read() noexcept {
    std::array<Status,count> result{};
    for(size_t i=0;i<count;++i)result[i]=states[i].load(std::memory_order_acquire);
    return result;
}
struct Snapshot {
    std::array<Status,count> status{};
    std::array<bool,count> requested{};
};
inline bool ProcessLaunchRequested(int child_mode,bool launcher_load,bool updates,bool crash_reports,bool local_dumps) noexcept {
    return child_mode==2||(child_mode==1&&launcher_load)||updates||crash_reports||local_dumps;
}
// A recovered/transient failure must not announce that the client is unsupported.
// Pending hooks can legitimately wait for a browser/menu and do not time out.
class AlertPolicy {
    bool shown_=false;
    std::array<bool,count> failing_{};
    std::array<std::uint64_t,count> since_{};
public:
    bool Ready(const Snapshot& snapshot,std::uint64_t now) noexcept {
        if(shown_)return false;
        bool ready=false;
        for(size_t i=0;i<count;++i) {
            const auto status=snapshot.status[i];
            if(snapshot.requested[i]&&status==Status::Installing)continue;
            if(!snapshot.requested[i]||(status!=Status::Unsupported&&status!=Status::Retrying)) {
                failing_[i]=false;continue;
            }
            if(!failing_[i]||now<since_[i]){failing_[i]=true;since_[i]=now;}
            if(now-since_[i]>=(status==Status::Unsupported?1000u:10000u))ready=true;
        }
        return ready;
    }
    void MarkShown() noexcept {shown_=true;}
};
inline std::wstring Report(const Snapshot& snapshot,const wchar_t* version) {
    std::wstring text=L"Floggfy ";text+=version;text+=L"\r\nHook Status Alert\r\n\r\n";
    for(size_t i=0;i<count;++i) {
        if(!snapshot.requested[i]||(snapshot.status[i]!=Status::Unsupported&&snapshot.status[i]!=Status::Retrying))continue;
        text+=hook_names[i];text+=L": failed\r\n";
    }
    return text;
}
}
