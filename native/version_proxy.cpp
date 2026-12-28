#define WIN32_LEAN_AND_MEAN
#define _WIN32_WINNT 0x0601
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <netlistmgr.h>
#include "tooling/windows_known_folder.h"
#include <cstdio>
#include <cstring>
#include <new>
#include "media/audio_history.h"
#include "tooling/connectivity_diagnostics.h"
#include "media/connect_messages_windows.h"
#include "tooling/hook_init_state.h"
#include "tooling/hook_startup_minhook.h"
#include "tooling/history_settings.h"
#include "tooling/runtime_paths.h"
#include "tooling/legacy_diagnostics.h"
#include "ui/marked_catalog.h"
#include "tooling/async_log.h"
#include "tooling/hook_diagnostics.h"
#include "media/metadata_bridge.h"
#include "telemetry/telemetry_filter.h"
#include "telemetry/telemetry_options.h"
#include "telemetry/telemetry_crash.h"
#include "telemetry/telemetry_crash_command.h"
#include "telemetry/telemetry_queue.h"
#include "telemetry/telemetry_queue_exit.h"
#include "tooling/pe_imports.h"
#include "ui/to_disk_menu.h"
#include "ui/hook_failure_alert.h"
#include "tooling/startup_ready.h"
#include "tooling/startup_failure.h"
#include "tooling/network_kill_switch.h"
#include "tooling/update_folder_acl.h"
#include "tooling/update_blocker.h"
#include "tooling/spotify_dll_preload.h"
#include "tooling/spotify_child_process.h"

// Spotify-local proxy. All version APIs go to the original System32 DLL.
// The connectivity repair and optional native history stay inside Spotify.
static SRWLOCK hook_lock = SRWLOCK_INIT;
static INIT_ONCE version_once = INIT_ONCE_STATIC_INIT;
static HMODULE real_version;
static HMODULE proxy_module;
static thread_local const char* startup_phase="bootstrap";
static hooks::InitController connectivity_init(1000,hooks::compatibility::Hook::Connectivity);

static void Log(const char* message) {
    history::QueueDiagnostic(message);
}

