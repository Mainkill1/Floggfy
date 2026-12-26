#pragma once
#include "windows_path.h"
#include <algorithm>
#include <filesystem>
#include <string>

namespace history {
// Resolve directory settings without probing disks or network shares.
inline std::filesystem::path ResolveDirectoryTemplate(const std::wstring& text,
    const std::wstring& save_dir,const std::wstring& spot_dir={}) {
    std::wstring expanded;
    for(size_t at=0;at<text.size();) {
        if(text.compare(at,9,L"{SpotDir}")==0) {
            if(spot_dir.empty())return {};
            expanded+=spot_dir;at+=9;
        } else if(text.compare(at,9,L"{SaveDir}")==0) {
            if(save_dir.empty())return {};
            expanded+=save_dir;at+=9;
        } else {
            if(text[at]<L' '||text[at]==L'{'||text[at]==L'}')return {};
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
    auto normalized=std::filesystem::path(path).lexically_normal().native();
    // MinGW's lexical normalization collapses the leading UNC pair.
    if(unc&&normalized.rfind(L"\\\\",0)!=0)normalized.insert(normalized.begin(),L'\\');
    return std::filesystem::path(normalized);
}
}
