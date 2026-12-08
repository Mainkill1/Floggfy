#define WIN32_LEAN_AND_MEAN
#include "playlist_export.h"
#include "playlist_store.h"
#include "../media/marked_recording.h"
#include "../media/recording_formats.h"
#include "../media/soggfy_lookup.h"
#include "../tooling/text_encoding.h"
#include "../tooling/history_settings.h"
#include <algorithm>
#include "../tooling/windows_file_write.h"
#include "../tooling/windows_handle.h"
#include <cwctype>
#include <cstdio>
#include <filesystem>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace history { namespace {
namespace fs=std::filesystem;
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
std::wstring WideText(const std::string& text) {
    if(text.empty())return {};
    const int count=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,text.data(),int(text.size()),nullptr,0);
    if(!count)throw std::runtime_error("invalid playlist name");
    std::wstring result(count,L'\0');
    MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,text.data(),int(text.size()),result.data(),count);
    return result;
}
std::string UtcNow() {
    SYSTEMTIME now{};GetSystemTime(&now);char value[32];
    std::snprintf(value,sizeof(value),"%04u-%02u-%02uT%02u:%02u:%02uZ",now.wYear,now.wMonth,now.wDay,
                  now.wHour,now.wMinute,now.wSecond);
    return value;
}
std::wstring PlaylistFilename(std::wstring name) {
    for(auto& c:name)if(c<32||std::wstring_view(L"<>:\"/\\|?*").find(c)!=std::wstring_view::npos)c=L'-';
    if(name.size()>240)name.resize(240);
    if(!name.empty()&&name.back()>=0xd800&&name.back()<=0xdbff)name.pop_back();
    while(!name.empty()&&(name.back()==L'.'||name.back()==L' '))name.pop_back();
    if(name.empty())name=L"Playlist";
    auto base=name.substr(0,name.find(L'.'));
    for(auto& c:base)c=wchar_t(towupper(c));
    if(base==L"CON"||base==L"PRN"||base==L"AUX"||base==L"NUL"||
       (base.size()==4&&(base.substr(0,3)==L"COM"||base.substr(0,3)==L"LPT")&&base[3]>=L'1'&&base[3]<=L'9'))name=L"_"+name;
    return name;
}
bool PlainDirectory(const fs::path& path) {
    return IsPlainDirectoryPath(path.native());
}
bool PlainFile(const fs::path& path) {
    const auto attributes=GetFileAttributesW(WindowsPath(path.native()).c_str());
    return win32::IsFile(attributes)&&!(attributes&FILE_ATTRIBUTE_REPARSE_POINT);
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

fs::path LocalPath(const Catalog& source,const PlaylistExportOptions& options,
                   const std::unordered_map<std::string,fs::path>& found) {
    const auto match=found.find(source.spotify_uri);
    if(match!=found.end()&&PlainFile(match->second))return match->second;
    auto item=source;item.music_layout=options.layout;item.path_template=options.path_template;
    if(ValidSpotifyUri(item.spotify_uri,"spotify:episode:")){item.kind=MediaKind::Podcast;item.show=item.album;}
    else if(!_wcsicmp(item.folder_artist.c_str(),L"Various Artists"))item.kind=MediaKind::VariousArtists;
    for(const auto& format:kRecordingFormats) {
        const auto candidate=OutputPath(options.root,item,format.extension,options.music_folder,options.track_numbers);
        if(MatchesPlaylistFile(candidate,item,false))return candidate;
        for(const auto& alias:SoggfyRecordingAliases(candidate,item,options.track_numbers))
            if(MatchesPlaylistFile(alias,item,true))return alias;
    }
    return {};
}
fs::path VerifiedPlaylistAudio(const fs::path& root,const std::wstring& path,const Catalog& track) {
    const auto audio=fs::path(path).lexically_normal();
    const auto relative=audio.lexically_relative(root);
    if(!audio.is_absolute()||relative.empty()||relative.has_root_path())throw std::runtime_error("invalid audio path");
    auto ancestor=root;
    for(const auto& part:relative) {
        if(part==L".."||part==L"."||part.native().find(L':')!=std::wstring::npos)throw std::runtime_error("invalid audio path");
        ancestor/=part;
        if(ancestor!=audio&&!PlainDirectory(ancestor))throw std::runtime_error("invalid audio directory");
    }
    MarkedRecording recording;std::string reason;
    if(!PlainFile(audio)||!ReadMarkedRecording(audio.native(),recording,reason)||!recording.complete||recording.uri!=track.spotify_uri)
        throw std::runtime_error("recording identity unavailable");
    return audio;
}
bool ReadPlaylistBytes(HANDLE file,std::string& text);

// Keep both file handles through SQLite commit. Rollback removes only our new
// file, and restores the displaced original without replacing a racing edit.
class PlaylistPublication {
    StagingFile output_;
    win32::Handle previous_;
    std::wstring temporary_,destination_;
    bool displaced_=false,published_=false,finished_=false;
public:
    ~PlaylistPublication(){if(!finished_)Rollback();}
    bool Prepare(const fs::path& path,const std::string& text,const std::string* expected,
                 PlaylistExportPermit permit,void* context) {
        destination_=path.native();
        temporary_=UniqueSibling((path.parent_path()/L".floggfy-playlist").native(),L".refresh-")+L".tmp";
        if(!output_.WriteNew(temporary_,text.data(),text.size(),FILE_ATTRIBUTE_TEMPORARY)||
           (permit&&!permit(context))||!PlainDirectory(path.parent_path()))return false;
        const auto attributes=GetFileAttributesW(WindowsPath(destination_).c_str());
        if(attributes!=INVALID_FILE_ATTRIBUTES) {
            previous_.value=CreateFileW(WindowsPath(destination_).c_str(),GENERIC_READ|DELETE,FILE_SHARE_READ,
                                       nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
            BY_HANDLE_FILE_INFORMATION info{};std::string current;
            if(previous_.value==INVALID_HANDLE_VALUE||!GetFileInformationByHandle(previous_.value,&info)||
               (info.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT))||
               (expected&&(!ReadPlaylistBytes(previous_.value,current)||current!=*expected))||
               !RenameWithoutReplacing(previous_.value,temporary_+L".previous"))return false;
            displaced_=true;
        }else if(expected||!win32::PathMissing(GetLastError()))return false;
        published_=output_.Publish(destination_);
        return published_;
    }
    bool Rollback() noexcept {
        try {
            if(published_) {
                if(!output_.Retract(temporary_))return false;
                published_=false;
            }
            if(displaced_&&!RenameWithoutReplacing(previous_.value,destination_))return false;
            finished_=true;
            return true;
        }catch(...){return false;}
    }
    void Accept() noexcept {
        if(displaced_)win32::DeleteOnClose(previous_.value);
        finished_=true;
    }
};
} // namespace

