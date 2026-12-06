#pragma once
#include "windows_path.h"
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
// Only known diagnostics are moved. A collision or locked/cross-volume directory
// remains in place for manual recovery; no media or wildcard matches are touched.
inline bool MigrateLegacyDiagnostics(const std::wstring& library_root,const std::wstring& data_root) {
    if(library_root.empty()||data_root.empty())return false;
    std::error_code error;
    std::filesystem::create_directories(data_root,error);
    if(error)return false;
    bool complete=true;
    struct Diagnostic {const wchar_t* name;bool directory;};
    constexpr Diagnostic diagnostics[]={
        {L"Floggfy.log",false},{L"Floggfy-diagnostics.log",false},{L"Floggfy-networking.log",false},
        {L"Floggfy-hook-diagnostics.log",false},{L"Floggfy-telemetry.log",false},{L"DumpStreams",true}
    };
    for(const auto& [name,directory]:diagnostics) {
        const auto source=std::filesystem::path(library_root)/name;
        const auto destination=std::filesystem::path(data_root)/name;
        if(source==destination)continue;
        const auto attributes=GetFileAttributesW(WindowsPath(source.wstring()).c_str());
        if(attributes==INVALID_FILE_ATTRIBUTES){if(!win32::PathMissing(GetLastError()))complete=false;continue;}
        if((attributes&FILE_ATTRIBUTE_REPARSE_POINT)||bool(attributes&FILE_ATTRIBUTE_DIRECTORY)!=directory) {
            complete=false;
            continue;
        }
        if(!MoveFileExW(WindowsPath(source.wstring()).c_str(),WindowsPath(destination.wstring()).c_str(),
                        MOVEFILE_COPY_ALLOWED|MOVEFILE_WRITE_THROUGH))complete=false;
    }
    return complete;
}
}
