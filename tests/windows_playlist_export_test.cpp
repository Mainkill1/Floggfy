#define WIN32_LEAN_AND_MEAN
#include "../native/ui/playlist_export_protocol.h"
#include "../native/tooling/windows_path.h"
#include "../native/tooling/history_settings.h"
#include "../native/tooling/async_log.h"
#include "../native/media/metadata_update_windows.h"
#include "recording_fixture.h"
#include <windows.h>
#include <cassert>
#include <filesystem>
#include <fstream>
#include <cstdio>
#include <new>

static int allocations_before_failure=-1;
void* operator new(std::size_t size) {
    if(allocations_before_failure>=0&&allocations_before_failure--==0)throw std::bad_alloc();
    if(auto memory=HeapAlloc(GetProcessHeap(),0,size?size:1))return memory;
    throw std::bad_alloc();
}
void operator delete(void* memory) noexcept {if(memory)HeapFree(GetProcessHeap(),0,memory);}
void operator delete(void* memory,std::size_t) noexcept {::operator delete(memory);}

namespace fs=std::filesystem;
static fs::path racing_path;
static const std::string racing_text="#EXTM3U\r\n#USER-EDIT:after validation\r\n";
static bool racing_write=false;
static void Write(const fs::path& path,const std::string& text);
static BOOL WINAPI InterceptMove(LPCWSTR source,LPCWSTR target,DWORD flags) {
    if(!racing_path.empty()&&target==history::WindowsPath(racing_path.native())&&
       std::wstring_view(source).find(L".refresh-")!=std::wstring::npos) {
        Write(racing_path,racing_text);
        racing_write=true;
    }
    return MoveFileExW(source,target,flags);
}
static BOOL WINAPI InterceptFileInfo(HANDLE file,FILE_INFO_BY_HANDLE_CLASS kind,LPVOID info,DWORD bytes) {
    const auto ok=SetFileInformationByHandle(file,kind,info,bytes);
    if(ok&&kind==FileRenameInfo&&!racing_path.empty()) {
        const auto* rename=static_cast<FILE_RENAME_INFO*>(info);
        const std::wstring_view destination(rename->FileName,rename->FileNameLength/sizeof(wchar_t));
        if(destination.size()>=9&&destination.substr(destination.size()-9)==L".previous") {
            Write(racing_path,racing_text);
            racing_write=true;
        }
    }
    return ok;
}
#define MoveFileExW InterceptMove
#define SetFileInformationByHandle InterceptFileInfo
#include "../native/ui/playlist_export.cpp"
#undef MoveFileExW
#undef SetFileInformationByHandle
using namespace history;
static Settings current_settings;
static bool fail_worker=false;
static std::vector<std::pair<LPTHREAD_START_ROUTINE,void*>> pending_workers;
static std::wstring notification;
static HANDLE WINAPI DeferredWorker(LPSECURITY_ATTRIBUTES,SIZE_T,LPTHREAD_START_ROUTINE entry,void* value,DWORD,LPDWORD) {
    if(fail_worker)return nullptr;
    const auto handle=CreateEventW(nullptr,FALSE,FALSE,nullptr);
    if(handle)pending_workers.emplace_back(entry,value);
    return handle;
}
static int WINAPI CaptureNotification(HWND,LPCWSTR message,LPCWSTR,UINT) {
    notification=message;return IDOK;
}
static void RunWorker() {
    assert(!pending_workers.empty());const auto next=pending_workers.front();
    pending_workers.erase(pending_workers.begin());next.first(next.second);
}
#define CreateThread DeferredWorker
#define MessageBoxW CaptureNotification
#include "../native/ui/playlist_export_controller.cpp"
#undef CreateThread
#undef MessageBoxW
// The read-only export never uses the metadata backfill entry point linked
// alongside the real Windows recording reader.
namespace history {
Settings GetSettings(){return current_settings;}
void LogEvent(LogKind,const char*,const std::string&){}
FileMetadataUpdate UpdateRecordingMetadata(const std::wstring&,const Tags&,const Catalog&,unsigned) {
    assert(false);return FileMetadataUpdate::Failed;
}
}
static std::string Read(const fs::path& path) {
    std::ifstream file(path,std::ios::binary);return {std::istreambuf_iterator<char>(file),{}};
}
static void Flac(const fs::path& path,const std::string& uri) {
    auto audio=recording_fixture::fixture();
    std::vector<unsigned char> comments;
    auto number=[&](size_t n){for(unsigned j=0;j<4;++j)comments.push_back(static_cast<unsigned char>(n>>(j*8)));};
    number(0);number(2);
    for(const auto& field:{"SPOTIFY_URI="+uri,std::string("HISTORY_COMPLETE_STREAM=1")}) {
        number(field.size());comments.insert(comments.end(),field.begin(),field.end());
    }
    audio[4]=0;
    std::vector<unsigned char> block{132,static_cast<unsigned char>(comments.size()>>16),
        static_cast<unsigned char>(comments.size()>>8),static_cast<unsigned char>(comments.size())};
    block.insert(block.end(),comments.begin(),comments.end());audio.insert(audio.begin()+42,block.begin(),block.end());
    fs::create_directories(path.parent_path());std::ofstream file(path,std::ios::binary);
    file.write(reinterpret_cast<const char*>(audio.data()),audio.size());assert(file.good());
}
static void Ogg(const fs::path& path,const std::string& uri,bool soggfy=false) {
    std::vector<unsigned char> comment{3,'v','o','r','b','i','s'};
    const auto number=[&](size_t n){for(unsigned j=0;j<4;++j)comment.push_back(static_cast<unsigned char>(n>>(j*8)));};
    const auto tags=soggfy?
        std::vector<std::string>{"DESCRIPTION=https://open.spotify.com/track/"+uri.substr(uri.size()-22)}:
        std::vector<std::string>{"SPOTIFY_URI="+uri,"HISTORY_COMPLETE_STREAM=1"};
    number(0);number(tags.size());
    for(const auto& field:tags) {
        number(field.size());comment.insert(comment.end(),field.begin(),field.end());
    }
    comment.push_back(1);
    const auto bytes=recording_fixture::ogg_headers(recording_fixture::identification(),recording_fixture::setup(),false,comment);
    fs::create_directories(path.parent_path());std::ofstream out(path,std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()),bytes.size());assert(out.good());
}
static void Write(const fs::path& path,const std::string& text) {
    std::ofstream out(path,std::ios::binary);out.write(text.data(),text.size());assert(out.good());
}
static size_t Occurrences(const std::string& text,const std::string& needle) {
    size_t count=0,position=0;
    while((position=text.find(needle,position))!=std::string::npos){++count;position+=needle.size();}
    return count;
}
int wmain(int argc,wchar_t** argv) {
    assert(argc==2);const fs::path root=argv[1];fs::create_directories(root);
    std::wstring error;
    PlaylistExportAssembly assembly(7);
    const auto a=std::string("spotify:track:")+std::string(22,'A');
    const std::wstring prefix=L"7|begin|spotify:playlist:"+std::wstring(22,L'P')+L"|Night%20%2F%20caf%C3%A9|3";
    assert(assembly.Accept(prefix,error)==PlaylistMessage::Accepted);
    const auto row=L"7|item|0|spotify:track:"+std::wstring(22,L'A')+L"|Song%20A|Artist|Album|Album%20Artist|3|1|123";
    assert(assembly.Accept(row,error)==PlaylistMessage::Accepted);
    assert(assembly.Accept(L"7|end",error)==PlaylistMessage::Rejected);
    PlaylistExportAssembly good(8);
    assert(good.Accept(L"8"+prefix.substr(1),error)==PlaylistMessage::Accepted);
    for(unsigned i=0;i<3;++i) {
        auto next=L"8|item|"+std::to_wstring(i)+row.substr(row.find(L"|spotify:"));
        if(i==1)next.replace(next.find(std::wstring(22,L'A')),22,std::wstring(22,L'B'));
        assert(good.Accept(next,error)==PlaylistMessage::Accepted);
    }
    assert(good.Accept(L"8|end",error)==PlaylistMessage::Complete);
    assert(good.snapshot.name==L"Night / caf\u00e9");
    PlaylistExportAssembly availability(13);
    assert(availability.Accept(L"13"+prefix.substr(1),error)==PlaylistMessage::Accepted);
    for(unsigned i=0;i<3;++i) {
        const auto line=L"13|item|"+std::to_wstring(i)+row.substr(row.find(L"|spotify:"))+L"|0|"+(i==1?L"0":L"1");
        assert(availability.Accept(line,error)==PlaylistMessage::Accepted);
    }
    assert(availability.Accept(L"13|end",error)==PlaylistMessage::Complete);
    assert(availability.snapshot.unavailable.size()==1&&availability.snapshot.unavailable.count(1));
    // Identity finds recordings in a prior layout, independent of Saved indexing.
    Flac(root/L"Old layout"/L"Already saved.flac",a);
    const auto original=Read(root/L"Old layout"/L"Already saved.flac");
    PlaylistExportOptions options;options.root=root.native();options.layout=MusicLayout::Flat;
    assert(options.missing_tracks==PlaylistMissingTracks::LocalOnly);
    options.missing_tracks=PlaylistMissingTracks::FuturePaths;
    PlaylistExportResult result;
    assert(WritePlaylistExport(good.snapshot,options,result,error));
    assert(result.local==2&&result.missing==1);
    const auto content=Read(result.path);
    assert(content.rfind("#EXTM3U\r\n",0)==0);
    const auto first=content.find("..\\Old layout\\Already saved.flac");
    const auto missing=content.find("..\\Song A.flac",first+1);
    const auto again=content.find("..\\Old layout\\Already saved.flac",first+1);
    assert(first!=std::string::npos&&missing>first&&again>missing&&again!=std::string::npos);
    assert(result.path.find(L"PlayLists\\Night - caf\u00e9 [PPPPPPPPPPPPPPPPPPPPPP].m3u8")!=std::wstring::npos);
    assert(Read(root/L"Old layout"/L"Already saved.flac")==original);
    // A failed replacement preserves the previous export and removes its temporary file.
    HANDLE locked=CreateFileW(result.path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr);
    assert(locked!=INVALID_HANDLE_VALUE);
    assert(!WritePlaylistExport(good.snapshot,options,result,error));CloseHandle(locked);
    assert(Read(result.path)==content);
    const auto saved_path=result.path;
    assert(!WritePlaylistExport(good.snapshot,options,result,error,[](void*){return false;},nullptr));
    assert(Read(saved_path)==content);
    for(const auto& entry:fs::directory_iterator(root/L"PlayLists"))assert(entry.path().extension()==L".m3u8");
    // A broken file at the expected name is not an existing recording.
    Write(root/L"Song A.flac", "truncated audio");
    options.missing_tracks=PlaylistMissingTracks::LocalOnly;
    assert(WritePlaylistExport(good.snapshot,options,result,error));
    assert(result.local==2&&result.missing==1);
    fs::remove(root/L"Song A.flac");
    options.missing_tracks=PlaylistMissingTracks::FuturePaths;
    // A cancelled export must not create a folder in the old save location.
    auto cancelled_options=options;
    const auto cancelled_root=root/L"Cancelled export";
    cancelled_options.root=cancelled_root.native();
    assert(!WritePlaylistExport(good.snapshot,cancelled_options,result,error,[](void*){return false;},nullptr));
    assert(!fs::exists(cancelled_root));
    for(const auto policy:{PlaylistMissingTracks::FuturePaths,PlaylistMissingTracks::SpotifyUris}) {
        auto first_export=options;
        first_export.root=(root/L"First export"/std::to_wstring(static_cast<int>(policy))/L"Music").native();
        first_export.missing_tracks=policy;
        assert(!fs::exists(first_export.root));
        assert(WritePlaylistExport(good.snapshot,first_export,result,error));
        assert(result.local==0&&result.missing==3);
        assert(Read(result.path).find(policy==PlaylistMissingTracks::FuturePaths?"..\\Song A.flac":a+"\r\n")!=std::string::npos);
        fs::remove_all(first_export.root);
    }
    auto soggfy_options=options;
    const auto soggfy_root=root/L"Soggfy";
    soggfy_options.root=soggfy_root.native();
    soggfy_options.missing_tracks=PlaylistMissingTracks::LocalOnly;
    auto intro=good.snapshot;
    intro.tracks.resize(1);
    intro.tracks.front().title=L"Intro";
    Ogg(soggfy_root/L"Intro.ogg",good.snapshot.tracks[1].spotify_uri,true);
    assert(WritePlaylistExport(intro,soggfy_options,result,error));
    assert(result.local==0&&result.missing==1);
    Ogg(soggfy_root/L"03. Intro.ogg",intro.tracks.front().spotify_uri,true);
    assert(WritePlaylistExport(intro,soggfy_options,result,error));
    assert(result.local==1&&result.missing==0);
    assert(Read(result.path).find("..\\03. Intro.ogg\r\n")!=std::string::npos);
    fs::remove_all(soggfy_root);
    // All layout presets generate future local paths using the production builder.
    for(const auto layout:{MusicLayout::Organized,MusicLayout::ArtistAlbum,MusicLayout::FlatArtist}) {
        options.layout=layout;assert(WritePlaylistExport(good.snapshot,options,result,error));
        const auto text=Read(result.path);
        if(layout==MusicLayout::Organized)assert(text.find("..\\Music\\Artists\\Album Artist\\Album\\Song A.flac")!=std::string::npos);
        if(layout==MusicLayout::ArtistAlbum)assert(text.find("..\\Album Artist\\Album\\Song A.flac")!=std::string::npos);
        if(layout==MusicLayout::FlatArtist)assert(text.find("..\\Album Artist - Song A.flac")!=std::string::npos);
    }
    options.path_template=L"{AlbumArtist}/{Year} - {Album}/{TrackNumber} - {Title}";
    options.layout=MusicLayout::Custom;
    good.snapshot.tracks[1].year=2024;
    assert(WritePlaylistExport(good.snapshot,options,result,error));
    assert(Read(result.path).find("..\\Album Artist\\2024 - Album\\03 - Song A.flac")!=std::string::npos);
    assert(content.find("#FLOGGFY-PLAYLIST:spotify:playlist:"+std::string(22,'P'))!=std::string::npos);
    assert(Occurrences(content,"#FLOGGFY-URI:"+a)==2);
    // Real tagged Ogg and FLAC headers share the same identity resolver. URI
    // comments survive and resolve duplicate entries after an Ogg -> FLAC upgrade.
    const auto b=std::string("spotify:track:")+std::string(22,'B');
    const auto episode=std::string("spotify:episode:")+std::string(22,'E');
    Ogg(root/L"Mixed"/L"Song B.ogg",b);
    const auto ogg_original=Read(root/L"Mixed"/L"Song B.ogg");
    auto refresh_snapshot=good.snapshot;
    refresh_snapshot.tracks.push_back(refresh_snapshot.tracks[1]);
    Catalog missing_episode;missing_episode.spotify_uri=episode;missing_episode.title=L"Missing episode";
    missing_episode.artist=L"Podcast host";missing_episode.duration=42;
    refresh_snapshot.tracks.push_back(missing_episode);
    assert(WritePlaylistExport(refresh_snapshot,options,result,error));
    assert(result.local==4&&result.missing==1);
    auto before_refresh=Read(result.path)+"#UNKNOWN-TRAILER:keep exactly\n";
    before_refresh.insert(before_refresh.find("#EXTINF"),"#OPAQUE-COMMENT:keep exactly\n");
    assert(before_refresh.find("#FLOGGFY-URI:"+episode)!=std::string::npos);
    assert(Occurrences(before_refresh,"..\\Mixed\\Song B.ogg")==2);
    Write(result.path,before_refresh);
    // Unmarked hand-written playlists are never rewritten.
    Write(root/L"PlayLists"/L"external.m3u8","#EXTM3U\n#FLOGGFY-URI:"+b+"\nkeep-this.ogg\n");
    const auto external=Read(root/L"PlayLists"/L"external.m3u8");
    Flac(root/L"Upgraded"/L"Song B.flac",b);
    const auto upgraded_audio=Read(root/L"Upgraded"/L"Song B.flac");
    PlaylistRefreshResult refreshed;
    const auto replace_paths=[&](std::string text) {
        const std::string old="..\\Mixed\\Song B.ogg",next="..\\Upgraded\\Song B.flac";
        for(size_t at=0;(at=text.find(old,at))!=std::string::npos;at+=next.size())text.replace(at,old.size(),next);
        return text;
    };
    HANDLE refresh_locked=CreateFileW(result.path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr);
    assert(refresh_locked!=INVALID_HANDLE_VALUE);
    assert(!RefreshPlaylistExports(options.root,refreshed,error));
    assert(refreshed.failed==1&&refreshed.updated==0&&Read(result.path)==before_refresh);
    CloseHandle(refresh_locked);
    assert(!RefreshPlaylistExports(options.root,refreshed,error,[](void*){return false;},nullptr));
    assert(Read(result.path)==before_refresh);
    // Cancel immediately before replacement: permit observes the fully written
    // staging file, proving root changes cannot publish a prepared result.
    auto playlists=root/L"PlayLists";
    assert(!RefreshPlaylistExports(options.root,refreshed,error,[](void* value){
        for(const auto& entry:fs::directory_iterator(*static_cast<fs::path*>(value)))
            if(entry.path().extension()==L".tmp")return false;
        return true;
    },&playlists));
    assert(Read(result.path)==before_refresh);
    struct ConcurrentEdit {fs::path directory,path;std::string text;bool changed=false;};
    ConcurrentEdit edit{playlists,result.path,before_refresh+"#USER-EDIT:retain\n",false};
    assert(!RefreshPlaylistExports(options.root,refreshed,error,[](void* context){
        auto& edited=*static_cast<ConcurrentEdit*>(context);
        if(!edited.changed)for(const auto& entry:fs::directory_iterator(edited.directory))
            if(entry.path().extension()==L".tmp"){Write(edited.path,edited.text);edited.changed=true;break;}
        return true;
    },&edit));
    assert(edit.changed&&Read(result.path)==edit.text);
    Write(result.path,before_refresh);
    racing_path=result.path;
    assert(!RefreshPlaylistExports(options.root,refreshed,error));
    racing_path.clear();
    assert(racing_write&&refreshed.failed==1&&refreshed.updated==0&&Read(result.path)==racing_text);
    fs::path previous;
    for(const auto& entry:fs::directory_iterator(playlists))
        if(entry.path().extension()==L".previous")previous=entry.path();
    assert(!previous.empty()&&Read(previous)==before_refresh);
    fs::remove(previous);
    Write(result.path,before_refresh);
    assert(RefreshPlaylistExports(options.root,refreshed,error));
    assert(refreshed.updated==1&&refreshed.failed==0);
    assert(Read(result.path)==replace_paths(before_refresh));
    assert(Read(root/L"PlayLists"/L"external.m3u8")==external);
    assert(Read(root/L"Mixed"/L"Song B.ogg")==ogg_original);
    assert(Read(root/L"Upgraded"/L"Song B.flac")==upgraded_audio);
    assert(Read(root/L"Old layout"/L"Already saved.flac")==original);
    assert(RefreshPlaylistExports(options.root,refreshed,error)&&refreshed.updated==0);
    for(const auto& entry:fs::directory_iterator(playlists))assert(entry.path().extension()==L".m3u8");
    // Episodes carry the same identity comments and can acquire a local file
    // later; the common header reader retains their URI for read-only lookup.
    Ogg(root/L"Podcasts"/L"Episode.ogg",episode);
    const auto episode_audio=Read(root/L"Podcasts"/L"Episode.ogg");
    const auto before_episode=Read(result.path);
    const auto marker=before_episode.find("#FLOGGFY-URI:"+episode);
    const auto episode_path=before_episode.find('\n',before_episode.find("#EXTINF:",marker))+1;
    auto after_episode=before_episode;
    after_episode.replace(episode_path,after_episode.find('\r',episode_path)-episode_path,"..\\Podcasts\\Episode.ogg");
    assert(RefreshPlaylistExports(options.root,refreshed,error)&&refreshed.updated==1);
    assert(Read(result.path)==after_episode);
    assert(Read(root/L"Podcasts"/L"Episode.ogg")==episode_audio);
    // Rebuilding works without playback or the Saved feature, stays off the
    // menu thread and excludes simultaneous exports/rebuilds.
    current_settings.root=options.root;
    current_settings.marked_when_downloaded=false;
    assert(!current_settings.marked_when_downloaded);
    Write(result.path,before_refresh);
    assert(BeginPlaylistRebuild(current_settings));
    assert(Read(result.path)==before_refresh&&pending_workers.size()==1);
    assert(!BeginPlaylistRebuild(current_settings)&&!BeginPlaylistExport(current_settings));
    assert(PlaylistExportPollScript().empty());
    RunWorker();assert(Read(result.path)==after_episode);
    RunWorker();assert(!notification.empty()&&pending_workers.empty());
    // A changed save location cancels publication; failure to start a worker
    // must release the job so the action can be retried.
    Write(result.path,before_refresh);
    assert(BeginPlaylistRebuild(current_settings));current_settings.root+=L"-changed";
    RunWorker();RunWorker();assert(Read(result.path)==before_refresh);
    current_settings.root=options.root;fail_worker=true;
    assert(!BeginPlaylistRebuild(current_settings));fail_worker=false;
    assert(BeginPlaylistRebuild(current_settings));RunWorker();RunWorker();
    assert(Read(result.path)==after_episode&&pending_workers.empty());
    // Missing-entry policy changes the saved playlist, not the source order
    // or the identity comments on retained tracks.
    const auto absent=std::string("spotify:track:")+std::string(22,'Z');
    auto policy_snapshot=good.snapshot;policy_snapshot.tracks[1].spotify_uri=absent;
    options.missing_tracks=PlaylistMissingTracks::LocalOnly;
    assert(WritePlaylistExport(policy_snapshot,options,result,error));
    const auto local_only=Read(result.path);
    assert(result.local==2&&result.missing==1);
    assert(Occurrences(local_only,"#FLOGGFY-URI:")==2);
    assert(local_only.find("#FLOGGFY-URI:"+absent)==std::string::npos);
    options.missing_tracks=PlaylistMissingTracks::SpotifyUris;
    assert(WritePlaylistExport(policy_snapshot,options,result,error));
    const auto uri_missing=Read(result.path);
    assert(Occurrences(uri_missing,"#FLOGGFY-URI:")==3);
    assert(uri_missing.find("\r\n"+absent+"\r\n")!=std::string::npos);
    Ogg(root/L"Different structure"/L"Later arrival.ogg",absent);
    assert(RefreshPlaylistExports(options.root,refreshed,error));
    assert(Read(result.path).find("..\\Different structure\\Later arrival.ogg")!=std::string::npos);
    assert(Read(result.path).find("\r\n"+absent+"\r\n")==std::string::npos);
    fs::remove(root/L"Different structure"/L"Later arrival.ogg");
    options.missing_tracks=PlaylistMissingTracks::FuturePaths;
    assert(WritePlaylistExport(policy_snapshot,options,result,error));
    assert(Occurrences(Read(result.path),"#FLOGGFY-URI:")==3);
    policy_snapshot.unavailable.insert(0);
    assert(WritePlaylistExport(policy_snapshot,options,result,error));
    assert(Occurrences(Read(result.path),"#FLOGGFY-URI:")==2);
    options.include_unavailable=true;
    assert(WritePlaylistExport(policy_snapshot,options,result,error));
    assert(Occurrences(Read(result.path),"#FLOGGFY-URI:")==3);
    PlaylistExportAssembly invalid(9);
    assert(invalid.Accept(L"9|begin|spotify:playlist:"+std::wstring(22,L'P')+L"|Bad%00name|1",error)==PlaylistMessage::Rejected);
    assert(invalid.Accept(L"999|end",error)==PlaylistMessage::Unrelated);
    PlaylistExportAssembly duplicate(10);
    assert(duplicate.Accept(L"10"+prefix.substr(1),error)==PlaylistMessage::Accepted);
    assert(duplicate.Accept(L"10"+prefix.substr(1),error)==PlaylistMessage::Rejected);
    PlaylistExportAssembly out_of_order(11);
    assert(out_of_order.Accept(L"11"+prefix.substr(1),error)==PlaylistMessage::Accepted);
    assert(out_of_order.Accept(L"11|item|1"+row.substr(row.find(L"|spotify:")),error)==PlaylistMessage::Rejected);
    current_settings.root=(root/L"Dispatch retry").native();
    const auto begin_empty_export=[&] {
        assert(BeginPlaylistExport(current_settings));
        const auto script=PlaylistExportPollScript();
        const auto start=script.rfind(L'(')+1;
        assert(start&&script.size()>start+2);
        const auto id=script.substr(start,script.size()-start-2);
        ConsumePlaylistExportMessage(id+L"|begin|spotify:playlist:"+std::wstring(22,L'P')+L"|Retry|0");
        return id+L"|end";
    };
    const auto failed_export=begin_empty_export();
    // The two parser allocations collect the request ID and "end". Fail the
    // following allocation of the worker argument.
    allocations_before_failure=2;
    ConsumePlaylistExportMessage(failed_export);
    assert(allocations_before_failure==-1&&pending_workers.empty());
    const auto retry_export=begin_empty_export();
    ConsumePlaylistExportMessage(retry_export);
    assert(pending_workers.size()==1);
    RunWorker();RunWorker();
    assert(pending_workers.empty()&&notification.find(L"Playlist saved")!=std::wstring::npos);
    assert(fs::exists(fs::path(current_settings.root)/L"PlayLists"));
    std::puts("PASS: complete playlist assembly, first-run export, Soggfy lookup, and concurrent rebuild protection");
    return 0;
}
