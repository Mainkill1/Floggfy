#define WIN32_LEAN_AND_MEAN
#include "playlist_export.h"
#include "../media/marked_recording.h"
#include "../media/recording_formats.h"
#include "../media/soggfy_lookup.h"
#include "../tooling/windows_utf8.h"
#include "../tooling/windows_file_write.h"
#include "../tooling/windows_handle.h"
#include <algorithm>
#include <atomic>
#include <filesystem>
#include <unordered_map>
#include <unordered_set>

namespace history { namespace {
namespace fs=std::filesystem;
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
std::wstring SingleLine(std::wstring text) {
    for(auto& c:text)if(c<32||c==127)c=L' ';
    return text;
}
std::string Utf8Text(const std::wstring& text) {
    if(text.empty())return {};
    const int size=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,text.data(),int(text.size()),nullptr,0,nullptr,nullptr);
    if(!size)throw std::runtime_error("invalid Unicode in playlist");
    std::string result(size,'\0');
    if(!WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,text.data(),int(text.size()),result.data(),size,nullptr,nullptr))
        throw std::runtime_error("cannot encode playlist");
    return result;
}
bool PlainDirectory(const fs::path& path) {
    const auto attributes=GetFileAttributesW(WindowsPath(path.native()).c_str());
    return attributes!=INVALID_FILE_ATTRIBUTES&&(attributes&FILE_ATTRIBUTE_DIRECTORY)&&!(attributes&FILE_ATTRIBUTE_REPARSE_POINT);
}
bool PlainFile(const fs::path& path) {
    const auto attributes=GetFileAttributesW(WindowsPath(path.native()).c_str());
    return win32::IsFile(attributes)&&!(attributes&FILE_ATTRIBUTE_REPARSE_POINT);
}
int FormatRank(const fs::path& path) {
    for(size_t i=0;i<kRecordingFormats.size();++i)
        if(!_wcsicmp(path.extension().c_str(),kRecordingFormats[i].extension))return int(i);
    return -1;
}
bool MatchesPlaylistFile(const fs::path& path,const Catalog& track,bool require_identity) {
    if(!PlainFile(path))return false;
    MarkedRecording recording;
    std::string detail;
    if(!ReadMarkedRecording(path.native(),recording,detail))return false;
    if(!recording.uri.empty())return recording.uri==track.spotify_uri;
    if(recording.soggfy_identity_conflict)return false;
    if(!recording.soggfy_track_id.empty())
        return ValidSpotifyTrackUri(track.spotify_uri)&&track.spotify_uri.compare(14,22,recording.soggfy_track_id)==0;
    return !require_identity;
}
bool Excluded(const fs::path& path) {
    const auto name=path.filename().native();
    for(const auto* excluded:{L"PlayLists",L"DumpStreams",L"Unmatched"})
        if(!_wcsicmp(name.c_str(),excluded))return true;
    return false;
}
bool Scan(const fs::path& root,const std::unordered_set<std::string>& wanted,
          std::unordered_map<std::string,fs::path>& found,std::wstring& error,
          PlaylistExportPermit permit=nullptr,void* context=nullptr) {
    if(wanted.empty())return true;
    std::error_code ec;
    fs::recursive_directory_iterator iterator(root,ec),end;
    size_t count=0;
    for(;!ec&&iterator!=end;iterator.increment(ec)) {
        if(permit&&!permit(context)){error=L"The save location changed.";return false;}
        if(++count>250000||iterator.depth()>32) {error=L"The local library exceeds the playlist scan limit.";return false;}
        const auto path=iterator->path();
        const auto attributes=GetFileAttributesW(WindowsPath(path.native()).c_str());
        if(attributes==INVALID_FILE_ATTRIBUTES) {error=L"A library path could not be inspected. Try exporting again.";return false;}
        if(attributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)) {
            if((attributes&FILE_ATTRIBUTE_REPARSE_POINT)||Excluded(path))iterator.disable_recursion_pending();
            continue;
        }
        const auto rank=FormatRank(path);
        if(rank<0)continue;
        MarkedRecording recording;std::string detail;
        if(!ReadMarkedRecording(path.native(),recording,detail)||!recording.complete||!wanted.count(recording.uri))continue;
        auto current=found.find(recording.uri);
        if(current==found.end())found.emplace(recording.uri,path);
        else if(rank<FormatRank(current->second)||
                (rank==FormatRank(current->second)&&_wcsicmp(path.c_str(),current->second.c_str())<0))current->second=path;
    }
    if(ec){error=L"The local library could not be scanned. Check folder access and try again.";return false;}
    return true;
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

