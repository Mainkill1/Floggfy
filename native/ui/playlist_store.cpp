#define WIN32_LEAN_AND_MEAN
#include "playlist_store.h"
#include "catalog_storage.h"
#include "../media/marked_recording.h"
#include "../media/recording_formats.h"
#include "../tooling/history_settings.h"
#include "../tooling/windows_handle.h"
#include <algorithm>
#include <string_view>

namespace history {
namespace {
namespace fs=std::filesystem;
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
    if(!count)throw std::runtime_error("invalid UTF-8 in playlist database");
    std::wstring result(count,L'\0');
    MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,text.data(),int(text.size()),result.data(),count);
    return result;
}
bool PlainDirectory(const fs::path& path) {
    return IsPlainDirectoryPath(path.native());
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
// Retain the last known copy through transient I/O failures. Completed reads
// of invalid metadata and confirmed identity mismatches invalidate the path.
bool RetainPlaylistFile(const fs::path& path,const Catalog& track) {
    const auto attributes=GetFileAttributesW(WindowsPath(path.native()).c_str());
    if(attributes==INVALID_FILE_ATTRIBUTES)return !win32::PathMissing(GetLastError());
    if(!win32::IsFile(attributes)||(attributes&FILE_ATTRIBUTE_REPARSE_POINT))return false;
    MarkedRecording recording;
    std::string detail;
    const auto status=ReadMarkedRecordingStatus(path.native(),recording,detail);
    if(status==MarkedReadStatus::Unavailable)return true;
    if(status==MarkedReadStatus::Invalid)return false;
    if(!recording.uri.empty())return recording.uri==track.spotify_uri;
    if(recording.soggfy_identity_conflict)return false;
    if(!recording.soggfy_track_id.empty())
        return ValidSpotifyTrackUri(track.spotify_uri)&&track.spotify_uri.compare(14,22,recording.soggfy_track_id)==0;
    return true;
}
bool SavedPlaylistIdentity(const fs::path& path,const std::string& uri) {
    if(!PlainFile(path))return false;
    const win32::Handle file{CreateFileW(WindowsPath(path.native()).c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE,
                                      nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr)};
    if(file.value==INVALID_HANDLE_VALUE)return false;
    char bytes[4096];DWORD count=0;
    if(!ReadFile(file.value,bytes,sizeof(bytes),&count,nullptr))return false;
    const std::string_view header(bytes,count);
    if(header.rfind("#EXTM3U",0)!=0)return false;
    const auto marker="\n#FLOGGFY-PLAYLIST:"+uri;
    const auto at=header.find(marker);
    if(at==std::string_view::npos)return false;
    const auto end=at+marker.size();
    return end<header.size()&&(header[end]=='\n'||(header[end]=='\r'&&end+1<header.size()&&header[end+1]=='\n'));
}
}
namespace fs=std::filesystem;
PlaylistDatabase::~PlaylistDatabase() {if(transaction_)sqlite3_exec(db_.get(),"ROLLBACK",nullptr,nullptr,nullptr);}