static BOOL CALLBACK InitVersion(PINIT_ONCE, PVOID, PVOID*) {
    wchar_t path[MAX_PATH];
    UINT n = GetSystemDirectoryW(path, MAX_PATH);
    if (!n || n > MAX_PATH - 20) return FALSE;
    wcscat_s(path, L"\\version.dll");
    real_version = LoadLibraryExW(path, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    return real_version != nullptr;
}

extern "C" FARPROC ResolveVersionExport(unsigned index) {
    static const char* names[] = {
        "GetFileVersionInfoA", "GetFileVersionInfoByHandle", "GetFileVersionInfoExA",
        "GetFileVersionInfoExW", "GetFileVersionInfoSizeA", "GetFileVersionInfoSizeExA",
        "GetFileVersionInfoSizeExW", "GetFileVersionInfoSizeW", "GetFileVersionInfoW",
        "VerFindFileA", "VerFindFileW", "VerInstallFileA", "VerInstallFileW",
        "VerLanguageNameA", "VerLanguageNameW", "VerQueryValueA", "VerQueryValueW"
    };
    if (index >= sizeof(names) / sizeof(names[0]) ||
        !InitOnceExecuteOnce(&version_once, InitVersion, nullptr, nullptr)) {
        startup::ReportFailure(proxy_module,"version forwarding",{"load","System32-version.dll",GetLastError(),"not-called"},true);
        ExitProcess(ERROR_MOD_NOT_FOUND);
    }
    FARPROC result = GetProcAddress(real_version, names[index]);
    if (!result) {
        startup::ReportFailure(proxy_module,"version forwarding",{"export",names[index],ERROR_PROC_NOT_FOUND,"not-called"},true);
        ExitProcess(ERROR_PROC_NOT_FOUND);
    }
    return result;
}

extern "C" __declspec(dllexport) const char* SpotifyConnectivityFixVersion() {
    return "SpotifyConnectivityFix/1.0";
}

// Fixed COM ABI slots, not offsets in Spotify's binary. Tables are modified
// only in this process. COM identity, object lifetime, and reference counting
// remain with the original implementation.
enum class Kind { Manager, Enumerator, Connection };
struct TableHook { void** table; Kind kind; void* original[14]; };
static TableHook tables[128];
static unsigned table_count;

template<typename T> static T Original(void* object, unsigned slot) {
    void** table = *reinterpret_cast<void***>(object);
    T method = nullptr;
    AcquireSRWLockShared(&hook_lock);
    for (unsigned i = 0; i < table_count; i++) {
        if (tables[i].table == table) {
            method = reinterpret_cast<T>(tables[i].original[slot]); break;
        }
    }
    ReleaseSRWLockShared(&hook_lock);
    return method;
}

static HRESULT STDMETHODCALLTYPE ManagerConnections(INetworkListManager*, IEnumNetworkConnections**);
static HRESULT STDMETHODCALLTYPE ManagerConnection(INetworkListManager*, GUID, INetworkConnection**);
static HRESULT STDMETHODCALLTYPE EnumNext(IEnumNetworkConnections*, ULONG, INetworkConnection**, ULONG*);
static HRESULT STDMETHODCALLTYPE EnumClone(IEnumNetworkConnections*, IEnumNetworkConnections**);
static HRESULT STDMETHODCALLTYPE ConnectionConnectivity(INetworkConnection*, NLM_CONNECTIVITY*);

static bool HookTable(void* object, Kind kind) {
    if (!object) return false;
    void** table = *reinterpret_cast<void***>(object);
    AcquireSRWLockExclusive(&hook_lock);
    for (unsigned i = 0; i < table_count; i++) {
        if (tables[i].table == table) {
            bool same = tables[i].kind == kind;
            ReleaseSRWLockExclusive(&hook_lock); return same;
        }
    }
    if (table_count == sizeof(tables) / sizeof(tables[0])) {
        ReleaseSRWLockExclusive(&hook_lock); return false;
    }
    unsigned slots = kind == Kind::Enumerator ? 12 : 14;
    DWORD protection;
    if (!VirtualProtect(table, slots * sizeof(void*), PAGE_READWRITE, &protection)) {
        ReleaseSRWLockExclusive(&hook_lock); return false;
    }
    TableHook& record = tables[table_count++];
    record.table = table; record.kind = kind;
    memcpy(record.original, table, slots * sizeof(void*));
    auto put = [table](unsigned slot, void* method) {
        InterlockedExchangePointer(reinterpret_cast<void* volatile*>(&table[slot]), method);
    };
    switch (kind) {
        case Kind::Manager:
            put(9, reinterpret_cast<void*>(ManagerConnections));
            put(10, reinterpret_cast<void*>(ManagerConnection));
            break;
        case Kind::Enumerator:
            put(8, reinterpret_cast<void*>(EnumNext));
            put(11, reinterpret_cast<void*>(EnumClone));
            break;
        case Kind::Connection:
            put(10, reinterpret_cast<void*>(ConnectionConnectivity));
            break;
    }
    DWORD ignored; VirtualProtect(table, slots * sizeof(void*), protection, &ignored);
    ReleaseSRWLockExclusive(&hook_lock);
    return true;
}

static HRESULT STDMETHODCALLTYPE ManagerConnections(INetworkListManager* self, IEnumNetworkConnections** out) {
    using Method = HRESULT (STDMETHODCALLTYPE*)(INetworkListManager*, IEnumNetworkConnections**);
    Method original = Original<Method>(self, 9);
    if (!original) return E_UNEXPECTED;
    HRESULT result = original(self, out);
    if (SUCCEEDED(result) && out && *out) HookTable(*out, Kind::Enumerator);
    return result;
}
static HRESULT STDMETHODCALLTYPE ManagerConnection(INetworkListManager* self, GUID id, INetworkConnection** out) {
    using Method = HRESULT (STDMETHODCALLTYPE*)(INetworkListManager*, GUID, INetworkConnection**);
    Method original = Original<Method>(self, 10);
    if (!original) return E_UNEXPECTED;
    HRESULT result = original(self, id, out);
    if (SUCCEEDED(result) && out && *out) HookTable(*out, Kind::Connection);
    return result;
}
static HRESULT STDMETHODCALLTYPE EnumNext(IEnumNetworkConnections* self, ULONG count, INetworkConnection** out, ULONG* fetched) {
    using Method = HRESULT (STDMETHODCALLTYPE*)(IEnumNetworkConnections*, ULONG, INetworkConnection**, ULONG*);
    Method original = Original<Method>(self, 8);
    if (!original) return E_UNEXPECTED;
    ULONG local_count = 0;
    HRESULT result = original(self, count, out, &local_count);
    if (fetched) *fetched = local_count;
    if (SUCCEEDED(result) && out) {
        for (ULONG i = 0; i < local_count; i++) if (out[i]) HookTable(out[i], Kind::Connection);
    }
    return result;
}
static HRESULT STDMETHODCALLTYPE EnumClone(IEnumNetworkConnections* self, IEnumNetworkConnections** out) {
    using Method = HRESULT (STDMETHODCALLTYPE*)(IEnumNetworkConnections*, IEnumNetworkConnections**);
    Method original = Original<Method>(self, 11);
    if (!original) return E_UNEXPECTED;
    HRESULT result = original(self, out);
    if (SUCCEEDED(result) && out && *out) HookTable(*out, Kind::Enumerator);
    return result;
}

// This compatibility override intentionally treats a usable adapter address as
// Internet connectivity. It repairs Spotify's broken NLM interpretation; it is
// not an independent Internet reachability test.
static DWORD SyntheticAdapterConnectivity(const GUID& id) {
    ULONG size = 16384;
    auto memory = static_cast<IP_ADAPTER_ADDRESSES*>(HeapAlloc(GetProcessHeap(), 0, size));
    if (!memory) return 0;
    ULONG options = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    ULONG result = GetAdaptersAddresses(AF_UNSPEC, options, nullptr, memory, &size);
    if (result == ERROR_BUFFER_OVERFLOW) {
        HeapFree(GetProcessHeap(), 0, memory);
        memory = static_cast<IP_ADAPTER_ADDRESSES*>(HeapAlloc(GetProcessHeap(), 0, size));
        if (!memory) return 0;
        result = GetAdaptersAddresses(AF_UNSPEC, options, nullptr, memory, &size);
    }
    DWORD flags = 0;
    if (result == NO_ERROR) {
        for (auto a = memory; a; a = a->Next) {
            if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK || !a->AdapterName) continue;
            wchar_t name[80]; GUID adapter;
            if (!MultiByteToWideChar(CP_ACP, 0, a->AdapterName, -1, name, 80) ||
                FAILED(CLSIDFromString(name, &adapter)) || !IsEqualGUID(adapter, id)) continue;
            for (auto u = a->FirstUnicastAddress; u; u = u->Next) {
                if (!u->Address.lpSockaddr) continue;
                if (u->Address.lpSockaddr->sa_family == AF_INET) {
                    auto ip = reinterpret_cast<sockaddr_in*>(u->Address.lpSockaddr);
                    if (ip->sin_addr.s_addr != INADDR_ANY) flags |= NLM_CONNECTIVITY_IPV4_INTERNET;
                } else if (u->Address.lpSockaddr->sa_family == AF_INET6) {
                    auto ip = reinterpret_cast<sockaddr_in6*>(u->Address.lpSockaddr);
                    if (!IN6_IS_ADDR_UNSPECIFIED(&ip->sin6_addr) &&
                        !IN6_IS_ADDR_LINKLOCAL(&ip->sin6_addr) &&
                        !IN6_IS_ADDR_LOOPBACK(&ip->sin6_addr)) flags |= NLM_CONNECTIVITY_IPV6_INTERNET;
                }
            }
            break;
        }
    }
    HeapFree(GetProcessHeap(), 0, memory);
    return flags;
}