bool WritePlaylistExport(const PlaylistSnapshot& snapshot,const PlaylistExportOptions& options,
                        PlaylistExportResult& result,std::wstring& error,PlaylistExportPermit permit,void* context) {
    result={};error.clear();std::wstring temporary;bool temporary_created=false;
    try {
        const auto root=fs::path(options.root).lexically_normal();
        if(!ValidSpotifyUri(snapshot.uri,"spotify:playlist:")||snapshot.tracks.size()>10000||
           !root.is_absolute()) {error=L"The playlist or save location is unavailable.";return false;}
        if(permit&&!permit(context)){error=L"The save location changed.";return false;}
        if(!EnsureDirectory(root.native())||!PlainDirectory(root)){error=L"The save location is unavailable.";return false;}
        const auto directory=root/L"PlayLists";
        if(!EnsureDirectory(directory.native())||!PlainDirectory(directory)) {error=L"Cannot create the PlayLists folder.";return false;}
        std::unordered_set<std::string> wanted;
        for(size_t index=0;index<snapshot.tracks.size();++index)
            if(options.include_unavailable||!snapshot.unavailable.count(index))wanted.insert(snapshot.tracks[index].spotify_uri);
        std::unordered_map<std::string,fs::path> found;
        if(!Scan(root,wanted,found,error,permit,context))return false;
        Catalog filename;filename.music_layout=MusicLayout::Flat;
        filename.title=snapshot.name.substr(0,70);
        if(!filename.title.empty()&&filename.title.back()>=0xd800&&filename.title.back()<=0xdbff)filename.title.pop_back();
        filename.title+=L" ["+std::wstring(snapshot.uri.end()-22,snapshot.uri.end())+L"]";
        result.path=OutputPath(directory.native(),filename,L".m3u8");
        std::string content="#EXTM3U\r\n#FLOGGFY-PLAYLIST:"+snapshot.uri+"\r\n#PLAYLIST:"+Utf8Text(SingleLine(snapshot.name))+"\r\n";
        for(size_t index=0;index<snapshot.tracks.size();++index) {
            if(!options.include_unavailable&&snapshot.unavailable.count(index)){++result.unavailable;continue;}
            auto item=snapshot.tracks[index];
            item.music_layout=options.layout;
            item.path_template=options.path_template;
            if(ValidSpotifyUri(item.spotify_uri,"spotify:episode:")) {item.kind=MediaKind::Podcast;item.show=item.album;}
            else if(!_wcsicmp(item.folder_artist.c_str(),L"Various Artists"))item.kind=MediaKind::VariousArtists;
            fs::path path;
            const auto match=found.find(item.spotify_uri);
            if(match!=found.end()&&PlainFile(match->second))path=match->second;
            else {
                // Existing exports and external files can lack Floggfy tags.
                // Probe the selected layout across formats without editing them.
                for(const auto& format:kRecordingFormats) {
                    const auto candidate=OutputPath(root.native(),item,format.extension,options.music_folder,options.track_numbers);
                    if(MatchesPlaylistFile(candidate,item,false)){path=candidate;break;}
                    for(const auto& alias:SoggfyRecordingAliases(candidate,item,options.track_numbers)) {
                        if(MatchesPlaylistFile(alias,item,true)){path=alias;break;}
                    }
                    if(!path.empty())break;
                }
            }
            const bool local=!path.empty();
            if(!local) {
                ++result.missing;
                if(options.missing_tracks==PlaylistMissingTracks::LocalOnly)continue;
                path=OutputPath(root.native(),item,options.extension,options.music_folder,options.track_numbers);
                if(PlainFile(path))path=DuplicateOutputPath(root.native(),item,options.extension,options.music_folder,options.track_numbers);
            }else ++result.local;
            const auto relative=path.lexically_normal().lexically_relative(directory);
            if(relative.empty()||relative.is_absolute())throw std::runtime_error("cannot make local playlist path");
            const auto label=item.artist.empty()?item.title:item.artist+L" - "+item.title;
            content+="#FLOGGFY-URI:"+item.spotify_uri+"\r\n#EXTINF:"+(item.duration>0?std::to_string(unsigned(item.duration)):std::string("-1"))+","+
                Utf8Text(SingleLine(label))+"\r\n"+(!local&&options.missing_tracks==PlaylistMissingTracks::SpotifyUris?
                item.spotify_uri:Utf8Text(relative.native()))+"\r\n";
        }
        static std::atomic<unsigned> serial{0};
        temporary=result.path+L"."+std::to_wstring(GetCurrentProcessId())+L"."+std::to_wstring(++serial)+L".tmp";
        {
            const win32::Handle file{CreateFileW(WindowsPath(temporary).c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_TEMPORARY,nullptr)};
            if(file.value==INVALID_HANDLE_VALUE)throw std::runtime_error("cannot create playlist");
            temporary_created=true;
            if(!WriteAllBytes(file.value,content.data(),content.size())||!FlushFileBuffers(file.value))
                throw std::runtime_error("cannot write playlist");
        }
        const auto target=GetFileAttributesW(WindowsPath(result.path).c_str());
        if(permit&&!permit(context))throw std::runtime_error("save location changed");
        if(target!=INVALID_FILE_ATTRIBUTES&&(target&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)))
            throw std::runtime_error("playlist destination is not a plain file");
        if(!MoveFileExW(WindowsPath(temporary).c_str(),WindowsPath(result.path).c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH))
            throw std::runtime_error("cannot replace playlist");
        return true;
    }catch(...) {
        if(temporary_created)DeleteFileW(WindowsPath(temporary).c_str());
        error=L"The playlist could not be saved. Check folder access or close the existing M3U8 file and try again.";
        return false;
    }
}

