// Linked only into the separately named Windows fixture proxy. Startup tests
// must not change the host's Spotify folder permissions.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shlobj.h>
#include <cstring>
#include <string>

namespace {
using KnownFolder=HRESULT (WINAPI*)(REFKNOWNFOLDERID,DWORD,HANDLE,PWSTR*);
HRESULT WINAPI IsolatedKnownFolder(REFKNOWNFOLDERID id,DWORD flags,HANDLE token,PWSTR* output) {
    if(!IsEqualGUID(id,FOLDERID_LocalAppData)) {
        auto module=GetModuleHandleW(L"shell32.dll");
        if(!module)module=LoadLibraryW(L"shell32.dll");
        const auto address=module?GetProcAddress(module,"SHGetKnownFolderPath"):nullptr;
        KnownFolder original=nullptr;static_assert(sizeof(original)==sizeof(address));
        std::memcpy(&original,&address,sizeof(original));
        return original?original(id,flags,token,output):E_NOTIMPL;
    }
    if(!output)return E_POINTER;
    *output=nullptr;
    wchar_t executable[32768]{};
    const auto length=GetModuleFileNameW(nullptr,executable,32768);
    if(!length||length>=32768)return HRESULT_FROM_WIN32(ERROR_INVALID_NAME);
    std::wstring root(executable,length);
    const auto slash=root.find_last_of(L"\\/");
    if(slash==std::wstring::npos)return HRESULT_FROM_WIN32(ERROR_INVALID_NAME);
    root.resize(slash+1);root+=L"TestLocalAppData";
    if(!CreateDirectoryW(root.c_str(),nullptr)&&GetLastError()!=ERROR_ALREADY_EXISTS)
        return HRESULT_FROM_WIN32(GetLastError());
    const auto bytes=(root.size()+1)*sizeof(wchar_t);
    *output=static_cast<PWSTR>(CoTaskMemAlloc(bytes));
    if(!*output)return E_OUTOFMEMORY;
    std::memcpy(*output,root.c_str(),bytes);return S_OK;
}
}
extern "C" {
HRESULT WINAPI SHGetKnownFolderPath(REFKNOWNFOLDERID id,DWORD flags,HANDLE token,PWSTR* output) {
    return IsolatedKnownFolder(id,flags,token,output);
}
KnownFolder __imp_SHGetKnownFolderPath=IsolatedKnownFolder;
}