static HRESULT STDMETHODCALLTYPE ConnectionConnectivity(INetworkConnection* self, NLM_CONNECTIVITY* out) {
    using Method = HRESULT (STDMETHODCALLTYPE*)(INetworkConnection*, NLM_CONNECTIVITY*);
    Method original = Original<Method>(self, 10);
    if (!original) return E_UNEXPECTED;
    HRESULT result = original(self, out);
    const DWORD observed_flags=SUCCEEDED(result)&&out?static_cast<DWORD>(*out):0;
    if (SUCCEEDED(result) && out && !(*out & (NLM_CONNECTIVITY_IPV4_INTERNET | NLM_CONNECTIVITY_IPV6_INTERNET))) {
        GUID adapter;
        if (SUCCEEDED(self->GetAdapterId(&adapter))) {
            DWORD flags = SyntheticAdapterConnectivity(adapter);
            if (flags) {
                *out = static_cast<NLM_CONNECTIVITY>(observed_flags | flags);
            }
        }
    }
    if(history::DebugLoggingEnabled()) {
        const bool valid=SUCCEEDED(result)&&out;
        history::RecordConnectivity({true,valid,static_cast<std::int32_t>(result),
            observed_flags,valid?static_cast<DWORD>(*out):0,GetTickCount64()});
    }
    return result;
}