namespace {
struct PlaylistPathLine {size_t begin,end;std::string uri;};
struct RefreshFile {fs::path path;std::string text;std::vector<PlaylistPathLine> paths;};
bool ReadPlaylistBytes(HANDLE file,std::string& text) {
    constexpr DWORD limit=8*1024*1024;
    LARGE_INTEGER size{};
    if(!GetFileSizeEx(file,&size)||size.QuadPart<0||size.QuadPart>limit)return false;
    text.resize(size_t(size.QuadPart));
    DWORD read=0;
    return ReadFile(file,text.data(),DWORD(text.size()),&read,nullptr)&&read==text.size();
}
// Keep byte offsets so even unknown comments and original line endings survive.
bool ReadRefreshFile(const fs::path& path,RefreshFile& file) {
    const win32::Handle source{CreateFileW(WindowsPath(path.native()).c_str(),GENERIC_READ,FILE_SHARE_READ,
                                         nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr)};
    if(source.value==INVALID_HANDLE_VALUE||!ReadPlaylistBytes(source.value,file.text))return false;
    file.path=path;
    if(file.text.find('\0')!=std::string::npos)return false;
    std::wstring unicode;
    if(!win32::AppendUtf8(unicode,file.text))return false;
    bool generated=false,header=false;std::string pending;
    for(size_t begin=0;begin<file.text.size();) {
        const auto newline=file.text.find('\n',begin);
        auto end=newline==std::string::npos?file.text.size():newline;
        if(end>begin&&file.text[end-1]=='\r')--end;
        const std::string_view line(file.text.data()+begin,end-begin);
        if(begin==0)header=line=="#EXTM3U";
        constexpr std::string_view generator="#FLOGGFY-PLAYLIST:",identity="#FLOGGFY-URI:";
        if(line.substr(0,generator.size())==generator) {
            if(generated||!ValidSpotifyUri(line.substr(generator.size()),"spotify:playlist:"))return false;
            generated=true;
        }else if(line.substr(0,identity.size())==identity) {
            if(!pending.empty()||!ValidSpotifyMediaUri(line.substr(identity.size())))return false;
            pending=std::string(line.substr(identity.size()));
        }else if(!line.empty()&&line.front()!='#'&&!pending.empty()) {
            file.paths.push_back({begin,end,std::move(pending)});pending.clear();
            if(file.paths.size()>10000)return false;
        }
        begin=newline==std::string::npos?file.text.size():newline+1;
    }
    return header&&generated&&!file.paths.empty()&&pending.empty();
}
enum class RefreshReplacement { Updated,Failed,KeptBackup };
RefreshReplacement ReplaceRefreshFile(const RefreshFile& file,const std::string& text,
                        PlaylistExportPermit permit,void* context) {
    static std::atomic<unsigned> serial{0};
    const auto temporary=file.path.native()+L".refresh-"+std::to_wstring(GetCurrentProcessId())+
        L"-"+std::to_wstring(++serial)+L".tmp";
    const auto backup=temporary+L".previous";
    const win32::Handle output{CreateFileW(WindowsPath(temporary).c_str(),GENERIC_WRITE|DELETE,0,nullptr,
                                         CREATE_NEW,FILE_ATTRIBUTE_TEMPORARY,nullptr)};
    if(output.value==INVALID_HANDLE_VALUE)return RefreshReplacement::Failed;
    try {
        if(!WriteAllBytes(output.value,text.data(),text.size())||!FlushFileBuffers(output.value)||
           (permit&&!permit(context))||!PlainDirectory(file.path.parent_path()))
            throw std::runtime_error("playlist staging failed");
        const auto& destination=file.path.native();
        // Deny writes and moves while verifying the original, then rename that
        // same open file. Publication must never replace a racing save.
        const win32::Handle source{CreateFileW(WindowsPath(destination).c_str(),GENERIC_READ|DELETE,FILE_SHARE_READ,
            nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr)};
        BY_HANDLE_FILE_INFORMATION info{};
        std::string current;
        if(source.value==INVALID_HANDLE_VALUE||!GetFileInformationByHandle(source.value,&info)||
           (info.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT))||
           !ReadPlaylistBytes(source.value,current)||current!=file.text||
           !RenameWithoutReplacing(source.value,backup))
            throw std::runtime_error("playlist changed during rebuild");
        try {
            if(RenameWithoutReplacing(output.value,destination)) {
                win32::DeleteOnClose(source.value);
                return RefreshReplacement::Updated;
            }
        } catch(...) {}
        win32::DeleteOnClose(output.value);
        try {
            if(RenameWithoutReplacing(source.value,destination))return RefreshReplacement::Failed;
        } catch(...) {}
        return RefreshReplacement::KeptBackup;
    }catch(...) {
        win32::DeleteOnClose(output.value);
        return RefreshReplacement::Failed;
    }
}
} // namespace

