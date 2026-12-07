#pragma once
#include "windows_path.h"
#include "history_settings.h"
#include <filesystem>
#include <cstdint>
#include <string>
#include <algorithm>

namespace history {
// Runtime state belongs beside Spotify, independently of the selected music library.
inline std::wstring RuntimeDataRoot(const std::wstring& settings_path) {
    return (std::filesystem::path(settings_path).parent_path() / L"Floggfy").wstring();
}
inline std::wstring LibraryIdentity(std::wstring root) {
    std::replace(root.begin(), root.end(), L'/', L'\\');
    // Extended paths and ordinary paths identify the same library.
    if(root.compare(0,8,L"\\\\?\\UNC\\")==0)root=L"\\\\"+root.substr(8);
    else if(root.compare(0,4,L"\\\\?\\")==0)root.erase(0,4);
    std::error_code error;
    auto path=std::filesystem::absolute(std::filesystem::path(root),error);
    if(error)return {};
    root=path.lexically_normal().wstring();
    while(root.size()>3&&root.back()==L'\\')root.pop_back();
    std::wstring folded(root.size(),L'\0');
    if(!LCMapStringEx(LOCALE_NAME_INVARIANT,LCMAP_UPPERCASE,root.data(),int(root.size()),
                     folded.data(),int(folded.size()),nullptr,nullptr,0))return {};
    // Fixed UTF-16 byte order and FNV-1a keep names stable across processes/builds.
    std::uint64_t hash=14695981039346656037ull;
    for(wchar_t ch:folded)for(unsigned shift:{0u,8u}) {
        hash^=(static_cast<unsigned>(ch)>>shift)&255u;hash*=1099511628211ull;
    }
    std::wstring result(16,L'0');
    for(int i=15;i>=0;--i){result[i]=L"0123456789abcdef"[hash&15];hash>>=4;}
    return result;
}
inline std::filesystem::path MarkedCatalogPath(const std::wstring& data_root,const std::wstring& library_root) {
    if(data_root.empty()||library_root.empty())return {};
    const auto identity=LibraryIdentity(library_root);
    if(identity.empty())return {};
    return std::filesystem::path(data_root)/L"Catalogs"/identity/L"Floggfy-marked.db";
}
// Template resolution is lexical only. In particular, an offline share is not probed.
inline std::filesystem::path FloggfyDataRoot(const Settings& settings,const std::wstring& library_root) {
    namespace fs=std::filesystem;
    if(settings.floggfy_data_location_invalid)return {};
    if(settings.floggfy_data_location==0)return settings.data_root;
    if(settings.floggfy_data_location==1)return library_root.empty()?fs::path{}:(fs::path(library_root)/L"Floggfy").lexically_normal();
    if(settings.floggfy_data_location!=2||settings.floggfy_log_dir_invalid)return {};
    const auto& text=settings.floggfy_log_dir;std::wstring expanded;
    for(size_t at=0;at<text.size();) {
        if(text.compare(at,9,L"{SpotDir}")==0) {
            if(settings.data_root.empty())return {};
            expanded+=fs::path(settings.data_root).parent_path().native();at+=9;
        } else if(text.compare(at,9,L"{SaveDir}")==0) {
            if(library_root.empty())return {};
            expanded+=library_root;at+=9;
        } else {
            if(text[at]==L'{'||text[at]==L'}')return {};
            expanded+=text[at++];
        }
    }
    if(expanded.empty())return {};
    const auto count=ExpandEnvironmentStringsW(expanded.c_str(),nullptr,0);
    if(!count||count>32767)return {};
    std::wstring path(count,L'\0');
    if(ExpandEnvironmentStringsW(expanded.c_str(),path.data(),count)!=count)return {};
    path.pop_back();std::replace(path.begin(),path.end(),L'/',L'\\');
    if(path.find_first_of(L"%\"<>|?*\r\n")!=path.npos)return {};
    const bool drive=path.size()>=3&&((path[0]>=L'A'&&path[0]<=L'Z')||
        (path[0]>=L'a'&&path[0]<=L'z'))&&path[1]==L':'&&path[2]==L'\\';
    bool unc=false;
    if(path.rfind(L"\\\\",0)==0) {
        const auto slash=path.find(L'\\',2);
        unc=slash!=path.npos&&slash>2&&slash+1<path.size()&&path[slash+1]!=L'\\';
    }
    if(!drive&&!unc)return {};
    for(size_t i=0;i<path.size();++i)if(path[i]==L':'&&!(drive&&i==1))return {};
    return fs::path(path).lexically_normal();
}
inline std::filesystem::path CatalogDatabasePath(const Settings& settings,const std::wstring& library_root) {
    return MarkedCatalogPath(FloggfyDataRoot(settings,library_root).native(),library_root);
}
inline std::wstring LogDirectory(const Settings& settings) {
    auto selected=FloggfyDataRoot(settings,settings.root);
    if(selected.empty()||LibraryIdentity(selected.native())==LibraryIdentity(settings.data_root))return settings.data_root;
    wchar_t computer[MAX_COMPUTERNAME_LENGTH+1]{};DWORD length=MAX_COMPUTERNAME_LENGTH+1;
    if(!GetComputerNameW(computer,&length))wcscpy_s(computer,L"local");
    return (selected/L"Logs"/(std::wstring(computer)+L"-"+std::to_wstring(GetCurrentProcessId()))).native();
}
}