static HRESULT WINAPI RepairCoCreateInstance(REFCLSID clsid, LPUNKNOWN outer, DWORD context, REFIID iid, LPVOID* out) {
    HRESULT result = CoCreateInstance(clsid, outer, context, iid, out);
    if (SUCCEEDED(result) && out && *out && IsEqualCLSID(clsid, CLSID_NetworkListManager) &&
        IsEqualIID(iid, IID_INetworkListManager)) {
        if(!HookTable(*out,Kind::Manager))history::LogEvent(history::LogKind::Warning,"warning","NetworkListManager compatibility hook could not be installed");
    }
    return result;
}

enum class ImportHookResult { Active, Unsupported, RetryableFailure };

static DWORD MappedImageSize(HMODULE module) {
    if (!module) return 0;
    auto base = reinterpret_cast<BYTE*>(module);
    auto dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < 0 || dos->e_lfanew > 4096) return 0;
    auto nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
        nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) return 0;
    return nt->OptionalHeader.SizeOfImage;
}

static bool WriteImportSlot(void** slot, void* value, void** previous) {
    if (!slot) return true;
    if (*slot == value) {
        if (previous) *previous = value;
        return true;
    }
    DWORD protection = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &protection)) return false;
    void* old = InterlockedExchangePointer(reinterpret_cast<void* volatile*>(slot), value);
    DWORD ignored = 0;
    const bool restored = VirtualProtect(slot, sizeof(void*), protection, &ignored) != FALSE;
    if (!restored) {
        const auto error=GetLastError();
        DWORD current = 0;
        if (VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &current)) {
            InterlockedExchangePointer(reinterpret_cast<void* volatile*>(slot), old);
            VirtualProtect(slot, sizeof(void*), protection, &ignored);
        }
        SetLastError(error);
        return false;
    }
    if (previous) *previous = old;
    return true;
}

static ImportHookResult HookSpotifyImports(HMODULE module) {
    const DWORD image_size = MappedImageSize(module);
    if (!image_size) return ImportHookResult::Unsupported;
    auto* base = reinterpret_cast<std::uint8_t*>(module);
    // Search by the API name across every import provider. Windows may expose
    // COM through ole32, combase, or an API-set DLL in different client builds.
    const auto imports = hooks::FindImportSlots(base, image_size, nullptr, "CoCreateInstance");
    void** slots[] = {imports.normal, imports.delay};
    void* previous[2] = {};
    bool changed[2] = {};
    void* replacement = reinterpret_cast<void*>(RepairCoCreateInstance);
    unsigned found = 0;
    for (unsigned i = 0; i < 2; ++i) {
        if (!slots[i]) continue;
        ++found;
        const bool was_replacement = *slots[i] == replacement;
        if (!WriteImportSlot(slots[i], replacement, &previous[i])) {
            const auto error=GetLastError();
            for (unsigned rollback = 0; rollback < i; ++rollback) {
                if (changed[rollback]) WriteImportSlot(slots[rollback], previous[rollback], nullptr);
            }
            SetLastError(error);
            return ImportHookResult::RetryableFailure;
        }
        changed[i] = !was_replacement;
    }
    if (!found) return ImportHookResult::Unsupported;
    if (changed[0] || changed[1]) {
        char message[192];
        snprintf(message, sizeof(message),
                 "connectivity import hook active: normal-IAT=%s delay-IAT=%s%s",
                 imports.normal ? "patched" : "absent", imports.delay ? "patched" : "absent",
                 imports.malformed ? " malformed-table-observed" : "");
        Log(message);
    }
    return ImportHookResult::Active;
}

static void StartConnectivityHook(HMODULE module,bool enabled) {
    // Restart-only: disabled startup performs no import discovery, IAT/vtable
    // writes or retry work. Never try to detach live COM hooks during playback.
    if(!enabled)return;
    // Delay-import resolution can replace an IAT slot after our first patch.
    // Keep verifying the live slots from this normal worker context; an
    // already-patched slot is a no-op and does not emit another log record.
    const auto now = static_cast<std::uint64_t>(GetTickCount64());
    if (connectivity_init.State()!=hooks::InitState::Active&&!connectivity_init.TryBegin(now)) return;
    switch (HookSpotifyImports(module)) {
        case ImportHookResult::Active:
            connectivity_init.Activate();
            break;
        case ImportHookResult::Unsupported:
            history::LogEvent(history::LogKind::Warning,"warning","connectivity import hook unavailable: CoCreateInstance import not found or PE unsupported");
            connectivity_init.MarkUnsupported();
            break;
        case ImportHookResult::RetryableFailure:
            startup::ReportFailure(proxy_module,"connectivity compatibility",
                {"import-patch","write-failed;retry-scheduled",GetLastError()},false);
            connectivity_init.Retry(now);
            break;
    }
}

