#pragma once
#include "library_layout.h"

namespace history {
inline constexpr std::string_view kSoggfyTrackUrl="https://open.spotify.com/track/";
inline std::string_view SoggfyTrackId(std::string_view field,std::string_view value) {
    if((field!="COMMENT"&&field!="DESCRIPTION")||value.size()!=kSoggfyTrackUrl.size()+22||
       value.substr(0,kSoggfyTrackUrl.size())!=kSoggfyTrackUrl)return {};
    return value.substr(kSoggfyTrackUrl.size());
}

inline std::vector<std::wstring> SoggfyRecordingAliases(std::wstring_view base,const Catalog& catalog,bool track_numbers) {
    if(!catalog.track||base.size()<4||base.substr(base.size()-4)!=L".ogg"||!UsesFlatMusicLayout(catalog))return {};
    const auto slash=base.find_last_of(L"\\/");
    const std::wstring directory(base.substr(0,slash==base.npos?0:slash+1));
    auto title=base.substr(directory.size());
    if(track_numbers&&!HasMusicPathTemplate(catalog)) {
        const auto prefix=TrackNumberPrefix(catalog.track);
        if(title.substr(0,prefix.size())!=prefix)return {};
        title.remove_prefix(prefix.size());
    }
    const auto number=std::to_wstring(catalog.track);
    std::vector<std::wstring> paths{directory+number+L". "+std::wstring(title)};
    if(number.size()==1)paths.push_back(directory+L"0"+number+L". "+std::wstring(title));
    return paths;
}
}