bool PlaylistDatabase::Open(const fs::path& root) {
    const auto settings=GetSettings();
    const bool custom=settings.floggfy_data_location!=0;
    if(custom&&!settings.root.empty()&&LibraryIdentity(settings.root)!=LibraryIdentity(root.native()))return false;
    const auto path=CatalogDatabasePath(settings,root.native());
    if(path.empty())return false;
    const auto state=catalog_storage::Inspect(path);
    if(state==catalog_storage::FileState::Unavailable)return false;
    int flags=SQLITE_OPEN_READWRITE|SQLITE_OPEN_NOMUTEX;
    if(state==catalog_storage::FileState::Missing) {
        // Only the Saved worker can publish a migration. In particular, an
        // offline prior location cannot be treated as an empty library.
        const auto sources=catalog_storage::FindSources(settings,root,path);
        if(sources.unavailable||!sources.first.empty())return false;
        if(!catalog_storage::MakeDirectory(path.parent_path()))return false;
        flags|=SQLITE_OPEN_CREATE;
    }
    db_=sqlite::Open(path.u8string(),flags,"win32-longpath");
    if(!db_||sqlite3_busy_timeout(db_.get(),1000)!=SQLITE_OK)return false;
    if(custom&&catalog_storage::CheckJournalMode(db_)!=catalog_storage::JournalMode::Rollback)return false;
    // Ordinary details reads remain readers while Saved holds a write
    // reservation. Only a missing schema needs the migration transaction.
    constexpr auto ready="SELECT live.unavailable,frozen.unavailable,details.local,marked.path FROM "
        "playlist_entries AS live,playlist_export_entries AS frozen,playlist_details AS details,marked_files AS marked LIMIT 0";
    if(sqlite::Prepare(db_,ready))return true;
    if(!Begin())return false;
    const auto rollback=[&] {Exec("ROLLBACK");transaction_=false;return false;};
    if(!Exec("CREATE TABLE IF NOT EXISTS marked_files("
                "path TEXT PRIMARY KEY COLLATE NOCASE,uri TEXT NOT NULL,saved_utc TEXT NOT NULL,"
                "bytes INTEGER NOT NULL,write_time INTEGER NOT NULL);"
                "CREATE INDEX IF NOT EXISTS marked_files_uri_path ON marked_files(uri,path);"
                "CREATE TABLE IF NOT EXISTS playlist_details("
                "uri TEXT PRIMARY KEY,name TEXT NOT NULL,path TEXT NOT NULL DEFAULT '',"
                "saved_utc TEXT NOT NULL DEFAULT '',total INTEGER NOT NULL,local INTEGER NOT NULL);"
                "CREATE TABLE IF NOT EXISTS playlist_entries("
                "playlist_uri TEXT NOT NULL,position INTEGER NOT NULL,media_uri TEXT NOT NULL,"
                "local_path TEXT NOT NULL,unavailable INTEGER NOT NULL DEFAULT 0,PRIMARY KEY(playlist_uri,position));"
                "CREATE INDEX IF NOT EXISTS playlist_entries_media ON playlist_entries(media_uri,playlist_uri);"))return rollback();
    if(!sqlite::Prepare(db_,"SELECT unavailable FROM playlist_entries LIMIT 0")&&
       !Exec("ALTER TABLE playlist_entries ADD COLUMN unavailable INTEGER NOT NULL DEFAULT 0"))return rollback();
    // The table's creation and seed are one atomic migration. Its existence is
    // the migration marker: reopening must not refill removed export positions.
    bool migrated=false;
    {
        auto query=sqlite::Prepare(db_,"SELECT 1 FROM sqlite_master WHERE type='table' AND name='playlist_export_entries'");
        if(!query)return rollback();
        sqlite::Execution row(query);const auto status=row.Step();
        if(status!=SQLITE_ROW&&status!=SQLITE_DONE)return rollback();
        migrated=status==SQLITE_ROW;
    }
    if(!migrated&&!Exec("CREATE TABLE playlist_export_entries("
                "playlist_uri TEXT NOT NULL,position INTEGER NOT NULL,media_uri TEXT NOT NULL,"
                "local_path TEXT NOT NULL,unavailable INTEGER NOT NULL DEFAULT 0,PRIMARY KEY(playlist_uri,position));"
                "CREATE INDEX playlist_export_entries_media ON playlist_export_entries(media_uri,playlist_uri);"
                "INSERT INTO playlist_export_entries SELECT entries.playlist_uri,entries.position,entries.media_uri,entries.local_path,entries.unavailable FROM playlist_entries AS entries "
                "JOIN playlist_details AS details ON details.uri=entries.playlist_uri WHERE details.path<>'';"))return rollback();
    if(!Commit())return rollback();
    return true;
}