static void DrainProcessLaunchStatus() {
    const auto status=privacy::GetCrashStatus();
    static privacy::CrashStatus previous{};static bool seen=false;
    if(seen&&status.requested==previous.requested&&status.hook_active==previous.hook_active&&
       status.sanitized_launches==previous.sanitized_launches&&status.launches_without_url==previous.launches_without_url&&
       status.rewrite_failures==previous.rewrite_failures&&status.unmatched_launches==previous.unmatched_launches&&
       status.child_loading==previous.child_loading&&status.children_loaded==previous.children_loaded&&
       status.child_failures==previous.child_failures&&status.unsupported_debug_launches==previous.unsupported_debug_launches&&
       status.local_dumps_blocked==previous.local_dumps_blocked)return;
    previous=status;seen=true;
    char line[480];
    std::snprintf(line,sizeof(line),"process launch hook=%u crash_requested=%u uploads_disabled=%llu already_without_url=%llu rewrite_failures=%llu unmatched_launches=%llu child_loading=%u children_loaded=%llu child_failures=%llu unsupported_debug=%llu local_dumps_blocked=%llu coverage=future-CreateProcessW-launches-only",
      unsigned(status.hook_active),unsigned(status.requested),static_cast<unsigned long long>(status.sanitized_launches),
      static_cast<unsigned long long>(status.launches_without_url),static_cast<unsigned long long>(status.rewrite_failures),
      static_cast<unsigned long long>(status.unmatched_launches),unsigned(status.child_loading),
      static_cast<unsigned long long>(status.children_loaded),static_cast<unsigned long long>(status.child_failures),
      static_cast<unsigned long long>(status.unsupported_debug_launches),
      static_cast<unsigned long long>(status.local_dumps_blocked));
    Log(line);
}

static bool InitializeUpdateProtection(bool block_updates) {
    if(updates::Initialize(block_updates))return true;
    const auto failure=updates::LastFailure();
    if(block_updates)startup::HandleFailure(proxy_module,"update protection",failure);
    else startup::ReportFailure(proxy_module,"update protection",failure,false);
    return false;
}

static bool ProcessLaunchRequired(int child_mode,bool block_updates,bool block_reports,bool block_dumps) {
    wchar_t path[32768]{};
    const auto length=GetModuleFileNameW(proxy_module,path,32768);
    const auto* name=length&&length<32768?wcsrchr(path,L'\\'):nullptr;
    return hooks::compatibility::ProcessLaunchRequested(child_mode,
        !name||!_wcsicmp(name+1,L"Floggfy.dll"),block_updates,block_reports,block_dumps);
}

static void StartLaunchProtection(bool preference,int child_mode,bool block_dumps,bool required) {
    if(privacy::PrepareCrash(preference,proxy_module,child_mode,block_dumps)) {
        const auto status=MH_ApplyQueued();privacy::FinalizeCrash(status==MH_OK);
        if(status==MH_OK)return;
        const startup::Failure failure{"hook-apply","process-launch",ERROR_DLL_INIT_FAILED,MH_StatusToString(status)};
        if(required)startup::HandleFailure(proxy_module,"process launch",failure);
        else startup::ReportFailure(proxy_module,"process launch",failure,false);
    } else {
        const auto failure=privacy::StartupFailure();
        if(!std::strcmp(failure.stage,"none"))return;
        if(required)startup::HandleFailure(proxy_module,"process launch",failure);
        else startup::ReportFailure(proxy_module,"process launch",failure,false);
    }
}