bool WritePlaylistExport(const PlaylistSnapshot& snapshot,const PlaylistExportOptions& options,
                        PlaylistExportResult& result,std::wstring& error,PlaylistExportPermit permit,void* context) {
    result={};error.clear();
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
            wanted.insert(snapshot.tracks[index].spotify_uri);
        std::unordered_map<std::string,fs::path> found;
        // Serialize the first path snapshot/registration with save notifications.
        // A notification arriving now must wait until this membership is visible.
        PlaylistDatabase database;
        if(!database.Open(root)||!database.Begin()||!database.Lookup(root,wanted,found,permit,context))
            throw std::runtime_error("cannot read playlist recordings");
        std::vector<fs::path> paths;paths.reserve(snapshot.tracks.size());
        for(const auto& track:snapshot.tracks) {
            if(permit&&!permit(context))throw std::runtime_error("save location changed");
            paths.push_back(LocalPath(track,options,found));
        }
        result.path=(directory/(PlaylistFilename(snapshot.name)+L".m3u8")).native();
        const auto saved_utc=UtcNow();
        std::string content="#EXTM3U\r\n#FLOGGFY-PLAYLIST:"+snapshot.uri+"\r\n#FLOGGFY-SAVED:"+saved_utc+
            "\r\n#PLAYLIST:"+Utf8Text(SingleLine(snapshot.name))+"\r\n#FLOGGFY-INCLUDE-UNAVAILABLE:"+
            (options.include_unavailable?"1":"0")+"\r\n";
        for(size_t index=0;index<snapshot.tracks.size();++index) {
            if(!options.include_unavailable&&snapshot.unavailable.count(index)){++result.unavailable;continue;}
            auto item=snapshot.tracks[index];
            item.music_layout=options.layout;
            item.path_template=options.path_template;
            if(ValidSpotifyUri(item.spotify_uri,"spotify:episode:")) {item.kind=MediaKind::Podcast;item.show=item.album;}
            else if(!_wcsicmp(item.folder_artist.c_str(),L"Various Artists"))item.kind=MediaKind::VariousArtists;
            fs::path path=paths[index];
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
        if(!database.Store(snapshot,paths,result.path,saved_utc))
            throw std::runtime_error("cannot persist playlist details");
        PlaylistPublication publication;
        if(!publication.Prepare(result.path,content,nullptr,permit,context))
            throw std::runtime_error("cannot replace playlist");
        if(!database.Commit())throw std::runtime_error("cannot commit playlist details");
        publication.Accept();
        return true;
    }catch(...) {
        error=L"The playlist could not be saved. Check folder access or close the existing M3U8 file and try again.";
        return false;
    }
}

