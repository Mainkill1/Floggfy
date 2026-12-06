#pragma once
#include <string_view>
namespace history {
inline constexpr wchar_t kDefaultMusicPathTemplate[]=L"{AlbumArtist}/{Year} - {Album}/{TrackNumber} - {Title}";
inline bool ValidMusicPathTemplate(std::wstring_view text) noexcept {
    if(text.empty())return true;
    if(text.size()>1024)return false;
    size_t component=0,depth=0;
    for(size_t i=0;i<=text.size();++i) {
        if(i==text.size()||text[i]==L'/'||text[i]==L'\\') {
            const auto part=text.substr(component,i-component);
            if(part.empty()||part==L"."||part==L".."||++depth>16)return false;
            component=i+1;continue;
        }
        const auto ch=text[i];
        if(ch<32||ch==127||std::wstring_view(L"<>:\"|?*").find(ch)!=std::wstring_view::npos)return false;
        if(ch==L'{') {
            const auto end=text.find(L'}',i+1);
            if(end==text.npos)return false;
            const auto token=text.substr(i+1,end-i-1);
            if(token!=L"AlbumArtist"&&token!=L"Artist"&&token!=L"Album"&&token!=L"Title"&&
               token!=L"Year"&&token!=L"TrackNumber"&&token!=L"DiscNumber")return false;
            i=end;
        }else if(ch==L'}')return false;
    }
    return true;
}
}
