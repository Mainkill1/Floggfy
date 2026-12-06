#define WIN32_LEAN_AND_MEAN
#include "playlist_export_protocol.h"
#include "../tooling/windows_utf8.h"
#include <algorithm>
#include <utility>

namespace history {
namespace {
bool Number(std::wstring_view text,std::uint64_t& value,std::uint64_t maximum) {
    if(text.empty()||text.size()>16)return false;
    value=0;
    for(auto c:text) {
        if(c<L'0'||c>L'9'||value>(maximum-unsigned(c-L'0'))/10)return false;
        value=value*10+unsigned(c-L'0');
    }
    return value<=maximum;
}
bool Decode(std::wstring_view text,std::wstring& result) {
    std::string bytes;
    auto hex=[](wchar_t c)->int {
        if(c>=L'0'&&c<=L'9')return c-L'0';
        if(c>=L'a'&&c<=L'f')return c-L'a'+10;
        if(c>=L'A'&&c<=L'F')return c-L'A'+10;
        return -1;
    };
    if(text.size()>24576)return false;
    for(size_t i=0;i<text.size();++i) {
        auto c=text[i];
        if(c==L'%') {
            if(i+2>=text.size()||hex(text[i+1])<0||hex(text[i+2])<0)return false;
            c=wchar_t(hex(text[i+1])*16+hex(text[i+2]));i+=2;
        } else if(c>127)return false;
        if(!c)return false;
        bytes+=char(c);
    }
    result.clear();
    return win32::AppendUtf8(result,bytes)&&result.size()<=4096;
}
std::string Ascii(std::wstring_view value) {
    if(std::any_of(value.begin(),value.end(),[](wchar_t c){return c>127;}))return {};
    return {value.begin(),value.end()};
}
} // namespace

PlaylistMessage PlaylistExportAssembly::Accept(std::wstring_view message,std::wstring& error) {
    error.clear();
    if(message.size()>65536)return PlaylistMessage::Rejected;
    auto result=PlaylistMessage::Unrelated;
    while(!message.empty()) {
        const auto end=message.find(L'\n');
        auto line=message.substr(0,end);
        const auto line_bytes=(line.size()+1)*sizeof(wchar_t);
        message=end==message.npos?std::wstring_view{}:message.substr(end+1);
        std::vector<std::wstring_view> fields;
        for(;;) {
            const auto pipe=line.find(L'|');fields.push_back(line.substr(0,pipe));
            if(pipe==line.npos)break;
            if(fields.size()>13)return PlaylistMessage::Rejected;
            line.remove_prefix(pipe+1);
        }
        std::uint64_t id=0,number=0;
        if(fields.size()<2||!Number(fields[0],id,1000000000000ULL))return PlaylistMessage::Rejected;
        if(id!=request_)continue;
        if(ended_||(bytes_+=line_bytes)>8*1024*1024)return PlaylistMessage::Rejected;
        result=PlaylistMessage::Accepted;
        if(fields[1]==L"error"&&fields.size()==3) {
            if(!Decode(fields[2],error))return PlaylistMessage::Rejected;
            ended_=true;return PlaylistMessage::Error;
        }
        if(fields[1]==L"begin"&&fields.size()==5&&!begun_) {
            snapshot.uri=Ascii(fields[2]);
            if(!ValidSpotifyUri(snapshot.uri,"spotify:playlist:")||!Decode(fields[3],snapshot.name)||
               snapshot.name.empty()||!Number(fields[4],number,10000))return PlaylistMessage::Rejected;
            expected_=size_t(number);snapshot.tracks.reserve(expected_);begun_=true;
        } else if(fields[1]==L"item"&&(fields.size()>=11&&fields.size()<=13)&&begun_&&snapshot.tracks.size()<expected_) {
            Catalog item;
            item.spotify_uri=Ascii(fields[3]);
            if(!Number(fields[2],number,10000)||number!=snapshot.tracks.size()||!ValidSpotifyMediaUri(item.spotify_uri)||
               !Decode(fields[4],item.title)||item.title.empty()||!Decode(fields[5],item.artist)||
               !Decode(fields[6],item.album)||!Decode(fields[7],item.folder_artist))return PlaylistMessage::Rejected;
            if(!Number(fields[8],number,10000000))return PlaylistMessage::Rejected;
            item.track=unsigned(number);
            if(!Number(fields[9],number,10000000))return PlaylistMessage::Rejected;
            item.disc=unsigned(number);
            if(!Number(fields[10],number,10000000))return PlaylistMessage::Rejected;
            item.duration=double(number);
            item.track_artist=item.artist;
            if(fields.size()>=12) {
                if(!Number(fields[11],number,9999))return PlaylistMessage::Rejected;
                item.year=unsigned(number);
            }
            if(fields.size()==13) {
                if(!Number(fields[12],number,1))return PlaylistMessage::Rejected;
                if(!number)snapshot.unavailable.insert(snapshot.tracks.size());
            }
            snapshot.tracks.push_back(std::move(item));
        } else if(fields[1]==L"end"&&fields.size()==2&&begun_&&snapshot.tracks.size()==expected_) {
            ended_=true;result=PlaylistMessage::Complete;
        } else return PlaylistMessage::Rejected;
    }
    return result;
}

} // namespace history