bool ReadPlaylistDetails(const std::wstring& library,const std::string& uri,PlaylistDetails& details,std::wstring& error) {
    details={};error.clear();
    try {
        const auto root=fs::path(library).lexically_normal();
        if(!root.is_absolute()||!ValidSpotifyUri(uri,"spotify:playlist:"))return false;
        PlaylistDatabase db;
        if(!db.Open(root)){error=L"The Saved database could not be read.";return false;}
        const auto status=db.ReadObservation(uri,details);
        if(status==PlaylistReadResult::Error)error=L"The playlist details could not be read.";
        return status==PlaylistReadResult::Found;
    }catch(...){error=L"The playlist details could not be read.";return false;}
}
bool UpdatePlaylistDetails(const PlaylistSnapshot& snapshot,const PlaylistExportOptions& options,
                           PlaylistDetails& details,std::wstring& error,PlaylistExportPermit permit,void* context) {
    details={};error.clear();
    try {
        const auto root=fs::path(options.root).lexically_normal();
        if(!root.is_absolute()||!ValidSpotifyUri(snapshot.uri,"spotify:playlist:")||snapshot.tracks.size()>10000||
           (permit&&!permit(context)))return false;
        std::unordered_set<std::string> wanted;
        for(const auto& track:snapshot.tracks)wanted.insert(track.spotify_uri);
        std::unordered_map<std::string,fs::path> found;
        PlaylistDatabase db;
        // First-time live membership must be visible before an arriving save
        // notification can finish, just like an explicit extraction.
        if(!db.Open(root)||!db.Begin()||!db.Lookup(root,wanted,found,permit,context)) {
            error=L"The Saved database could not be read.";return false;
        }
        std::vector<fs::path> paths;paths.reserve(snapshot.tracks.size());
        for(const auto& track:snapshot.tracks) {
            if(permit&&!permit(context))return false;
            paths.push_back(LocalPath(track,options,found));
        }
        if(!db.StoreObservation(snapshot,paths)||(permit&&!permit(context))||!db.Commit()||db.ReadObservation(snapshot.uri,details)!=PlaylistReadResult::Found) {
            error=L"The playlist details could not be saved.";return false;
        }
        return true;
    }catch(...){error=L"The playlist details could not be saved.";return false;}
}

