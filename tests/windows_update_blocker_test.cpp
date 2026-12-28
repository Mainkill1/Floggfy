#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>
#include "../native/tooling/update_blocker.h"
#include "../native/tooling/update_startup_gate.h"
#include "../native/tooling/update_url_patch.h"
#include "../native/tooling/spotify_update_discovery.h"
#include "../native/vendor/minhook/include/MinHook.h"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <thread>

namespace updates { bool AttachAfterLoaderReturn(HMODULE module); }

namespace {
using UpdateDownload=void (__fastcall*)(void*,void*,void*,void*);
using UpdateReady=void (__fastcall*)(void*,bool,bool,bool);
using Count=unsigned long long (__fastcall*)();

struct PendingImport {
    void** slot=nullptr;
    void* resolved=nullptr;
};

PendingImport MakeImportPending(HMODULE module) {
    MODULEINFO info{};assert(K32GetModuleInformation(GetCurrentProcess(),module,&info,sizeof(info)));
    auto* base=static_cast<std::uint8_t*>(info.lpBaseOfDll);
    auto* dos=reinterpret_cast<IMAGE_DOS_HEADER*>(base);assert(dos->e_magic==IMAGE_DOS_SIGNATURE);
    auto* nt=reinterpret_cast<IMAGE_NT_HEADERS64*>(base+dos->e_lfanew);assert(nt->Signature==IMAGE_NT_SIGNATURE);
    const auto directory=nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    assert(directory.VirtualAddress&&directory.Size>=sizeof(IMAGE_IMPORT_DESCRIPTOR));
    auto* descriptor=reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(base+directory.VirtualAddress);
    for(;descriptor->OriginalFirstThunk&&descriptor->FirstThunk;++descriptor) {
        auto* names=reinterpret_cast<IMAGE_THUNK_DATA64*>(base+descriptor->OriginalFirstThunk);
        auto* iat=reinterpret_cast<IMAGE_THUNK_DATA64*>(base+descriptor->FirstThunk);
        for(;names->u1.AddressOfData;++names,++iat) {
            auto* slot=reinterpret_cast<void**>(&iat->u1.Function);
            const auto resolved=*slot;
            DWORD protection=0;assert(VirtualProtect(slot,sizeof(void*),PAGE_READWRITE,&protection));
            *slot=reinterpret_cast<void*>(names->u1.AddressOfData);
            DWORD ignored=0;assert(VirtualProtect(slot,sizeof(void*),protection,&ignored));
            return {slot,resolved};
        }
    }
    assert(false);return {};
}

void RestoreImport(const PendingImport& pending) {
    DWORD protection=0;assert(VirtualProtect(pending.slot,sizeof(void*),PAGE_READWRITE,&protection));
    *pending.slot=pending.resolved;
    DWORD ignored=0;assert(VirtualProtect(pending.slot,sizeof(void*),protection,&ignored));
}

template<class T> T Export(HMODULE module,const char* name) {
    const auto raw=GetProcAddress(module,name);T value=nullptr;
    static_assert(sizeof(value)==sizeof(raw));
    std::memcpy(&value,&raw,sizeof(value));
    assert(value);return value;
}
}

