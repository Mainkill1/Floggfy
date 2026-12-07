#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shlobj.h>
#include <cassert>
#include <cstdio>
#include <string>

int wmain() {
    wchar_t executable[32768]{};
    const auto length=GetModuleFileNameW(nullptr,executable,32768);assert(length&&length<32768);
    std::wstring expected(executable,length);expected.resize(expected.find_last_of(L"\\/")+1);
    expected+=L"TestLocalAppData";
    PWSTR local=nullptr,roaming=nullptr;
    assert(SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData,0,nullptr,&local)));
    assert(local&&expected==local);
    assert(SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData,0,nullptr,&roaming)));
    assert(roaming&&std::wstring(roaming)!=expected);
    CoTaskMemFree(local);CoTaskMemFree(roaming);
    std::puts("PASS: fixture Local AppData is isolated; other known folders retain their normal provider");
    return 0;
}
