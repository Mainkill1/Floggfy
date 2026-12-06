#define WIN32_LEAN_AND_MEAN
#include "playlist_export.h"
#include "playlist_store.h"
#include "../media/marked_recording.h"
#include "../media/recording_formats.h"
#include "../media/soggfy_lookup.h"
#include "../tooling/text_encoding.h"
#include "../tooling/windows_file_write.h"
#include "../tooling/windows_handle.h"
#include <cwctype>
#include <cstdio>
#include <atomic>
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
    const auto attributes=GetFileAttributesW(WindowsPath(path.native()).c_str());
    return attributes!=INVALID_FILE_ATTRIBUTES&&(attributes&FILE_ATTRIBUTE_DIRECTORY)&&!(attributes&FILE_ATTRIBUTE_REPARSE_POINT);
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

bool Scan(const fs::path& root,const std::unordered_set<std::string>& wanted,
          std::unordered_map<std::string,fs::path>& found,std::wstring& error,
          PlaylistExportPermit permit=nullptr,void* context=nullptr) {
    PlaylistDatabase db;
    if(!db.Open(root)||!db.Lookup(root,wanted,found,permit,context)) {
        error=L"The Saved database could not be read, or the save location changed. Rebuild the Saved database and try again.";
        return false;
    }
    return true;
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
} // namespace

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
            wanted.insert(snapshot.tracks[index].spotify_uri);
        std::unordered_map<std::string,fs::path> found;
        if(!Scan(root,wanted,found,error,permit,context))return false;
        result.path=(directory/(PlaylistFilename(snapshot.name)+L".m3u8")).native();
        const auto saved_utc=UtcNow();
        std::string content="#EXTM3U\r\n#FLOGGFY-PLAYLIST:"+snapshot.uri+"\r\n#FLOGGFY-SAVED:"+saved_utc+
            "\r\n#PLAYLIST:"+Utf8Text(SingleLine(snapshot.name))+"\r\n";
        for(size_t index=0;index<snapshot.tracks.size();++index) {
            if(!options.include_unavailable&&snapshot.unavailable.count(index)){++result.unavailable;continue;}
            auto item=snapshot.tracks[index];
            item.music_layout=options.layout;
            item.path_template=options.path_template;
            if(ValidSpotifyUri(item.spotify_uri,"spotify:episode:")) {item.kind=MediaKind::Podcast;item.show=item.album;}
            else if(!_wcsicmp(item.folder_artist.c_str(),L"Various Artists"))item.kind=MediaKind::VariousArtists;
            fs::path path=LocalPath(item,options,found);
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
        temporary=(directory/(L".floggfy-playlist-"+std::to_wstring(GetCurrentProcessId())+L"."+std::to_wstring(++serial)+L".tmp")).native();
        {
            const win32::Handle file{CreateFileW(WindowsPath(temporary).c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_TEMPORARY,nullptr)};
            if(file.value==INVALID_HANDLE_VALUE)throw std::runtime_error("cannot create playlist");
            temporary_created=true;
            if(!WriteAllBytes(file.value,content.data(),content.size())||!FlushFileBuffers(file.value))
                throw std::runtime_error("cannot write playlist");
        }
        std::vector<fs::path> paths;paths.reserve(snapshot.tracks.size());
        for(const auto& track:snapshot.tracks)paths.push_back(LocalPath(track,options,found));
        PlaylistDatabase database;
        if(!database.Open(root)||!database.Begin()||!database.Store(snapshot,paths,result.path,saved_utc))
            throw std::runtime_error("cannot persist playlist details");
        const auto target=GetFileAttributesW(WindowsPath(result.path).c_str());
        if(permit&&!permit(context))throw std::runtime_error("save location changed");
        if(target!=INVALID_FILE_ATTRIBUTES&&(target&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)))
            throw std::runtime_error("playlist destination is not a plain file");
        if(!MoveFileExW(WindowsPath(temporary).c_str(),WindowsPath(result.path).c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH))
            throw std::runtime_error("cannot replace playlist");
        if(!database.Commit())throw std::runtime_error("cannot commit playlist details");
        return true;
    }catch(...) {
        if(temporary_created)DeleteFileW(WindowsPath(temporary).c_str());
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
        return db.Read(uri,details);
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
        if(!Scan(root,wanted,found,error,permit,context))return false;
        std::vector<fs::path> paths;paths.reserve(snapshot.tracks.size());
        for(const auto& track:snapshot.tracks) {
            if(permit&&!permit(context))return false;
            paths.push_back(LocalPath(track,options,found));
        }
        PlaylistDatabase db;
        if(!db.Open(root)||!db.Begin()||!db.Store(snapshot,paths)||(permit&&!permit(context))||!db.Commit()||!db.Read(snapshot.uri,details)) {
            error=L"The playlist details could not be saved.";return false;
        }
        return true;
    }catch(...){error=L"The playlist details could not be saved.";return false;}
}