static DWORD StartupMonitorBody() {
    wchar_t path[MAX_PATH];
    DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
    wchar_t* name = length && length < MAX_PATH ? wcsrchr(path, L'\\') : nullptr;
    // The exported restart worker runs outside Spotify and owns no app hooks.
    if(name&&!_wcsicmp(name+1,L"rundll32.exe"))return 0;
    const bool spotify_main = name && !_wcsicmp(name + 1, L"Spotify.exe") && !wcsstr(GetCommandLineW(), L"--type=");
    if (!spotify_main) {
        const bool block_crash_dumps=history::ReadDirectCrashDumpsToNullSetting(proxy_module);
        // Chrome can spawn the embedded handler before the parent's hooks are ready.
        if(block_crash_dumps&&name&&!_wcsicmp(name+1,L"Spotify.exe")) {
            bool crash_handler=false;
            try {crash_handler=privacy::crash_command::EmbeddedHandler(GetCommandLineW());}
            catch(...) {/* Leave an unverified child alone. */}
            if(crash_handler&&TerminateProcess(GetCurrentProcess(),0))return 0;
        }
        const bool block_updates=history::ReadBlockUpdatesSetting(proxy_module);
        startup_phase="update-hooks";InitializeUpdateProtection(block_updates);
        // Every recursively loaded child has independent Winsock state.
        startup_phase="network-controls";
        if(!network::Initialize(proxy_module,false,-1)) {
            const auto failure=network::InitializationFailure();
            if(network::InitializationRequired())startup::HandleFailure(proxy_module,"network controls",failure);
            else startup::ReportFailure(proxy_module,"network controls",failure,false);
        }
        // Update hooks are process-local, so an enabled blocker must carry the
        // proxy into helper descendants regardless of the optional general
        // helper preference. Mode 2 also permits automatic version.dll loads.
        const int child_mode=block_updates?2:spotify_child::ConfiguredMode(proxy_module);
        startup_phase="process-launch";StartLaunchProtection(false,child_mode,block_crash_dumps,
            ProcessLaunchRequired(child_mode,block_updates,false,block_crash_dumps));
        updates::ConfigureSpotifyDllPreload(block_updates);
        startup::SignalReady();
        return 0;
    }

    startup_phase="settings";history::InitSettings(proxy_module);
    history::InitializeMp3Encoder(proxy_module);
    const auto startup_settings=privacy::EffectiveOptions(history::GetSettings());
    using hooks::compatibility::Hook;
    using hooks::compatibility::Status;
    using hooks::compatibility::Publish;
    hooks::compatibility::Snapshot hook_report;
    hook_report.requested.fill(true);
    auto requested=[&](Hook hook,bool enabled){hook_report.requested[size_t(hook)]=enabled;};
    requested(Hook::Menu,startup_settings.menu);requested(Hook::Submenu,startup_settings.menu);
    for(auto hook:{Hook::LoadStart,Hook::Telemetry,Hook::TelemetryHandler,Hook::TelemetryResource,Hook::TelemetryBefore})
        requested(hook,startup_settings.block_telemetry);
    requested(Hook::Updates,startup_settings.block_updates);
    requested(Hook::Network,startup_settings.network_kill_switch>=0);
    requested(Hook::Connectivity,startup_settings.network_patch);
    requested(Hook::ConnectMessages,startup_settings.debug_networking&&startup_settings.log_level==4);
    requested(Hook::QueueExit,startup_settings.block_telemetry&&startup_settings.block_queued_telemetry);
    if(startup_settings.network_kill_switch_telemetry_lock&&startup_settings.network_kill_switch==1)
        history::LogEvent(history::LogKind::Activity,"privacy-lock","Network Kill Switch forces all supported telemetry blocking for this session; saved Telemetry preferences preserved");
    if(startup_settings.block_telemetry&&startup_settings.block_queued_telemetry) {
        startup_phase="telemetry-exit";
        const bool installed=privacy::InstallRoamingQueueExitCleanup(true,startup_settings.data_root+L"\\Floggfy.log",startup_settings.log_level);
        Publish(Hook::QueueExit,installed?Status::Active:Status::Unsupported);
        if(!installed)startup::HandleFailure(proxy_module,"telemetry exit cleanup",privacy::QueueExitStartupFailure());
        const auto cleanup=privacy::ClearRoamingTrackingQueues(true);
        char line[320];
        std::snprintf(line,sizeof(line),"Queued telemetry startup cleanup: removed=%u bytes=%llu failed=%u skipped=%u win32_error=%lu; known pending-tracking.pb files only; in-memory queues and other network stacks remain unverified",
            cleanup.removed,static_cast<unsigned long long>(cleanup.bytes),cleanup.failed,cleanup.skipped,cleanup.last_error);
        history::LogEvent(cleanup.failed||cleanup.skipped?history::LogKind::Warning:history::LogKind::Activity,"privacy-queue",line);
    }
    startup_phase="saved-catalog";history::ConfigureMarkedCatalog(startup_settings.root,startup_settings.marked_when_downloaded);
    startup_phase="update-folder";
    DWORD folder_acl_error=ERROR_SUCCESS;
    if(!updates::ConfigureUpdateFolderProtection(startup_settings.data_root,startup_settings.block_updates,&folder_acl_error)) {
        const startup::Failure failure{"permissions",startup_settings.block_updates?"apply-restrictions":"remove-restrictions",folder_acl_error,"not-called"};
        if(startup_settings.block_updates)startup::HandleFailure(proxy_module,"update-folder protection",failure);
        else startup::ReportFailure(proxy_module,"update-folder protection",failure,false);
    }else Log(startup_settings.block_updates?"BlockUpdates=1; Update-folder permissions and parent deletion guard active":
                                           "BlockUpdates=0; Floggfy Update-folder restrictions removed");
    startup_phase="update-hooks";
    if(InitializeUpdateProtection(startup_settings.block_updates)) {
        Log(startup_settings.block_updates ? "BlockUpdates=1; update hooks pending Spotify.dll" :
                                             "BlockUpdates=0; update hooks will remain pass-through");
    }
    startup_phase="network-controls";
    if(!network::Initialize(proxy_module,true,startup_settings.network_kill_switch)) {
        const auto failure=network::InitializationFailure();
        if(startup_settings.network_kill_switch==1)startup::HandleFailure(proxy_module,"network controls",failure);
        else startup::ReportFailure(proxy_module,"network controls",failure,false);
    } else
        Log(startup_settings.network_kill_switch<0 ? "NetworkKillSwitch=-1; network kill hooks disabled" :
            network::Enabled() ? "NetworkKillSwitch=1; Winsock hooks active in this process; queued I/O and uninjected processes are outside coverage" :
                                 "NetworkKillSwitch=0; Winsock hooks ready, networking allowed");
    Publish(Hook::Network,network::Available()?Status::Active:Status::Unsupported);
    // Attach this independent launch guard as early as the settings allow.
    // Do not wait for CEF: it cannot cover the separate crash reporter process.
    const int child_mode=startup_settings.block_updates?2:startup_settings.hook_all_sub_processes;
    requested(Hook::ProcessLaunch,ProcessLaunchRequired(child_mode,startup_settings.block_updates,
        startup_settings.block_telemetry&&startup_settings.block_crash_reports,history::DirectCrashDumpsToNull()));
    startup_phase="process-launch";
    StartLaunchProtection(startup_settings.block_telemetry&&startup_settings.block_crash_reports,child_mode,
        history::DirectCrashDumpsToNull(),hook_report.requested[size_t(Hook::ProcessLaunch)]);
    Publish(Hook::ProcessLaunch,privacy::GetCrashStatus().hook_active?Status::Active:Status::Unsupported);
    updates::ConfigureSpotifyDllPreload(startup_settings.block_updates);
    // Launcher mode may resume application entry now: the update loader gate
    // is configured and future Spotify helper launches will receive Floggfy.
    startup::SignalReady();
    const auto storage_root=history::FloggfyDataRoot(startup_settings,startup_settings.root).native();
    history::StartLegacyDiagnosticsMigration(startup_settings.root,storage_root);
    if(storage_root!=startup_settings.data_root)
        history::StartLegacyDiagnosticsMigration(startup_settings.data_root,storage_root);
    const bool network_patch_enabled=startup_settings.network_patch;
    const bool decoded_messages_enabled=startup_settings.debug_networking;
    bool update_status_logged=false;
    Log(network_patch_enabled?"NetworkPatch=1; legacy network compatibility patch enabled":
        "NetworkPatch=0; network compatibility hooks disabled");
    for (unsigned i = 0;; ++i) {
        startup_phase="logger";history::StartLogger();
        HMODULE module = nullptr;
        const bool executable_loaded=updates::SpotifyDllExecutableLoadComplete();
        // An extra reference to the inspection mapping would keep Spotify
        // from unloading it before the executable load.
        const bool spotify_loaded=(executable_loaded||!updates::SpotifyDllPreloadInstalled())&&
            GetModuleHandleExW(0,L"Spotify.dll",&module)!=FALSE;
        if(executable_loaded&&!update_status_logged) {
            update_status_logged=true;
            if(updates::Available()) {
                Log(updates::Blocked()?"BlockUpdates=1; update download/ready hooks and URL redirect active":
                                       "BlockUpdates=0; update hooks active in pass-through mode");
            }
        }
        HMODULE cef;
        if(GetModuleHandleExW(0,L"libcef.dll",&cef)) {
            startup_phase="cef-hooks";
            // Prepare every root before the shared suspension/resume so a
            // separate privacy enable cannot race browser observer attachment.
            history::HookDiagnosticScope diagnostic(history::diagnostics::Phase::StartupHooks);
            const bool privacy_prepared=privacy::Prepare(cef,startup_settings.block_telemetry);
            const auto privacy_failure=privacy::TakeStartupFailure();
            if(std::strcmp(privacy_failure.stage,"none")) {
                if(startup_settings.block_telemetry)startup::HandleFailure(proxy_module,"telemetry protection",privacy_failure);
                else startup::ReportFailure(proxy_module,"telemetry protection",privacy_failure,false);
            }
            const bool metadata_prepared=history::PrepareMetadataCollector(cef);
            const bool menu_prepared=PrepareToDiskMenu(cef);
            if(privacy_prepared||metadata_prepared||menu_prepared){
                const auto status=MH_ApplyQueued();const bool applied=status==MH_OK;
                if(privacy_prepared)privacy::Finalize(applied);
                if(metadata_prepared)history::FinalizeMetadataCollector(applied);
                if(menu_prepared)FinalizeToDiskMenu(applied);
                if(!applied) {
                    const startup::Failure failure{"hook-apply","shared-cef-hooks",ERROR_DLL_INIT_FAILED,MH_StatusToString(status)};
                    if(privacy_prepared)startup::HandleFailure(proxy_module,"telemetry protection",failure);
                    else startup::ReportFailure(proxy_module,"CEF hooks",failure,false);
                }
            }
            FreeLibrary(cef);
        }
        if (spotify_loaded) {
            startup_phase="audio-hooks";
            history::HookDiagnosticScope diagnostic(history::diagnostics::Phase::StartupHooks);
            StartConnectivityHook(module,network_patch_enabled);
            if (i >= 80) {
                Publish(Hook::Updates,updates::Available()?Status::Active:
                    updates::LastError()==ERROR_RETRY?Status::Retrying:Status::Unsupported);
                StartAudioHistory(module, proxy_module);
                history::StartDecodedConnectMessages(module,decoded_messages_enabled);
            }
            FreeLibrary(module);
        }
        history::DrainDecodedConnectMessages();
        privacy::DrainStatus();
        DrainProcessLaunchStatus();
        hook_report.status=hooks::compatibility::Read();
        if(startup_settings.startup_protection)
            hooks::compatibility::PollHookFailures(hook_report,GetTickCount64());
        Sleep(i < 600 ? 25 : 1000);
    }
    return 0;
}