bool PlaylistDatabase::Exec(const char* sql) {return sqlite3_exec(db_.get(),sql,nullptr,nullptr,nullptr)==SQLITE_OK;}

bool PlaylistDatabase::Begin() {if(!Exec("BEGIN IMMEDIATE"))return false;transaction_=true;return true;}

bool PlaylistDatabase::Commit() {if(!Exec("COMMIT"))return false;transaction_=false;return true;}

bool PlaylistDatabase::Lookup(const fs::path& root,const std::unordered_set<std::string>& wanted,
            std::unordered_map<std::string,fs::path>& found,PlaylistExportPermit permit,void* context) {
    auto query=sqlite::Prepare(db_,"SELECT path FROM marked_files WHERE uri=? ORDER BY path");
    if(!query)return false;
    for(const auto& uri:wanted) {
        if(permit&&!permit(context))return false;
        sqlite::Execution rows(query);if(!rows.BindText(1,uri))return false;
        int status;while((status=rows.Step())==SQLITE_ROW) {
            const auto relative=fs::u8path(rows.Text(0));
            if(relative.empty()||relative.has_root_path())continue;
            bool safe=true;
            for(const auto& part:relative)if(part==L".."||part==L"."||part.native().find(L':')!=std::wstring::npos){safe=false;break;}
            auto path=root;
            for(const auto& part:relative) {
                path/=part;
                if(path!=root/relative&&!PlainDirectory(path)){safe=false;break;}
            }
            const auto rank=FormatRank(path);
            MarkedRecording recording;std::string detail;
            if(!safe||rank<0||!PlainFile(path)||!ReadMarkedRecording(path.native(),recording,detail)||!recording.complete||recording.uri!=uri)continue;
            auto current=found.find(uri);
            if(current==found.end())found.emplace(uri,path);
            else if(rank<FormatRank(current->second)||(rank==FormatRank(current->second)&&
                    _wcsicmp(path.c_str(),current->second.c_str())<0))current->second=path;
        }
        if(status!=SQLITE_DONE)return false;
    }
    return true;
}

bool PlaylistDatabase::Read(const std::string& uri,PlaylistDetails& detail,bool validate_saved,bool* missing) {
    if(missing)*missing=false;
    auto query=sqlite::Prepare(db_,"SELECT name,path,saved_utc,total,local,(SELECT count(*) FROM playlist_entries WHERE playlist_uri=playlist_details.uri AND unavailable=1) FROM playlist_details WHERE uri=?");
    if(!query)return false;
    sqlite::Execution row(query);
    if(!row.BindText(1,uri))return false;
    const auto status=row.Step();
    if(missing)*missing=status==SQLITE_DONE;
    if(status!=SQLITE_ROW)return false;
    detail.uri=uri;detail.name=WideText(row.Text(0));detail.path=WideText(row.Text(1));
    detail.saved_utc=WideText(row.Text(2));detail.total=size_t(row.Integer(3));detail.local=size_t(row.Integer(4));
    detail.unavailable=size_t(row.Integer(5));
    detail.saved=!detail.path.empty()&&(!validate_saved||SavedPlaylistIdentity(detail.path,uri));
    if(!detail.saved){detail.path.clear();detail.saved_utc.clear();}
    return true;
}

bool PlaylistDatabase::HasMembership(const std::string& media_uri,bool& present) {
    present=false;
    auto query=sqlite::Prepare(db_,"SELECT EXISTS(SELECT 1 FROM playlist_entries WHERE media_uri=?1) "
        "OR EXISTS(SELECT 1 FROM playlist_export_entries WHERE media_uri=?1)");
    if(!query)return false;
    sqlite::Execution row(query);
    if(!row.BindText(1,media_uri)||row.Step()!=SQLITE_ROW)return false;
    present=row.Integer(0)!=0;
    return true;
}