namespace {
struct PlaylistPathLine {size_t begin,end,entry_begin,next;std::string uri;};
struct RefreshFile {fs::path path;std::string text,uri,saved_utc;std::wstring name;int include_unavailable=-1;std::vector<PlaylistPathLine> paths;};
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
    if(!text_encoding::ValidUtf8(file.text,text_encoding::Ascii::NoNull))return false;
    bool generated=false,header=false;std::string pending;size_t entry_begin=0;
    for(size_t begin=0;begin<file.text.size();) {
        const auto newline=file.text.find('\n',begin);
        auto end=newline==std::string::npos?file.text.size():newline;
        if(end>begin&&file.text[end-1]=='\r')--end;
        const std::string_view line(file.text.data()+begin,end-begin);
        if(begin==0)header=line=="#EXTM3U";
        constexpr std::string_view generator="#FLOGGFY-PLAYLIST:",identity="#FLOGGFY-URI:";
        if(line.substr(0,generator.size())==generator) {
            if(generated||!ValidSpotifyUri(line.substr(generator.size()),"spotify:playlist:"))return false;
            generated=true;file.uri=std::string(line.substr(generator.size()));
        }else if(line.substr(0,15)=="#FLOGGFY-SAVED:") {
            const auto date=std::string(line.substr(15));
            if(ValidMarkedDate(date))file.saved_utc=date;
        }else if(line.substr(0,10)=="#PLAYLIST:") {
            file.name=WideText(std::string(line.substr(10)));
        }else if(line.substr(0,29)=="#FLOGGFY-INCLUDE-UNAVAILABLE:") {
            const auto policy=line.substr(29);
            if(file.include_unavailable!=-1||(policy!="0"&&policy!="1"))return false;
            file.include_unavailable=policy=="1"?1:0;
        }else if(line.substr(0,identity.size())==identity) {
            if(!pending.empty()||!ValidSpotifyMediaUri(line.substr(identity.size())))return false;
            pending=std::string(line.substr(identity.size()));entry_begin=begin;
        }else if(!line.empty()&&line.front()!='#'&&!pending.empty()) {
            file.paths.push_back({begin,end,entry_begin,newline==std::string::npos?file.text.size():newline+1,std::move(pending)});pending.clear();
            if(file.paths.size()>10000)return false;
        }
        begin=newline==std::string::npos?file.text.size():newline+1;
    }
    return header&&generated&&pending.empty();
}
enum class RefreshReplacement { Updated,Failed,KeptBackup };
RefreshReplacement ReplaceRefreshFile(const RefreshFile& file,const std::string& text,
                        PlaylistExportPermit permit,void* context) {
    PlaylistPublication publication;
    try {
        if(publication.Prepare(file.path,text,&file.text,permit,context)) {
            publication.Accept();
            return RefreshReplacement::Updated;
        }
    }catch(...) {}
    return publication.Rollback()?RefreshReplacement::Failed:RefreshReplacement::KeptBackup;
}
} // namespace

