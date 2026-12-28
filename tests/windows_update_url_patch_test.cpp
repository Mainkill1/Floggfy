#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "../native/tooling/update_url_patch.h"

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cwchar>
#include <fstream>
#include <iterator>
#include <vector>

extern "C" __declspec(dllexport) const char duplicate_update_url_one[] =
    "https://spclient.wg.spotify.com/desktop-update/v2/update";
extern "C" __declspec(dllexport) const char duplicate_update_url_two[] =
    "https://spclient.wg.spotify.com/desktop-update/v2/update";

namespace {
std::vector<char> ReadFileBytes(const wchar_t* path) {
    std::ifstream input(path,std::ios::binary);
    assert(input);
    return {std::istreambuf_iterator<char>(input),std::istreambuf_iterator<char>()};
}

std::size_t Count(const std::vector<char>& bytes,const char* value,std::size_t size) {
    return std::count_if(bytes.begin(),bytes.end()-static_cast<std::ptrdiff_t>(size)+1,
        [&](const char& byte) {
            const auto offset=static_cast<std::size_t>(&byte-bytes.data());
            return std::memcmp(bytes.data()+offset,value,size)==0;
        });
}
}

int wmain(int argc,wchar_t** argv) {
    if(argc<2||argc>3) {
        std::puts("SKIP: update URL private-image redirect (no Spotify DLL supplied)");
        return 0;
    }
    const auto before=ReadFileBytes(argv[1]);
    assert(before.size()>=sizeof(updates::original_url));
    assert(Count(before,updates::original_url,sizeof(updates::original_url))==1);
    assert(Count(before,updates::loopback_url,sizeof(updates::loopback_url))==0);

    HMODULE module=LoadLibraryExW(argv[1],nullptr,DONT_RESOLVE_DLL_REFERENCES);
    assert(module);
    const char* address=nullptr;
    const bool spotx=argc==3&&!wcscmp(argv[2],L"--spotx");
    const bool unknown=argc==3&&!wcscmp(argv[2],L"--unknown-url");
    if(argc==3&&!spotx&&!unknown)return 2;
    if(spotx||unknown) {
        assert(updates::SetUpdateUrlRedirect(module,false,&address)&&address);
        DWORD protection=0;assert(VirtualProtect(const_cast<char*>(address),sizeof(updates::original_url),PAGE_WRITECOPY,&protection));
        const auto digit=std::strstr(updates::original_url,"/v2/")-updates::original_url+2;
        const_cast<char*>(address)[digit]=spotx?'7':'9';
        DWORD ignored=0;assert(VirtualProtect(const_cast<char*>(address),sizeof(updates::original_url),protection,&ignored));
        if(unknown) {
            assert(!updates::SetUpdateUrlRedirect(module,false,&address)&&GetLastError()==ERROR_NOT_FOUND);
            assert(ReadFileBytes(argv[1])==before);FreeLibrary(module);
            std::puts("PASS: unknown updater URL remains unsupported; no disk changes");return 0;
        }
        assert(updates::SetUpdateUrlRedirect(module,false,&address)&&"SpotX's existing update URL must be accepted without rewriting it on opt-out");
        assert(!updates::SetUpdateUrlRedirect(module,true,&address)&&GetLastError()==ERROR_INVALID_PARAMETER);
    }
    const char* restore=nullptr;
    assert(updates::SetUpdateUrlRedirect(module,true,&address,&restore));
    assert(address&&updates::UpdateUrlRedirected(address));
    const char* repeated=nullptr;
    assert(updates::SetUpdateUrlRedirect(module,true,&repeated,&restore)&&repeated==address);
    assert(updates::SetUpdateUrlRedirect(module,false,&repeated,&restore)&&repeated==address);
    assert(!updates::UpdateUrlRedirected(address));
    const auto expected=spotx?updates::spotx_url:updates::original_url;
    assert(!std::memcmp(address,expected,sizeof(updates::original_url)));
    assert(updates::SetUpdateUrlRedirect(module,false,&repeated,&restore)&&repeated==address);
    assert(!std::memcmp(address,expected,sizeof(updates::original_url)));
    assert(ReadFileBytes(argv[1])==before);
    FreeLibrary(module);

    const char* invalid=nullptr;
    assert(!updates::SetUpdateUrlRedirect(GetModuleHandleW(L"kernel32.dll"),true,&invalid));
    assert(!updates::SetUpdateUrlRedirect(GetModuleHandleW(nullptr),true,&invalid));
    std::printf("PASS: %s updater URL survives enable/disable toggles; disk DLL unchanged\n",spotx?"SpotX v7":"stock v2");
    return 0;
}