bool PlaylistDatabase::SavedPlaylistsContaining(const std::string& media_uri,std::vector<std::string>& playlists) {
    auto query=sqlite::Prepare(db_,"SELECT DISTINCT entries.playlist_uri FROM playlist_export_entries AS entries "
        "JOIN playlist_details AS details ON details.uri=entries.playlist_uri "
        "WHERE entries.media_uri=? AND details.path<>'' ORDER BY entries.playlist_uri");
    if(!query)return false;
    sqlite::Execution rows(query);if(!rows.BindText(1,media_uri))return false;
    int status;
    while((status=rows.Step())==SQLITE_ROW)playlists.push_back(rows.Text(0));
    return status==SQLITE_DONE;
}

bool PlaylistDatabase::ReadEntries(const std::string& uri,std::vector<PlaylistStoredEntry>& entries) {
    auto query=sqlite::Prepare(db_,"SELECT media_uri,unavailable FROM playlist_export_entries WHERE playlist_uri=? ORDER BY position");
    if(!query)return false;
    sqlite::Execution rows(query);if(!rows.BindText(1,uri))return false;
    int status;
    while((status=rows.Step())==SQLITE_ROW) {
        if(entries.size()>=10000)return false;
        entries.push_back({rows.Text(0),rows.Integer(1)!=0});
    }
    return status==SQLITE_DONE;
}

bool PlaylistDatabase::UpdateLiveTrackPath(const std::string& media_uri,const fs::path& path) {
    auto update=sqlite::Prepare(db_,"UPDATE playlist_entries SET local_path=? WHERE media_uri=?");
    if(!update)return false;
    {sqlite::Execution row(update);
        if(!row.BindText(1,Utf8Text(path.native()))||!row.BindText(2,media_uri)||row.Step()!=SQLITE_DONE)return false;
    }
    auto count=sqlite::Prepare(db_,"UPDATE playlist_details SET local=(SELECT count(*) FROM playlist_entries "
        "WHERE playlist_uri=playlist_details.uri AND local_path<>'') WHERE uri IN "
        "(SELECT playlist_uri FROM playlist_entries WHERE media_uri=?)");
    if(!count)return false;
    sqlite::Execution row(count);return row.BindText(1,media_uri)&&row.Step()==SQLITE_DONE;
}

bool PlaylistDatabase::UpdateTrackPath(const std::string& playlist_uri,const std::string& media_uri,const fs::path& path) {
    for(const auto table:{"playlist_entries","playlist_export_entries"}) {
        const auto sql=std::string("UPDATE ")+table+" SET local_path=? WHERE playlist_uri=? AND media_uri=?";
        auto update=sqlite::Prepare(db_,sql.c_str());if(!update)return false;
        sqlite::Execution row(update);
        if(!row.BindText(1,Utf8Text(path.native()))||!row.BindText(2,playlist_uri)||!row.BindText(3,media_uri)||row.Step()!=SQLITE_DONE)return false;
    }
    auto count=sqlite::Prepare(db_,"UPDATE playlist_details SET local=(SELECT count(*) FROM playlist_entries WHERE playlist_uri=? AND local_path<>'') WHERE uri=?");
    if(!count)return false;
    sqlite::Execution row(count);
    return row.BindText(1,playlist_uri)&&row.BindText(2,playlist_uri)&&row.Step()==SQLITE_DONE;
}

