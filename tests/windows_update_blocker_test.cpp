#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "../native/tooling/update_blocker.h"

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
    if(argc!=2){std::puts("SKIP: update hook controller (no fixture DLL supplied)");return 0;}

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
    download(nullptr,nullptr,nullptr,nullptr);ready(nullptr,false,false,false);
    assert(download_count()==2&&ready_count()==2);

    std::puts("PASS: update hooks pass through, block, toggle, and attach idempotently");
    return 0;
}
