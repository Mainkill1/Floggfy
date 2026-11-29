#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>
#include "../native/tooling/update_blocker.h"
#include "../native/tooling/update_startup_gate.h"
#include "../native/tooling/update_url_patch.h"

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstring>

namespace {
using UpdateDownload=void (__fastcall*)(void*,void*,void*,void*);
using UpdateReady=void (__fastcall*)(void*,bool,bool,bool);
using Count=unsigned long long (__fastcall*)();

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

    download(nullptr,nullptr,nullptr,nullptr);ready(nullptr,false,false,false);
    assert(download_count()==1&&ready_count()==1);

    assert(updates::SetBlocked(true));
    assert(updates::SetBlocked(true));
    assert(updates::Blocked()&&updates::Available());
    download(nullptr,nullptr,nullptr,nullptr);ready(nullptr,true,true,true);
    assert(download_count()==1&&ready_count()==1);

    assert(updates::SetBlocked(false));
    assert(updates::SetBlocked(false));
    assert(!updates::Blocked()&&updates::Available());
    download(reinterpret_cast<void*>(1),reinterpret_cast<void*>(2),
             reinterpret_cast<void*>(3),reinterpret_cast<void*>(4));
    ready(reinterpret_cast<void*>(5),true,false,true);
    assert(download_count()==2&&ready_count()==2);
    assert(arguments_ok()==1);

    std::puts("PASS: update hooks pass through, block, toggle, and attach idempotently");
    return 0;
}