bool PlaylistDatabase::Store(const PlaylistSnapshot& snapshot,const std::vector<fs::path>& paths,
           const std::wstring& saved_path,const std::string& date,PlaylistStoreMode mode) {
    if(paths.size()!=snapshot.tracks.size())return false;
    bool preserve_live=false;
    if(mode==PlaylistStoreMode::LegacyImport) {
        if(saved_path.empty())return false;
        auto existing=sqlite::Prepare(db_,"SELECT 1 FROM playlist_details WHERE uri=?");if(!existing)return false;
        sqlite::Execution row(existing);if(!row.BindText(1,snapshot.uri))return false;
        const auto status=row.Step();if(status!=SQLITE_ROW&&status!=SQLITE_DONE)return false;
        preserve_live=status==SQLITE_ROW;
    }
    auto effective_paths=paths;
    if(saved_path.empty()&&std::any_of(paths.begin(),paths.end(),[](const auto& path){return path.empty();})) {
        // Playback can refresh while an unindexed recording is temporarily
        // unreadable. Recover only current URIs from their prior live/export
        // paths; an explicit export must persist exactly its rendered paths.
        auto previous=sqlite::Prepare(db_,"SELECT local_path FROM playlist_entries WHERE playlist_uri=? AND media_uri=? AND local_path<>'' "
            "UNION SELECT local_path FROM playlist_export_entries WHERE playlist_uri=? AND media_uri=? AND local_path<>''");
        if(!previous)return false;
        std::unordered_map<std::string,fs::path> retained;
        for(size_t i=0;i<snapshot.tracks.size();++i) {
            if(!effective_paths[i].empty())continue;
            const auto& track=snapshot.tracks[i];
            auto cached=retained.find(track.spotify_uri);
            if(cached==retained.end()) {
                fs::path path;
                sqlite::Execution rows(previous);
                if(!rows.BindText(1,snapshot.uri)||!rows.BindText(2,track.spotify_uri)||
                   !rows.BindText(3,snapshot.uri)||!rows.BindText(4,track.spotify_uri))return false;
                int status;
                while((status=rows.Step())==SQLITE_ROW) {
                    const auto candidate=fs::u8path(rows.Text(0));
                    if(RetainPlaylistFile(candidate,track)){path=candidate;break;}
                }
                if(status!=SQLITE_ROW&&status!=SQLITE_DONE)return false;
                cached=retained.emplace(track.spotify_uri,std::move(path)).first;
            }
            effective_paths[i]=cached->second;
        }
    }
    size_t local=0;for(const auto& path:effective_paths)if(!path.empty())++local;
    if(!saved_path.empty()) {
        auto invalidate=sqlite::Prepare(db_,"UPDATE playlist_details SET path='',saved_utc='' WHERE path=? COLLATE NOCASE AND uri<>?");
        if(!invalidate)return false;
        sqlite::Execution row(invalidate);
        if(!row.BindText(1,Utf8Text(saved_path))||!row.BindText(2,snapshot.uri)||row.Step()!=SQLITE_DONE)return false;
    }
    auto upsert=sqlite::Prepare(db_,"INSERT INTO playlist_details(uri,name,path,saved_utc,total,local) VALUES(?,?,?,?,?,?) "
        "ON CONFLICT(uri) DO UPDATE SET name=CASE WHEN ?7 THEN playlist_details.name ELSE excluded.name END,"
        "total=CASE WHEN ?7 THEN playlist_details.total ELSE excluded.total END,"
        "local=CASE WHEN ?7 THEN playlist_details.local ELSE excluded.local END,"
        "path=CASE WHEN excluded.path<>'' THEN excluded.path ELSE playlist_details.path END,"
        "saved_utc=CASE WHEN excluded.path<>'' THEN excluded.saved_utc ELSE playlist_details.saved_utc END");
    if(!upsert)return false;
    {
        sqlite::Execution row(upsert);
        if(!row.BindText(1,snapshot.uri)||!row.BindText(2,Utf8Text(snapshot.name))||!row.BindText(3,Utf8Text(saved_path))||
           !row.BindText(4,date)||!row.BindInteger(5,snapshot.tracks.size())||!row.BindInteger(6,local)||
           !row.BindInteger(7,preserve_live)||row.Step()!=SQLITE_DONE)return false;
    }
    for(const auto table:{"playlist_entries","playlist_export_entries"}) {
        if(preserve_live&&std::string_view(table)=="playlist_entries")continue;
        if(saved_path.empty()&&std::string_view(table)=="playlist_export_entries")continue;
        const auto erase_sql=std::string("DELETE FROM ")+table+" WHERE playlist_uri=?";
        auto erase=sqlite::Prepare(db_,erase_sql.c_str());if(!erase)return false;
        {sqlite::Execution row(erase);if(!row.BindText(1,snapshot.uri)||row.Step()!=SQLITE_DONE)return false;}
        const auto insert_sql=std::string("INSERT INTO ")+table+"(playlist_uri,position,media_uri,local_path,unavailable) VALUES(?,?,?,?,?)";
        auto insert=sqlite::Prepare(db_,insert_sql.c_str());if(!insert)return false;
        for(size_t i=0;i<snapshot.tracks.size();++i) {
            sqlite::Execution row(insert);
            if(!row.BindText(1,snapshot.uri)||!row.BindInteger(2,i)||!row.BindText(3,snapshot.tracks[i].spotify_uri)||
               !row.BindText(4,Utf8Text(effective_paths[i].native()))||!row.BindInteger(5,snapshot.unavailable.count(i)?1:0)||row.Step()!=SQLITE_DONE)return false;
        }
    }
    return true;
}