bool RefreshPlaylistExports(const std::wstring& library,PlaylistRefreshResult& result,std::wstring& error,
                            PlaylistExportPermit permit,void* context) {
    result={};error.clear();
    try {
        const auto root=fs::path(library).lexically_normal(),directory=root/L"PlayLists";
        if(!root.is_absolute()||!PlainDirectory(root)||(permit&&!permit(context)))return false;
        const auto attributes=GetFileAttributesW(WindowsPath(directory.native()).c_str());
        if(attributes==INVALID_FILE_ATTRIBUTES&&win32::PathMissing(GetLastError()))return true;
        if(!PlainDirectory(directory))return false;
        std::error_code ec;std::vector<RefreshFile> files;std::unordered_set<std::string> wanted;
        size_t total=0,entries=0;
        for(fs::directory_iterator it(directory,ec),end;!ec&&it!=end;it.increment(ec)) {
            if(++entries>1000){error=L"Too many playlist files to refresh.";return false;}
            const auto path=it->path();
            if(_wcsicmp(path.extension().c_str(),L".m3u8")||!PlainFile(path))continue;
            if(permit&&!permit(context))return false;
            ++result.inspected;RefreshFile file;
            if(!ReadRefreshFile(path,file))continue;
            total+=file.text.size();
            if(total>32*1024*1024){error=L"Playlist files exceed the refresh size limit.";return false;}
            for(const auto& line:file.paths)wanted.insert(line.uri);
            files.push_back(std::move(file));
        }
        if(ec){error=L"The PlayLists folder could not be read.";return false;}
        if(files.empty())return true;
        std::unordered_map<std::string,fs::path> found;
        if(!Scan(root,wanted,found,error,permit,context))return false;
        bool kept_backup=false;
        for(const auto& file:files) {
            if(permit&&!permit(context))return false;
            std::string text;size_t copied=0;
            for(const auto& line:file.paths) {
                const auto match=found.find(line.uri);
                if(match==found.end()||!PlainFile(match->second))continue;
                const auto relative=match->second.lexically_normal().lexically_relative(directory);
                if(relative.empty()||relative.is_absolute())continue;
                text.append(file.text,copied,line.begin-copied);text+=Utf8Text(relative.native());copied=line.end;
            }
            if(!copied)continue;
            text.append(file.text,copied,std::string::npos);
            if(text==file.text)continue;
            const auto replacement=ReplaceRefreshFile(file,text,permit,context);
            if(replacement==RefreshReplacement::Updated)++result.updated;
            else {
                ++result.failed;
                kept_backup=kept_backup||replacement==RefreshReplacement::KeptBackup;
            }
        }
        if(result.failed) {
            error=L"Some playlists changed during rebuild or could not be replaced.";
            if(kept_backup)error+=L" Displaced originals are saved in .previous files.";
            return false;
        }
        return true;
    }catch(...) {error=L"Playlist refresh could not complete; existing files were retained.";return false;}
}
} // namespace history