static bool UpdateSavedPlaylistTrack(const std::wstring& library,const std::string& playlist_uri,
                             const std::wstring& audio_path,const Catalog& track,
                             PlaylistDetails& details,std::wstring& error,PlaylistExportPermit permit=nullptr,void* context=nullptr) {
    details={};error.clear();
    try {
        const auto root=fs::path(library).lexically_normal();
        if(!root.is_absolute()||!PlainDirectory(root)||!ValidSpotifyUri(playlist_uri,"spotify:playlist:")||
           !ValidSpotifyMediaUri(track.spotify_uri))throw std::runtime_error("invalid playlist update");
        PlaylistDatabase database;
        if(!database.Open(root)||!database.Begin())throw std::runtime_error("cannot open playlist details");
        if(database.Read(playlist_uri,details,false)==PlaylistReadResult::Error)throw std::runtime_error("cannot read playlist details");
        if(!details.saved){details={};return true;}
        const auto path=fs::path(details.path).lexically_normal();
        if(path.parent_path()!=root/L"PlayLists")throw std::runtime_error("invalid playlist path");
        const auto attributes=GetFileAttributesW(WindowsPath(path.native()).c_str());
        if(attributes==INVALID_FILE_ATTRIBUTES&&win32::PathMissing(GetLastError())){details={};return true;}
        if(!win32::IsFile(attributes)||(attributes&FILE_ATTRIBUTE_REPARSE_POINT)||!PlainDirectory(path.parent_path()))
            throw std::runtime_error("invalid playlist path");
        std::vector<PlaylistStoredEntry> entries;
        if(!database.ReadEntries(playlist_uri,entries))throw std::runtime_error("cannot read playlist order");
        if(std::none_of(entries.begin(),entries.end(),[&](const auto& entry){return entry.uri==track.spotify_uri;})){details={};return true;}
        if(permit&&!permit(context))throw std::runtime_error("save location changed");
        const auto audio=VerifiedPlaylistAudio(root,audio_path,track);
        RefreshFile file;
        if(!ReadRefreshFile(path,file)||file.uri!=playlist_uri)throw std::runtime_error("playlist identity changed");
        const bool include_unavailable=file.include_unavailable<0?GetSettings().playlist_include_unavailable:file.include_unavailable!=0;
        // Existing entries must still follow the persisted full Spotify order.
        // Only the arriving song may fill gaps in that sequence.
        constexpr size_t absent=size_t(-1);
        std::vector<size_t> present(entries.size(),absent);size_t position=0;
        for(size_t line=0;line<file.paths.size();++line) {
            while(position<entries.size()&&(entries[position].uri!=file.paths[line].uri||
                  (!include_unavailable&&entries[position].unavailable)))++position;
            if(position==entries.size())throw std::runtime_error("playlist order changed");
            present[position++]=line;
        }
        const auto relative=audio.lexically_relative(path.parent_path());
        if(relative.empty()||relative.is_absolute())throw std::runtime_error("cannot make playlist path");
        const auto replacement=Utf8Text(relative.native());
        const auto newline=file.text.find('\n');
        const std::string eol=newline!=std::string::npos&&newline&&file.text[newline-1]=='\r'?"\r\n":"\n";
        const auto label=track.artist.empty()?track.title:track.artist+L" - "+track.title;
        const auto block="#FLOGGFY-URI:"+track.spotify_uri+eol+"#EXTINF:"+
            (track.duration>0?std::to_string(unsigned(track.duration)):std::string("-1"))+","+
            Utf8Text(SingleLine(label))+eol+replacement+eol;
        struct Edit {size_t begin,end;std::string text;};std::vector<Edit> edits;
        for(size_t index=0;index<entries.size();++index) {
            if(entries[index].uri!=track.spotify_uri||(!include_unavailable&&entries[index].unavailable))continue;
            if(present[index]!=absent) {
                const auto& line=file.paths[present[index]];
                if(file.text.compare(line.begin,line.end-line.begin,replacement))edits.push_back({line.begin,line.end,replacement});
            }else {
                size_t offset=file.text.size();
                const auto next=std::find_if(present.begin()+index+1,present.end(),[&](size_t line){return line!=absent;});
                if(next!=present.end())offset=file.paths[*next].entry_begin;
                else if(!file.paths.empty())offset=file.paths.back().next;
                edits.push_back({offset,offset,(offset&&file.text[offset-1]!='\n'?eol:std::string())+block});
            }
        }
        std::stable_sort(edits.begin(),edits.end(),[](const auto& a,const auto& b){return a.begin<b.begin;});
        std::string text;size_t copied=0;
        for(const auto& edit:edits) {
            text.append(file.text,copied,edit.begin-copied);text+=edit.text;copied=edit.end;
        }
        text.append(file.text,copied,std::string::npos);
        if(!database.UpdateTrackPath(playlist_uri,track.spotify_uri,audio)||(permit&&!permit(context)))
            throw std::runtime_error("cannot update playlist details");
        {
            PlaylistPublication publication;
            if(text!=file.text&&!publication.Prepare(file.path,text,&file.text,permit,context))
                throw std::runtime_error("cannot replace playlist");
            if(!database.Commit())throw std::runtime_error("cannot commit playlist details");
            publication.Accept();
        }
        if(database.Read(playlist_uri,details)!=PlaylistReadResult::Found)throw std::runtime_error("cannot read playlist details");
        return true;
    }catch(...) {
        error=L"The saved playlist could not be updated. Check folder access or close the M3U8 file and try again.";
        return false;
    }
}