bool PlaylistDatabase::RefreshCounts(const fs::path& root,PlaylistExportPermit permit,void* context) {
    auto playlists=sqlite::Prepare(db_,"SELECT uri FROM playlist_details ORDER BY uri");
    auto update=sqlite::Prepare(db_,"UPDATE playlist_details SET local=(SELECT count(*) FROM playlist_entries "
        "WHERE playlist_uri=playlist_details.uri AND local_path<>'')");
    if(!playlists||!update||!Begin())return false;
    sqlite::Execution names(playlists);int status;
    while((status=names.Step())==SQLITE_ROW) {
        if(permit&&!permit(context))return false;
        const auto uri=names.Text(0);
        for(const auto table:{"playlist_entries","playlist_export_entries"}) {
            const auto select_sql=std::string("SELECT position,media_uri,local_path FROM ")+table+" WHERE playlist_uri=? ORDER BY position";
            const auto update_sql=std::string("UPDATE ")+table+" SET local_path=? WHERE playlist_uri=? AND position=?";
            auto select=sqlite::Prepare(db_,select_sql.c_str());auto path_update=sqlite::Prepare(db_,update_sql.c_str());
            if(!select||!path_update)return false;
            struct Entry{sqlite3_int64 position;std::string uri;fs::path path;};std::vector<Entry> entries;
            std::unordered_set<std::string> wanted;
            {sqlite::Execution rows(select);if(!rows.BindText(1,uri))return false;int entry_status;
                while((entry_status=rows.Step())==SQLITE_ROW) {
                    if(entries.size()>=10000)return false;
                    entries.push_back({rows.Integer(0),rows.Text(1),fs::u8path(rows.Text(2))});wanted.insert(entries.back().uri);
                }
                if(entry_status!=SQLITE_DONE)return false;
            }
            std::unordered_map<std::string,fs::path> found;
            if(!Lookup(root,wanted,found,permit,context))return false;
            for(const auto& entry:entries) {
                if(permit&&!permit(context))return false;
                Catalog track;track.spotify_uri=entry.uri;
                fs::path verified;
                const auto match=found.find(entry.uri);
                if(match!=found.end())verified=match->second;
                else if(!entry.path.empty()&&RetainPlaylistFile(entry.path,track))verified=entry.path;
                // Counts and subsequent arrivals derive from the same durable
                // paths, including last-known paths during transient failures.
                sqlite::Execution path(path_update);
                if(!path.BindText(1,Utf8Text(verified.native()))||!path.BindText(2,uri)||
                   !path.BindInteger(3,entry.position)||path.Step()!=SQLITE_DONE)return false;
            }
        }
    }
    if(status!=SQLITE_DONE||(permit&&!permit(context)))return false;
    {sqlite::Execution row(update);if(row.Step()!=SQLITE_DONE)return false;}
    return Commit();
}
}