int wmain(int argc,wchar_t** argv) {
    if(argc<2||argc>3){std::puts("SKIP: update hook controller (no fixture DLL supplied)");return 0;}

    {
        updates::StartupGate enabled(true);
        assert(enabled.Observe(false,false,ERROR_NOT_READY,100000)==updates::StartupAction::Wait);
        assert(enabled.Observe(true,false,ERROR_RETRY,100000)==updates::StartupAction::Wait);
        assert(enabled.Observe(true,false,ERROR_RETRY,101999)==updates::StartupAction::Wait);
        assert(enabled.Observe(true,false,ERROR_RETRY,102000)==updates::StartupAction::Terminate);
        updates::StartupGate late(true);
        assert(late.Observe(false,false,ERROR_NOT_READY,500000)==updates::StartupAction::Wait);
        assert(late.Observe(true,false,ERROR_RETRY,900000)==updates::StartupAction::Wait);
        assert(late.Observe(true,true,ERROR_SUCCESS,900001)==updates::StartupAction::Ready);
        updates::StartupGate unsupported(true);
        assert(unsupported.Observe(true,false,ERROR_INVALID_DATA,1)==updates::StartupAction::Terminate);
        updates::StartupGate opted_out(false);
        assert(opted_out.Observe(false,false,ERROR_NOT_READY,1)==updates::StartupAction::Ready);
    }

    assert(updates::Initialize(true));
    assert(!updates::Attach(GetModuleHandleW(L"kernel32.dll")));
    assert(!updates::Available()&&!updates::Blocked()&&updates::LastError()!=ERROR_SUCCESS);

    HMODULE unresolved=LoadLibraryExW(argv[1],nullptr,DONT_RESOLVE_DLL_REFERENCES);
    assert(unresolved);
    assert(updates::Initialize(false));
    assert(!updates::Attach(unresolved));
    assert(!updates::Available()&&!updates::Blocked()&&updates::LastError()==ERROR_RETRY);
    FreeLibrary(unresolved);

    HMODULE module=LoadLibraryW(argv[1]);
    assert(module);
    auto download=Export<UpdateDownload>(module,"FixtureUpdateDownload");
    auto ready=Export<UpdateReady>(module,"FixtureUpdateReady");
    auto download_count=Export<Count>(module,"FixtureDownloadCalls");
    auto ready_count=Export<Count>(module,"FixtureReadyCalls");
    auto arguments_ok=Export<Count>(module,"FixtureArgumentsOk");
    if(argc==3&&!wcscmp(argv[2],L"--hook-conflict")) {
        assert(MH_Initialize()==MH_OK);
        void* original=nullptr;
        const auto callback=+[](void*,void*,void*,void*) {};
        assert(MH_CreateHook(reinterpret_cast<void*>(download),reinterpret_cast<void*>(callback),&original)==MH_OK);
        assert(updates::Initialize(true)&&!updates::Attach(module));
        const auto failure=updates::LastFailure();
        assert(!std::strcmp(failure.stage,"hook-create")&&!std::strcmp(failure.reason,"download")&&
               !std::strcmp(failure.minhook_status,"MH_ERROR_ALREADY_CREATED"));
        assert(MH_RemoveHook(reinterpret_cast<void*>(download))==MH_OK&&updates::Attach(module));
        assert(!std::strcmp(updates::LastFailure().stage,"none"));
        std::puts("PASS: hook conflict retains exact MinHook operation/status; successful retry clears failure");return 0;
    }
    const bool spotx=argc==3&&!wcscmp(argv[2],L"--spotx-url");
    const char* spotx_address=nullptr;
    if(spotx) {
        assert(updates::SetUpdateUrlRedirect(module,false,&spotx_address)&&spotx_address);
        DWORD protection=0;assert(VirtualProtect(const_cast<char*>(spotx_address),sizeof(updates::original_url),PAGE_WRITECOPY,&protection));
        const auto digit=std::strstr(updates::original_url,"/v2/")-updates::original_url+2;
        const_cast<char*>(spotx_address)[digit]='7';
        DWORD ignored=0;assert(VirtualProtect(const_cast<char*>(spotx_address),sizeof(updates::original_url),protection,&ignored));
        MODULEINFO info{};assert(K32GetModuleInformation(GetCurrentProcess(),module,&info,sizeof(info)));
        updates::Targets targets;
        assert(updates::DiscoverTargets(static_cast<const std::uint8_t*>(info.lpBaseOfDll),info.SizeOfImage,targets)==updates::DiscoveryResult::Found);
    }

    if(argc==3&&!wcscmp(argv[2],L"--loader-return")) {
        const auto pending=MakeImportPending(module);
        MODULEINFO info{};assert(K32GetModuleInformation(GetCurrentProcess(),module,&info,sizeof(info)));
        assert(!updates::MappedImportsReady(static_cast<const std::uint8_t*>(info.lpBaseOfDll),info.SizeOfImage));
        assert(updates::Initialize(true));
        assert(updates::AttachAfterLoaderReturn(module));
        RestoreImport(pending);
        download(nullptr,nullptr,nullptr,nullptr);ready(nullptr,true,true,true);
        assert(download_count()==0&&ready_count()==0);
        std::puts("PASS: loader-return attach blocks before unresolved lazy import use");
        return 0;
    }

    if(argc==3&&!wcscmp(argv[2],L"--missing-url")) {
        MODULEINFO info{};assert(K32GetModuleInformation(GetCurrentProcess(),module,&info,sizeof(info)));
        auto* start=static_cast<char*>(info.lpBaseOfDll);
        auto* finish=start+info.SizeOfImage;
        auto* match=std::search(start,finish,updates::original_url,
                                updates::original_url+sizeof(updates::original_url));
        assert(match!=finish);
        DWORD old=0;assert(VirtualProtect(match,sizeof(updates::original_url),PAGE_READWRITE,&old));
        match[0]='X';DWORD ignored=0;assert(VirtualProtect(match,sizeof(updates::original_url),old,&ignored));
        assert(updates::Initialize(false));
        assert(!updates::Attach(module));
        assert(!updates::Blocked()&&updates::Available());
        assert(!updates::SetBlocked(true));
        assert(!updates::Blocked()&&updates::Available());
        const auto failure=updates::LastFailure();
        assert(!std::strcmp(failure.stage,"url-redirect")&&!std::strcmp(failure.reason,"redirect-failed")&&
               failure.win32_error==ERROR_NOT_FOUND&&!std::strcmp(failure.minhook_status,"not-called"));
        download(reinterpret_cast<void*>(1),reinterpret_cast<void*>(2),
                 reinterpret_cast<void*>(3),reinterpret_cast<void*>(4));
        ready(reinterpret_cast<void*>(5),true,false,true);
        assert(download_count()==1&&ready_count()==1&&arguments_ok()==1);
        std::puts("PASS: disabled URL failure preserves update call-through");
        return 0;
    }

    assert(updates::Initialize(false));
    assert(!updates::Available()&&!updates::Blocked());
    assert(updates::Attach(module));
    assert(updates::Attach(module));
    assert(updates::Available()&&!updates::Blocked()&&updates::LastError()==ERROR_SUCCESS);
    assert(!std::strcmp(updates::LastFailure().stage,"none"));

    download(nullptr,nullptr,nullptr,nullptr);ready(nullptr,false,false,false);
    assert(download_count()==1&&ready_count()==1);

    assert(updates::SetBlocked(true));
    assert(updates::SetBlocked(true));
    assert(updates::Blocked()&&updates::Available());
    download(nullptr,nullptr,nullptr,nullptr);ready(nullptr,true,true,true);
    assert(download_count()==1&&ready_count()==1);

    // A redundant attach while Spotify is running must keep both detours
    // blocked throughout URL validation.
    std::atomic<bool> checking{true};
    std::thread verify([&] {
        for (int retry=0;retry<100;++retry) assert(updates::Attach(module));
        checking.store(false,std::memory_order_release);
    });
    do {
        download(nullptr,nullptr,nullptr,nullptr);
        ready(nullptr,true,true,true);
        SwitchToThread();
    } while (checking.load(std::memory_order_acquire));
    verify.join();
    assert(download_count()==1&&ready_count()==1);

    assert(updates::SetBlocked(false));
    assert(updates::SetBlocked(false));
    assert(!updates::Blocked()&&updates::Available());
    download(reinterpret_cast<void*>(1),reinterpret_cast<void*>(2),
             reinterpret_cast<void*>(3),reinterpret_cast<void*>(4));
    ready(reinterpret_cast<void*>(5),true,false,true);
    assert(download_count()==2&&ready_count()==2);
    assert(arguments_ok()==1);
    if(spotx)assert(!std::memcmp(spotx_address,updates::spotx_url,sizeof(updates::spotx_url)));

    std::printf("PASS: %s update hooks pass through, block, toggle, and attach idempotently\n",spotx?"SpotX v7":"stock v2");
    return 0;
}