bool RefreshSavedPlaylistsForTrack(const std::wstring& library,const std::wstring& audio_path,
                                  const Catalog& track,std::wstring& error,PlaylistExportPermit permit,void* context) {
    error.clear();
    try {
        const auto root=fs::path(library).lexically_normal();
        if(!root.is_absolute()||!PlainDirectory(root)||!ValidSpotifyMediaUri(track.spotify_uri)||
           (permit&&!permit(context)))throw std::runtime_error("invalid playlist refresh");
        PlaylistDatabase database;std::vector<std::string> playlists;bool registered=false;
        // Wait for an in-flight export to register its membership before reading.
        // Release this barrier before each update opens its own transaction.
        if(!database.Open(root)||!database.Begin()||!database.HasMembership(track.spotify_uri,registered))
            throw std::runtime_error("cannot read playlist memberships");
        if(registered&&!database.UpdateLiveTrackPath(track.spotify_uri,VerifiedPlaylistAudio(root,audio_path,track)))
            throw std::runtime_error("cannot update live playlist counts");
        if(!database.SavedPlaylistsContaining(track.spotify_uri,playlists))throw std::runtime_error("cannot read saved playlists");
        if((permit&&!permit(context))||!database.Commit())throw std::runtime_error("cannot commit playlist counts");
        bool success=true;
        for(const auto& uri:playlists) {
            if(permit&&!permit(context))throw std::runtime_error("save location changed");
            PlaylistDetails details;std::wstring detail;
            if(!UpdateSavedPlaylistTrack(root.native(),uri,audio_path,track,details,detail,permit,context)) {
                success=false;if(error.empty())error=std::move(detail);
            }
        }
        return success;
    }catch(...) {
        error=L"The saved playlists containing this song could not be updated.";return false;
    }
}

bool RefreshPlaylistExports(const std::wstring& library,PlaylistRefreshResult& result,std::wstring& error,
                            PlaylistExportPermit permit,void* context) {
    result={};error.clear();
    try {
        const auto root=fs::path(library).lexically_normal(),directory=root/L"PlayLists";
        if(!root.is_absolute()||!PlainDirectory(root)||(permit&&!permit(context)))return false;
        const auto attributes=GetFileAttributesW(WindowsPath(directory.native()).c_str());
        if(attributes==INVALID_FILE_ATTRIBUTES&&win32::PathMissing(GetLastError())) {
            PlaylistDatabase db;
            return db.Open(root)&&db.RefreshCounts(root,permit,context);
        }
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
        PlaylistDatabase database;
        if(!database.Open(root)||!database.RefreshCounts(root,permit,context)) {
            error=L"The playlist details could not be refreshed in the Saved database.";return false;
        }
        if(files.empty())return true;
        std::unordered_map<std::string,fs::path> found;
        constexpr unsigned attempts=2;
        for(unsigned attempt=0;attempt<attempts;++attempt) {
            sqlite3_int64 version=0;
            found.clear();
            if(!database.DataVersion(version)||!database.Lookup(root,wanted,found,permit,context)||
               (permit&&!permit(context))) {
                error=L"The Saved database could not be read.";return false;
            }
            const auto batch=database.Begin(version);
            if(batch==PlaylistWriteResult::Started)break;
            if(batch==PlaylistWriteResult::Error||attempt+1==attempts) {
                error=L"The Saved database could not be verified for rebuild.";return false;
            }
        }
        // Older generated files carry enough ordered URI evidence to seed
        // their details when no persisted Spotify snapshot is available.
        for(auto& file:files) {
            // The file was read before this transaction. Another extraction may
            // have replaced it and registered a new owner while we waited.
            RefreshFile current;
            if(!ReadRefreshFile(file.path,current)||current.text!=file.text) {file.paths.clear();continue;}
            PlaylistDetails existing;
            const auto status=database.Read(file.uri,existing);
            if(status==PlaylistReadResult::Error) {
                error=L"The playlist details could not be read from the Saved database.";return false;
            }
            if(status==PlaylistReadResult::Found&&existing.saved)continue;
            PlaylistSnapshot snapshot;snapshot.uri=file.uri;
            snapshot.name=file.name.empty()?file.path.stem().native():file.name;
            std::vector<fs::path> paths;
            for(const auto& line:file.paths) {
                Catalog track;track.spotify_uri=line.uri;snapshot.tracks.push_back(std::move(track));
                const auto match=found.find(line.uri);paths.push_back(match==found.end()?fs::path{}:match->second);
            }
            if(!database.Store(snapshot,paths,file.path.native(),file.saved_utc,PlaylistStoreMode::LegacyImport)) {
                error=L"The legacy playlist details could not be saved.";return false;
            }
        }
        if((permit&&!permit(context))||!database.Commit()) {
            error=L"The legacy playlist details could not be saved.";return false;
        }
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
