#define WIN32_LEAN_AND_MEAN
#include "../native/ui/playlist_export_protocol.h"
#include "../native/tooling/async_log.h"
#include "../native/vendor/sqlite/sqlite3.h"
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
static std::wstring root_without_attributes;
static bool fail_details_read=false;
static bool fail_count_read=false;
static bool observed_playlist_index_row=false;
extern "C" int __real_sqlite3_step(sqlite3_stmt*);
extern "C" int __wrap_sqlite3_step(sqlite3_stmt* statement) {
    const std::string_view sql=sqlite3_sql(statement);
    if(fail_details_read&&sql.rfind("SELECT name,path,saved_utc,total,local,",0)==0) {
        fail_details_read=false;
        return SQLITE_IOERR;
    }
    if(fail_count_read&&sql.rfind("SELECT position,media_uri,local_path FROM playlist_entries",0)==0) {
        fail_count_read=false;
        return SQLITE_IOERR;
    }
    const auto result=__real_sqlite3_step(statement);
    if(result==SQLITE_ROW&&sql.rfind("SELECT path FROM marked_files WHERE uri=?",0)==0)
        observed_playlist_index_row=true;
    return result;
}
static DWORD WINAPI InterceptAttributes(LPCWSTR path) {
    if(!root_without_attributes.empty()&&path==root_without_attributes) {
        SetLastError(ERROR_BAD_NETPATH);
        return INVALID_FILE_ATTRIBUTES;
    }
    return GetFileAttributesW(path);
}
static const std::string racing_text="#EXTM3U\r\n#USER-EDIT:after validation\r\n";
static bool racing_write=false;
static unsigned playlist_publications=0;
static void (*playlist_stage_hook)(void*)=nullptr;
static void* playlist_stage_context=nullptr;
static void Write(const fs::path& path,const std::string& text);
static HANDLE WINAPI InterceptCreate(LPCWSTR path,DWORD access,DWORD sharing,LPSECURITY_ATTRIBUTES security,
                                     DWORD creation,DWORD attributes,HANDLE template_file) {
    const auto file=CreateFileW(path,access,sharing,security,creation,attributes,template_file);
    if(file!=INVALID_HANDLE_VALUE&&creation==CREATE_NEW&&playlist_stage_hook&&
       std::wstring_view(path).find(L".floggfy-playlist")!=std::wstring_view::npos) {
        const auto hook=playlist_stage_hook;playlist_stage_hook=nullptr;hook(playlist_stage_context);
    }
    return file;
}
static BOOL WINAPI InterceptFileInfo(HANDLE file,FILE_INFO_BY_HANDLE_CLASS kind,LPVOID info,DWORD bytes) {
    const auto ok=SetFileInformationByHandle(file,kind,info,bytes);
    if(ok&&kind==FileRenameInfo) {
        const auto* rename=static_cast<FILE_RENAME_INFO*>(info);
        const std::wstring_view destination(rename->FileName,rename->FileNameLength/sizeof(wchar_t));
        if(destination.size()>=5&&destination.substr(destination.size()-5)==L".m3u8")++playlist_publications;
        if(!racing_path.empty()&&destination.size()>=9&&destination.substr(destination.size()-9)==L".previous") {
            Write(racing_path,racing_text);
            racing_write=true;
        }
    }
    return ok;
}
static void WINAPI FixedPlaylistTime(LPSYSTEMTIME now) {
    *now=SYSTEMTIME{2026,12,0,6,12,34,56,0};
}
#define GetSystemTime FixedPlaylistTime
#define SetFileInformationByHandle InterceptFileInfo
#define CreateFileW InterceptCreate
#define GetFileAttributesW InterceptAttributes
#include "../native/ui/playlist_export.cpp"
#undef GetFileAttributesW
#include "../native/tooling/runtime_paths.h"
#undef GetSystemTime
#undef SetFileInformationByHandle
#undef CreateFileW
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
// Fixtures enter the same relative-path index used by the Saved worker.
static fs::path indexed_root;
static void IndexRecording(const fs::path& path,const std::string& uri) {
    const auto db_path=CatalogDatabasePath(current_settings,indexed_root.native());
    fs::create_directories(db_path.parent_path());
    auto db=sqlite::Open(db_path.u8string(),SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE,"win32-longpath");assert(db);
    assert(sqlite3_exec(db.get(),"CREATE TABLE IF NOT EXISTS marked_files(path TEXT PRIMARY KEY COLLATE NOCASE,uri TEXT NOT NULL,saved_utc TEXT NOT NULL,bytes INTEGER NOT NULL,write_time INTEGER NOT NULL)",nullptr,nullptr,nullptr)==SQLITE_OK);
    auto statement=sqlite::Prepare(db,"INSERT OR REPLACE INTO marked_files VALUES(?,?,'2026-01-02T03:04:05Z',0,0)");assert(statement);
    sqlite::Execution row(statement);assert(row.BindText(1,path.lexically_relative(indexed_root).u8string())&&row.BindText(2,uri)&&row.Step()==SQLITE_DONE);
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
    file.write(reinterpret_cast<const char*>(audio.data()),audio.size());assert(file.good());file.close();IndexRecording(path,uri);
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
    out.write(reinterpret_cast<const char*>(bytes.data()),bytes.size());assert(out.good());out.close();IndexRecording(path,uri);
}
static void Write(const fs::path& path,const std::string& text) {
    std::ofstream out(path,std::ios::binary);out.write(text.data(),text.size());assert(out.good());
}
static size_t Occurrences(const std::string& text,const std::string& needle) {
    size_t count=0,position=0;
    while((position=text.find(needle,position))!=std::string::npos){++count;position+=needle.size();}
    return count;
}
#include "playlist_export_review_fixture.h"
#include "playlist_store_review_fixture.h"
static void RunTargetedPlaylistTrackTests(const fs::path& parent) {
    const auto previous_root=indexed_root;
    const auto root=parent/L"Targeted playlist";fs::create_directories(root);indexed_root=root;
    PlaylistExportOptions options;options.root=root.native();options.missing_tracks=PlaylistMissingTracks::LocalOnly;
    const auto a="spotify:track:"+std::string(22,'A'),b="spotify:track:"+std::string(22,'B'),c="spotify:track:"+std::string(22,'C');
    Catalog first;first.spotify_uri=a;first.title=L"First";
    Catalog arriving;arriving.spotify_uri=b;arriving.title=L"Arriving";arriving.artist=L"Artist";arriving.duration=123;
    Catalog last;last.spotify_uri=c;last.title=L"Last";
    Flac(root/L"First.flac",a);Flac(root/L"Last.flac",c);
    PlaylistSnapshot snapshot;snapshot.uri="spotify:playlist:"+std::string(22,'T');snapshot.name=L"Target";
    snapshot.tracks={first,arriving,last,arriving};
    PlaylistExportResult result;PlaylistDetails details;std::wstring error;
    assert(WritePlaylistExport(snapshot,options,result,error));const auto path=fs::path(result.path);
    auto original=Read(path);assert(Occurrences(original,"#FLOGGFY-URI:")==2);
    // Leave an LF file and custom comments/labels around both retained blocks.
    for(size_t at=0;(at=original.find("\r\n",at))!=std::string::npos;)original.erase(at,1);
    original.insert(original.find("#FLOGGFY-URI:"+c),"#USER:keep this comment\n");Write(path,original);
    auto unrelated=snapshot;unrelated.uri="spotify:playlist:"+std::string(22,'U');unrelated.name=L"Unrelated";
    PlaylistExportResult other;assert(WritePlaylistExport(unrelated,options,other,error));const auto other_bytes=Read(other.path);
    const auto arriving_path=root/L"Fresh"/L"Arriving.ogg";Ogg(arriving_path,b);
    const auto database_path=MarkedCatalogPath(current_settings.data_root,root.native());
    {
        auto database=sqlite::Open(database_path.u8string(),SQLITE_OPEN_READWRITE,"win32-longpath");assert(database);
        auto remove=sqlite::Prepare(database,"DELETE FROM marked_files WHERE uri=?");assert(remove);
        sqlite::Execution row(remove);assert(row.BindText(1,b)&&row.Step()==SQLITE_DONE);
    }
    auto scan_index=[&] {
        auto database=sqlite::Open(database_path.u8string(),SQLITE_OPEN_READONLY,"win32-longpath");assert(database);
        auto select=sqlite::Prepare(database,"SELECT path,uri,saved_utc,bytes,write_time FROM marked_files ORDER BY path");assert(select);
        sqlite::Execution rows(select);std::string values;int status;
        while((status=rows.Step())==SQLITE_ROW)for(int column=0;column<5;++column)values+=rows.Text(column)+"\n";
        assert(status==SQLITE_DONE);return values;
    };
    const auto index_before=scan_index();
    fail_details_read=true;
    assert(!UpdateSavedPlaylistTrack(options.root,snapshot.uri,arriving_path.native(),arriving,details,error));
    assert(!fail_details_read&&Read(path)==original&&scan_index()==index_before);
    assert(UpdateSavedPlaylistTrack(options.root,snapshot.uri,arriving_path.native(),arriving,details,error));
    auto updated=Read(path);assert(Occurrences(updated,"#FLOGGFY-URI:"+b)==2&&scan_index()==index_before);
    assert(updated.find("\r")==std::string::npos&&updated.find("#USER:keep this comment\n")!=std::string::npos);
    assert(updated.find("#FLOGGFY-URI:"+a)<updated.find("#FLOGGFY-URI:"+b)&&
           updated.find("#FLOGGFY-URI:"+b)<updated.find("#FLOGGFY-URI:"+c)&&
           updated.find("#FLOGGFY-URI:"+c)<updated.rfind("#FLOGGFY-URI:"+b));
    assert(Occurrences(updated,"..\\Fresh\\Arriving.ogg")==2&&details.local==4&&Read(other.path)==other_bytes);
    const auto upgraded=root/L"Fresh"/L"Arriving.flac";Flac(upgraded,b);
    assert(UpdateSavedPlaylistTrack(options.root,snapshot.uri,upgraded.native(),arriving,details,error));
    updated=Read(path);assert(Occurrences(updated,"..\\Fresh\\Arriving.flac")==2&&updated.find("Arriving.ogg")==std::string::npos);
    // A member update cannot rewrite a file held open by an editor.
    const auto lock=CreateFileW(WindowsPath(path.native()).c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    assert(lock!=INVALID_HANDLE_VALUE);
    assert(!UpdateSavedPlaylistTrack(options.root,snapshot.uri,arriving_path.native(),arriving,details,error));
    CloseHandle(lock);assert(Read(path)==updated);
    unsigned permits=0;std::pair<fs::path,unsigned*> race{path,&permits};
    assert(!UpdateSavedPlaylistTrack(options.root,snapshot.uri,arriving_path.native(),arriving,details,error,[](void* value){
        auto& state=*static_cast<std::pair<fs::path,unsigned*>*>(value);
        if(++*state.second==3)Write(state.first,"#EXTM3U\n#USER:concurrent edit\n");return true;
    },&race));
    assert(permits==3&&Read(path)=="#EXTM3U\n#USER:concurrent edit\n");
    {
        auto database=sqlite::Open(database_path.u8string(),SQLITE_OPEN_READONLY,"win32-longpath");assert(database);
        auto select=sqlite::Prepare(database,"SELECT count(*) FROM playlist_entries WHERE playlist_uri=? AND media_uri=? AND local_path=?");assert(select);
        sqlite::Execution row(select);
        assert(row.BindText(1,snapshot.uri)&&row.BindText(2,b)&&row.BindText(3,Utf8Text(upgraded.native()))&&row.Step()==SQLITE_ROW&&row.Integer(0)==2);
    }
    Write(path,updated);
    Catalog nonmember=arriving;nonmember.spotify_uri="spotify:track:"+std::string(22,'X');
    const auto outside=root/L"Outside.flac";Flac(outside,nonmember.spotify_uri);
    assert(UpdateSavedPlaylistTrack(options.root,snapshot.uri,outside.native(),nonmember,details,error)&&Read(path)==updated);
    auto unexported=snapshot;unexported.uri="spotify:playlist:"+std::string(22,'V');
    assert(UpdatePlaylistDetails(unexported,options,details,error));
    assert(UpdateSavedPlaylistTrack(options.root,unexported.uri,upgraded.native(),arriving,details,error)&&!details.saved);
    PlaylistDetails other_details;
    assert(ReadPlaylistDetails(options.root,unrelated.uri,other_details,error)&&other_details.local==2);
    assert(!fs::exists(root/L"PlayLists"/L"New export.m3u8"));
    // Future paths and Spotify URI placeholders are replaced in place without
    // rewriting existing labels, unknown comments, save dates, or neighbors.
    for(const auto policy:{PlaylistMissingTracks::SpotifyUris,PlaylistMissingTracks::FuturePaths}) {
        auto placeholders=snapshot;placeholders.name=L"Placeholders";
        placeholders.uri="spotify:playlist:"+std::string(22,policy==PlaylistMissingTracks::SpotifyUris?'S':'F');
        const auto missing="spotify:track:"+std::string(22,policy==PlaylistMissingTracks::SpotifyUris?'D':'E');
        auto track=arriving;track.spotify_uri=missing;placeholders.tracks={first,track,last,track};
        options.missing_tracks=policy;
        assert(WritePlaylistExport(placeholders,options,result,error));
        const auto before=Read(result.path);assert(Occurrences(before,"#FLOGGFY-URI:"+missing)==2);
        const auto saved=root/(policy==PlaylistMissingTracks::SpotifyUris?L"URI arrival.flac":L"Future arrival.flac");
        Flac(saved,missing);
        assert(UpdateSavedPlaylistTrack(options.root,placeholders.uri,saved.native(),track,details,error));
        const auto after=Read(result.path);assert(Occurrences(after,Utf8Text(saved.lexically_relative(root/L"PlayLists").native()))==2);
        // Removing only path line bytes from both texts yields exact original metadata.
        RefreshFile old_file,new_file;assert(ReadRefreshFile(result.path,new_file));
        Write(result.path,before);assert(ReadRefreshFile(result.path,old_file));Write(result.path,after);
        auto without_paths=[](const RefreshFile& file) {
            auto text=file.text;for(auto line=file.paths.rbegin();line!=file.paths.rend();++line)text.erase(line->begin,line->end-line->begin);
            return text;
        };
        assert(without_paths(old_file)==without_paths(new_file));
    }
    // The saved export policy wins over later setting changes, including
    // duplicated unavailable rows. Legacy exports use the current setting.
    options.missing_tracks=PlaylistMissingTracks::LocalOnly;
    auto availability=snapshot;availability.name=L"Unavailable";
    availability.uri="spotify:playlist:"+std::string(22,'W');
    availability.tracks={first,arriving,arriving,last};availability.unavailable={1};
    options.include_unavailable=false;current_settings.playlist_include_unavailable=true;
    assert(WritePlaylistExport(availability,options,result,error));
    assert(UpdateSavedPlaylistTrack(options.root,availability.uri,upgraded.native(),arriving,details,error));
    assert(Occurrences(Read(result.path),"#FLOGGFY-URI:"+b)==1);
    options.include_unavailable=true;current_settings.playlist_include_unavailable=false;
    assert(WritePlaylistExport(availability,options,result,error));
    assert(UpdateSavedPlaylistTrack(options.root,availability.uri,upgraded.native(),arriving,details,error));
    assert(Occurrences(Read(result.path),"#FLOGGFY-URI:"+b)==2);
    auto legacy=Read(result.path);const auto policy_at=legacy.find("#FLOGGFY-INCLUDE-UNAVAILABLE:");
    legacy.erase(policy_at,legacy.find('\n',policy_at)-policy_at+1);Write(result.path,legacy);
    current_settings.playlist_include_unavailable=true;
    assert(UpdateSavedPlaylistTrack(options.root,availability.uri,arriving_path.native(),arriving,details,error));
    assert(Occurrences(Read(result.path),"Arriving.ogg")==2);
    current_settings.playlist_include_unavailable=false;
    // An incomplete or unrelated recording cannot become a playlist entry.
    const auto before_invalid=Read(path);const auto invalid=root/L"Invalid.flac";Write(invalid,"not audio");
    assert(!UpdateSavedPlaylistTrack(options.root,snapshot.uri,invalid.native(),arriving,details,error)&&Read(path)==before_invalid);
    assert(!UpdateSavedPlaylistTrack(options.root,snapshot.uri,outside.native(),arriving,details,error)&&Read(path)==before_invalid);
    // Deleting an export means this notification has nothing left to update.
    // Return a no-op so the worker can continue with later song notifications.
    fs::remove(path);
    assert(UpdateSavedPlaylistTrack(options.root,snapshot.uri,upgraded.native(),arriving,details,error));
    assert(details.uri.empty()&&!details.saved&&details.path.empty()&&!fs::exists(path));
    Write(path,updated);
    const auto hidden_playlists=root/L"Temporarily moved playlists";
    fs::rename(root/L"PlayLists",hidden_playlists);
    assert(UpdateSavedPlaylistTrack(options.root,snapshot.uri,upgraded.native(),arriving,details,error));
    assert(details.uri.empty()&&!details.saved&&details.path.empty()&&!fs::exists(root/L"PlayLists"));
    fs::rename(hidden_playlists,root/L"PlayLists");
    assert(Read(path)==updated);
    assert(Read(other.path)==other_bytes);
    auto no_membership=snapshot;no_membership.uri="spotify:playlist:"+std::string(22,'N');
    no_membership.name=L"No matching member";no_membership.tracks={first,last};
    PlaylistExportResult untouched;assert(WritePlaylistExport(no_membership,options,untouched,error));
    const auto untouched_bytes=Read(untouched.path);
    // A save checks persisted membership and updates every exported playlist
    // containing the song, while preserving playlists that do not contain it.
    // The legacy fixture above was saved with unavailable rows included.
    current_settings.playlist_include_unavailable=true;
    assert(RefreshSavedPlaylistsForTrack(options.root,arriving_path.native(),arriving,error));
    current_settings.playlist_include_unavailable=false;
    assert(Occurrences(Read(path),"..\\Fresh\\Arriving.ogg")==2);
    assert(Occurrences(Read(other.path),"..\\Fresh\\Arriving.ogg")==2);
    assert(Read(untouched.path)==untouched_bytes);
    assert(!ReadPlaylistDetails(options.root,unexported.uri,details,error)||!details.saved);
    indexed_root=previous_root;
}
static void RunBareSharePlaylistTests(const fs::path& parent) {
    const auto root=parent/L"Bare share root";
    fs::create_directories(root);
    const auto previous_settings=current_settings;
    const auto previous_root=indexed_root;
    indexed_root=root;
    current_settings.root=root.native();
    current_settings.floggfy_data_location=1;
    root_without_attributes=WindowsPath(root.native());
    PlaylistExportOptions options;options.root=root.native();options.missing_tracks=PlaylistMissingTracks::SpotifyUris;
    PlaylistSnapshot playlist;playlist.uri="spotify:playlist:"+std::string(22,'B');playlist.name=L"Bare share playlist";
    Catalog track;track.spotify_uri="spotify:track:"+std::string(22,'B');track.title=L"Arriving";
    playlist.tracks={track};
    PlaylistExportResult result;std::wstring error;
    assert(WritePlaylistExport(playlist,options,result,error));
    const auto audio=root/L"Arriving.flac";
    Flac(audio,track.spotify_uri);
    const auto original=Read(result.path);
    fail_details_read=true;
    assert(!RefreshSavedPlaylistsForTrack(root.native(),audio.native(),track,error));
    assert(!fail_details_read&&Read(result.path)==original);
    assert(RefreshSavedPlaylistsForTrack(root.native(),audio.native(),track,error));
    assert(Read(result.path).find("..\\Arriving.flac")!=std::string::npos);
    PlaylistRefreshResult refreshed;
    assert(RefreshPlaylistExports(root.native(),refreshed,error)&&refreshed.inspected==1);
    root_without_attributes.clear();
    current_settings=previous_settings;
    indexed_root=previous_root;
}
#include "playlist_details_controller_fixture.h"
int wmain(int argc,wchar_t** argv) {
    _set_error_mode(_OUT_TO_STDERR);
    if(argc==4&&std::wstring_view(argv[1])==L"--observe-client")return RunOtherPlaylistObserver(argv[2],std::stoi(argv[3]));
    assert(argc==2);const fs::path root=argv[1];fs::create_directories(root);
    indexed_root=root;current_settings.data_root=(root.parent_path()/L"Floggfy").native();
    std::wstring error;
    const auto legacy_root=root/L"Legacy library";fs::create_directories(legacy_root);
    const auto legacy_path=legacy_root/L"Floggfy-marked.db";Write(legacy_path,"legacy evidence");
    PlaylistDetails legacy_detail;
    assert(!ReadPlaylistDetails(legacy_root.native(),"spotify:playlist:"+std::string(22,'P'),legacy_detail,error));
    assert(!fs::exists(MarkedCatalogPath(current_settings.data_root,legacy_root.native()))&&Read(legacy_path)=="legacy evidence");
    // Only the Saved worker may publish a destination if a current hashed or
    // a legacy database is available to migrate.
    const auto current_path=MarkedCatalogPath(current_settings.data_root,legacy_root.native());
    fs::create_directories(current_path.parent_path());
    Write(current_path,"current evidence");
    const auto storage=root.parent_path()/L"Shared storage";
    const auto custom_path=MarkedCatalogPath(storage.native(),legacy_root.native());
    current_settings.floggfy_data_location=2;current_settings.floggfy_log_dir=storage.native();
    assert(!ReadPlaylistDetails(legacy_root.native(),"spotify:playlist:"+std::string(22,'P'),legacy_detail,error));
    assert(!fs::exists(custom_path)&&Read(current_path)=="current evidence"&&Read(legacy_path)=="legacy evidence");
    fs::remove(legacy_path);
    assert(!ReadPlaylistDetails(legacy_root.native(),"spotify:playlist:"+std::string(22,'P'),legacy_detail,error));
    assert(!fs::exists(custom_path)&&Read(current_path)=="current evidence");
    fs::remove(current_path);
    PlaylistSnapshot stored;stored.uri="spotify:playlist:"+std::string(22,'P');stored.name=L"Shared playlist";
    PlaylistExportOptions shared_options;shared_options.root=legacy_root.native();
    assert(UpdatePlaylistDetails(stored,shared_options,legacy_detail,error));
    assert(fs::is_regular_file(custom_path)&&!fs::exists(current_path));
    {
        auto db=sqlite::Open(custom_path.u8string(),SQLITE_OPEN_READWRITE,"win32-longpath");assert(db);
        auto version=sqlite::Prepare(db,"PRAGMA data_version");assert(version);
        const auto read_version=[&] {
            sqlite::Execution row(version);assert(row.Step()==SQLITE_ROW);return row.Integer(0);
        };
        const auto before=read_version();
        for(int i=0;i<3;++i)
            assert(ReadPlaylistDetails(legacy_root.native(),stored.uri,legacy_detail,error)&&legacy_detail.name==stored.name);
        assert(read_version()==before);
        assert(sqlite3_exec(db.get(),"PRAGMA journal_mode=WAL",nullptr,nullptr,nullptr)==SQLITE_OK);
        assert(!ReadPlaylistDetails(legacy_root.native(),"spotify:playlist:"+std::string(22,'P'),legacy_detail,error));
        auto statement=sqlite::Prepare(db,"PRAGMA journal_mode");assert(statement);
        sqlite::Execution mode(statement);assert(mode.Step()==SQLITE_ROW&&mode.Text(0)=="wal");
    }
    current_settings.floggfy_data_location=0;current_settings.floggfy_log_dir.clear();
    fs::remove_all(legacy_root);
    PlaylistExportAssembly assembly(7);
    const auto a=std::string("spotify:track:")+std::string(22,'A');
    const std::wstring prefix=L"7|begin|spotify:playlist:"+std::wstring(22,L'P')+L"|Night%20%2F%20caf%C3%A9|3";
    assert(assembly.Accept(prefix,error)==PlaylistMessage::Accepted);
    const auto row=L"7|item|0|spotify:track:"+std::wstring(22,L'A')+L"|Song%20A|Artist|Album|Album%20Artist|3|1|123";
    assert(assembly.Accept(row,error)==PlaylistMessage::Accepted);
    assert(assembly.Accept(L"7|end",error)==PlaylistMessage::Rejected);
    PlaylistExportAssembly good(8);
    assert(good.Accept(L"8"+prefix.substr(1)+L"|opaque%7C1",error)==PlaylistMessage::Accepted);
    for(unsigned i=0;i<3;++i) {
        auto next=L"8|item|"+std::to_wstring(i)+row.substr(row.find(L"|spotify:"));
        if(i==1)next.replace(next.find(std::wstring(22,L'A')),22,std::wstring(22,L'B'));
        assert(good.Accept(next,error)==PlaylistMessage::Accepted);
    }
    assert(good.Accept(L"8|end",error)==PlaylistMessage::Complete);
    assert(good.snapshot.name==L"Night / caf\u00e9"&&good.snapshot.revision==L"opaque|1");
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
    {
        const auto path=MarkedCatalogPath(current_settings.data_root,options.root);
        auto db=sqlite::Open(path.u8string(),SQLITE_OPEN_READWRITE,"win32-longpath");assert(db);
        assert(sqlite3_exec(db.get(),"CREATE TABLE playlist_entries(playlist_uri TEXT NOT NULL,position INTEGER NOT NULL,media_uri TEXT NOT NULL,local_path TEXT NOT NULL,PRIMARY KEY(playlist_uri,position))",nullptr,nullptr,nullptr)==SQLITE_OK);
        auto insert=sqlite::Prepare(db,"INSERT INTO playlist_entries VALUES(?,0,?,'')");assert(insert);
        sqlite::Execution row(insert);assert(row.BindText(1,"spotify:playlist:"+std::string(22,'R'))&&row.BindText(2,a)&&row.Step()==SQLITE_DONE);
    }
    assert(WritePlaylistExport(good.snapshot,options,result,error));
    assert(result.local==2&&result.missing==1);
    auto content=Read(result.path);
    assert(content.find("#FLOGGFY-PLAYLIST:"+good.snapshot.uri+"\r\n")!=std::string::npos);
    assert(content.find("#FLOGGFY-SAVED:2026-12-06T12:34:56Z\r\n")!=std::string::npos);
    PlaylistDetails persisted;
    assert(ReadPlaylistDetails(options.root,good.snapshot.uri,persisted,error));
    assert(persisted.saved&&persisted.total==3&&persisted.local==2&&persisted.path==result.path);
    assert(persisted.name==good.snapshot.name&&ValidMarkedDate(Utf8Text(persisted.saved_utc)));
    const auto initial_date=persisted.saved_utc;
    const auto db_path=MarkedCatalogPath(current_settings.data_root,options.root);
    assert(fs::exists(db_path)&&!fs::exists(root/L"Floggfy-marked.db"));
    {
        auto db=sqlite::Open(db_path.u8string(),SQLITE_OPEN_READONLY,"win32-longpath");assert(db);
        auto old=sqlite::Prepare(db,"SELECT unavailable FROM playlist_entries WHERE playlist_uri=?");assert(old);
        sqlite::Execution row(old);assert(row.BindText(1,"spotify:playlist:"+std::string(22,'R'))&&row.Step()==SQLITE_ROW&&row.Integer(0)==0);
    }
    // Snapshot updates reopen SQLite and never create a playlist for an unsaved URI.
    auto playing=good.snapshot;playing.uri="spotify:playlist:"+std::string(22,'U');playing.name=L"Playing only";playing.unavailable.insert(1);
    assert(UpdatePlaylistDetails(playing,options,persisted,error));
    assert(!persisted.saved&&persisted.total==3&&persisted.local==2&&persisted.path.empty()&&persisted.unavailable==1);
    {
        auto db=sqlite::Open(db_path.u8string(),SQLITE_OPEN_READONLY,"win32-longpath");assert(db);
        auto count=sqlite::Prepare(db,"SELECT count(*) FROM playlist_entries WHERE playlist_uri=? AND unavailable=1");assert(count);
        sqlite::Execution rows(count);assert(rows.BindText(1,playing.uri)&&rows.Step()==SQLITE_ROW&&rows.Integer(0)==1);
    }
    assert(!fs::exists(root/L"PlayLists"/L"Playing only.m3u8"));
    assert(ReadPlaylistDetails(options.root,playing.uri,persisted,error)&&persisted.name==L"Playing only"&&persisted.unavailable==1);
    // Cancel a matching snapshot's path refresh after its SQLite journal is written.
    const auto cancellation_audio=root/L"Cancellation only.flac";
    Flac(cancellation_audio,playing.tracks[1].spotify_uri);
    auto journal=fs::path(db_path.native()+L"-journal");
    assert(!UpdatePlaylistDetails(playing,options,persisted,error,[](void* value){
        return !fs::exists(*static_cast<fs::path*>(value));
    },&journal));
    fs::remove(cancellation_audio);
    assert(ReadPlaylistDetails(options.root,playing.uri,persisted,error));
    assert(persisted.name==L"Playing only"&&persisted.total==3&&persisted.local==2);
    assert(ReadPlaylistDetails(options.root,good.snapshot.uri,persisted,error)&&persisted.saved_utc==initial_date);

    auto same_name=good.snapshot;
    same_name.uri="spotify:playlist:"+std::string(22,'Q');
    const auto named_path=result.path;
    assert(WritePlaylistExport(same_name,options,result,error)&&result.path==named_path);
    assert(Read(result.path).find(same_name.uri)!=std::string::npos);
    assert(ReadPlaylistDetails(options.root,good.snapshot.uri,persisted,error)&&!persisted.saved&&persisted.path.empty());
    assert(ReadPlaylistDetails(options.root,same_name.uri,persisted,error)&&persisted.saved&&persisted.path==named_path);
    assert(WritePlaylistExport(good.snapshot,options,result,error));

    assert(content.rfind("#EXTM3U\r\n",0)==0);
    const auto first=content.find("..\\Old layout\\Already saved.flac");
    const auto missing=content.find("..\\Song A.flac",first+1);
    const auto again=content.find("..\\Old layout\\Already saved.flac",first+1);
    assert(first!=std::string::npos&&missing>first&&again>missing&&again!=std::string::npos);
    assert(result.path.find(L"PlayLists\\Night - caf\u00e9.m3u8")!=std::wstring::npos);
    assert(Read(root/L"Old layout"/L"Already saved.flac")==original);
    // Windows component limits retain the full name up to the safe bound and
    // never split a UTF-16 surrogate pair or append the playlist URI.
    auto long_name=good.snapshot;long_name.uri="spotify:playlist:"+std::string(22,'L');
    long_name.name=std::wstring(239,L'x')+std::wstring{wchar_t(0xd83c),wchar_t(0xdfb5)}+L"tail";
    assert(WritePlaylistExport(long_name,options,result,error));
    assert(fs::path(result.path).stem().native()==std::wstring(239,L'x'));
    assert(DeleteFileW(WindowsPath(result.path).c_str()));
    assert(WritePlaylistExport(good.snapshot,options,result,error));

    // Indexed paths cannot escape the library, and incomplete recordings are
    // not accepted merely because a row claims their URI.
    const auto escaped_uri="spotify:track:"+std::string(22,'X');
    const auto escaped_audio=root.parent_path()/L"Outside"/L"Escape.flac";
    Flac(escaped_audio,escaped_uri);
    auto unsafe=good.snapshot;unsafe.uri="spotify:playlist:"+std::string(22,'V');unsafe.name=L"Unsafe index";
    unsafe.tracks.resize(1);unsafe.tracks[0].spotify_uri=escaped_uri;unsafe.tracks[0].title=L"Never matches";
    assert(UpdatePlaylistDetails(unsafe,options,persisted,error)&&persisted.local==0);
    fs::remove_all(escaped_audio.parent_path());
    auto incomplete=Read(root/L"Old layout"/L"Already saved.flac");
    const auto complete_tag=incomplete.find("HISTORY_COMPLETE_STREAM=1");assert(complete_tag!=std::string::npos);
    incomplete[complete_tag+24]='0';
    const auto incomplete_uri="spotify:track:"+std::string(22,'I');
    incomplete.replace(incomplete.find(a),a.size(),incomplete_uri);
    const auto incomplete_path=root/L"Incomplete"/L"Incomplete.flac";
    fs::create_directories(incomplete_path.parent_path());Write(incomplete_path,incomplete);IndexRecording(incomplete_path,incomplete_uri);
    unsafe.tracks[0].spotify_uri=incomplete_uri;
    assert(UpdatePlaylistDetails(unsafe,options,persisted,error)&&persisted.local==0);
    content=Read(result.path);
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
    assert(ReadPlaylistDetails(options.root,good.snapshot.uri,persisted,error));
    assert(persisted.total==5&&persisted.local==4&&persisted.saved&&persisted.saved_utc==initial_date);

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
    assert(PlaylistExportPollScript().find(L"__floggfyExportPlayingPlaylist")==std::wstring::npos);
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
    // Legacy LF exports seed durable URI/order/name/date details, while
    // preserving their original save date during path rebuilds.
    const auto legacy_uri="spotify:playlist:"+std::string(22,'J');
    const auto legacy_export=root/L"PlayLists"/L"Legacy exported.m3u8";
    Write(legacy_export,"#EXTM3U\n#FLOGGFY-PLAYLIST:"+legacy_uri+
        "\n#FLOGGFY-SAVED:2020-02-03T04:05:06Z\n#PLAYLIST:Legacy name\n#FLOGGFY-URI:"+a+"\nold.flac\n");
    assert(RefreshPlaylistExports(options.root,refreshed,error));
    assert(ReadPlaylistDetails(options.root,legacy_uri,persisted,error));
    assert(persisted.saved&&persisted.total==1&&persisted.local==1&&persisted.name==L"Legacy name"&&
           persisted.saved_utc==L"2020-02-03T04:05:06Z");
    const auto legacy_bytes=Read(legacy_export);
    Write(legacy_export,"#EXTM3U\n#FLOGGFY-PLAYLIST:"+good.snapshot.uri+"\n");
    assert(ReadPlaylistDetails(options.root,legacy_uri,persisted,error)&&!persisted.saved);
    Write(legacy_export,legacy_bytes);fs::remove(legacy_export);
    RunTargetedPlaylistTrackTests(root);
    RunBareSharePlaylistTests(root);
    RunPlaylistExportReviewTests(root);
    RunPlaylistStoreReviewTests(root);
    RunPlaylistDetailsControllerTests();
    RunSharedPlaylistControllerSyncTest(root);
    std::puts("PASS: complete playlist assembly, first-run export, Soggfy lookup, and concurrent rebuild protection");
    return 0;
}