static DWORD WINAPI StartupMonitor(LPVOID) noexcept {
    try {return StartupMonitorBody();}
    catch(const std::bad_alloc&) {
        startup::HandleFailure(proxy_module,"startup",{startup_phase,"allocation-failed",ERROR_NOT_ENOUGH_MEMORY,"not-called"});
    }catch(...) {
        startup::HandleFailure(proxy_module,"startup",{startup_phase,"unexpected-exception",ERROR_UNHANDLED_EXCEPTION,"not-called"});
    }
    // Bypass keeps existing callbacks/resources alive and releases a pending
    // loader gate; it never claims unfinished features became active.
    updates::BypassPendingSpotifyDllPreload();
    const auto states=hooks::compatibility::Read();
    for(size_t i=0;i<states.size();++i)
        if(states[i]==hooks::compatibility::Status::Waiting||states[i]==hooks::compatibility::Status::Installing)
            hooks::compatibility::Publish(hooks::compatibility::Hook(i),hooks::compatibility::Status::Unsupported);
    startup::SignalReady();return 0;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(instance);
        proxy_module = instance;
        updates::InstallSpotifyDllPreload(instance);
        HANDLE thread = CreateThread(nullptr, 0, StartupMonitor, nullptr, 0, nullptr);
        if (thread) CloseHandle(thread);
        else {
            char line[160];std::snprintf(line,sizeof(line),"Floggfy startup thread creation failed: win32_error=%lu\n",GetLastError());
            OutputDebugStringA(line); // Loader-lock failure: launcher reports missing readiness.
        }
    }
    return TRUE;
}