namespace {
struct PlaylistPathLine {size_t begin,end;std::string uri;};
struct RefreshFile {fs::path path;std::string text,uri,saved_utc;std::wstring name;std::vector<PlaylistPathLine> paths;};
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
            generated=true;file.uri=std::string(line.substr(generator.size()));
        }else if(line.substr(0,15)=="#FLOGGFY-SAVED:") {
            const auto date=std::string(line.substr(15));
            if(ValidMarkedDate(date))file.saved_utc=date;
        }else if(line.substr(0,10)=="#PLAYLIST:") {
            file.name=WideText(std::string(line.substr(10)));
        }else if(line.substr(0,identity.size())==identity) {
            if(!pending.empty()||!ValidSpotifyMediaUri(line.substr(identity.size())))return false;
            pending=std::string(line.substr(identity.size()));
        }else if(!line.empty()&&line.front()!='#'&&!pending.empty()) {
            file.paths.push_back({begin,end,std::move(pending)});pending.clear();
            if(file.paths.size()>10000)return false;
        }
        begin=newline==std::string::npos?file.text.size():newline+1;
    }
    return header&&generated&&pending.empty();
}
enum class RefreshReplacement { Updated,Failed,KeptBackup };
RefreshReplacement ReplaceRefreshFile(const RefreshFile& file,const std::string& text,
                        PlaylistExportPermit permit,void* context) {
    const auto temporary=UniqueSibling((file.path.parent_path()/L".floggfy-playlist").native(),L".refresh-")+L".tmp";
    const auto backup=temporary+L".previous";
    try {
        StagingFile output;
        if(!output.WriteNew(temporary,text.data(),text.size(),FILE_ATTRIBUTE_TEMPORARY)||
           (permit&&!permit(context))||!PlainDirectory(file.path.parent_path()))
            return RefreshReplacement::Failed;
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
            return RefreshReplacement::Failed;
        try {
            if(output.Publish(destination)) {
                win32::DeleteOnClose(source.value);
                return RefreshReplacement::Updated;
            }
        } catch(...) {}
        try {
            if(RenameWithoutReplacing(source.value,destination))return RefreshReplacement::Failed;
        } catch(...) {}
        return RefreshReplacement::KeptBackup;
    }catch(...) {return RefreshReplacement::Failed;}
}
} // namespace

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
        if(!Scan(root,wanted,found,error,permit,context))return false;
        // Older generated files carry enough ordered URI evidence to seed
        // their details when no persisted Spotify snapshot is available.
        for(const auto& file:files) {
            PlaylistDetails existing;
            if(database.Read(file.uri,existing))continue;
            PlaylistSnapshot snapshot;snapshot.uri=file.uri;
            snapshot.name=file.name.empty()?file.path.stem().native():file.name;
            std::vector<fs::path> paths;
            for(const auto& line:file.paths) {
                Catalog track;track.spotify_uri=line.uri;snapshot.tracks.push_back(std::move(track));
                const auto match=found.find(line.uri);paths.push_back(match==found.end()?fs::path{}:match->second);
            }
            if(!database.Begin()||!database.Store(snapshot,paths,file.path.native(),file.saved_utc)||
               (permit&&!permit(context))||!database.Commit()) {
                error=L"The legacy playlist details could not be saved.";return false;
            }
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
