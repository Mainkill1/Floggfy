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
inline constexpr std::array<const wchar_t*,count> descriptions{{
    L"Audio capture (saves local audio)",
    L"Playback identity (matches audio to tracks)",
    L"App observer (reads playback and metadata)",
    L"Display handler (finds the console bridge)",
    L"Load handler (finds page callbacks)",
    L"Console bridge (receives metadata and playlists)",
    L"Page loading (refreshes app integration)",
    L"Page loaded (injects app integration)",
    L"Page navigation (injects privacy controls)",
    L"Menu creation (adds To Disk)",
    L"Menu construction (adds Floggfy controls)",
    L"URL requests (blocks selected telemetry)",
    L"Request handler (observes browser requests)",
    L"Resource handler (filters browser resources)",
    L"Before-load handler (blocks telemetry resources)",
    L"Update protection (blocks Spotify self-updates)",
    L"Network controls (supports the offline switch)",
    L"Process launch (loads helpers and guards Crashpad)",
    L"Network compatibility (repairs connectivity reports)",
    L"Connect diagnostics (observes decoded messages)",
    L"Telemetry exit cleanup (clears queued reports)"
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
    std::wstring text=L"Floggfy ";text+=version;
    text+=L" could not attach all enabled hooks. This Spotify version may not be fully supported.\n\n";
    for(size_t i=0;i<count;++i) {
        text+=descriptions[i];text+=L": ";
        if(!snapshot.requested[i])text+=L"Disabled by settings";
        else switch(snapshot.status[i]) {
            case Status::Active:text+=L"Active";break;
            case Status::Unsupported:text+=L"Unsupported / could not attach";break;
            case Status::Retrying:text+=L"Failed; retrying";break;
            case Status::Installing:text+=L"Installing";break;
            case Status::Waiting:text+=L"Waiting for the client";break;
        }
        text+=L"\n";
    }
    text+=L"\nCheck for a newer Floggfy release or use a supported Spotify version. Failed features may be unavailable; details are in Floggfy\\Floggfy.log beside Spotify.exe.";
    return text;
}
}
