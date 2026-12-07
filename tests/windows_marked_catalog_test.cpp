#include "../native/ui/marked_catalog.h"
#include "../native/ui/playlist_export.h"
#include "../native/media/marked_recording.h"
#include "../native/tooling/history_settings.h"
#include "../native/tooling/async_log.h"
#include "../native/tooling/runtime_paths.h"
#include "../native/vendor/sqlite/sqlite3.h"
#include <atomic>
#include <cassert>
#include <cstring>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <thread>
#include <mutex>

using namespace std::chrono_literals;
namespace fs = std::filesystem;
namespace {
const std::string uri = "spotify:track:0123456789abcdefghijAB";
const std::string episode_uri = "spotify:episode:0123456789abcdefghijAB";
const std::string early = "2025-01-01T10:00:01Z";
const std::string late = "2025-02-01T10:00:01Z";
std::atomic<bool> block_reader{false}, reader_entered{false}, fail_reader{false}, backfill{false};
std::atomic<unsigned> starts{0}, finishes{0}, cancels{0}, read_warnings{0}, reads{0};
std::wstring test_data_root,test_library_root,test_storage_root;
std::mutex test_settings_mutex;
std::wstring TestLibraryRoot(){std::lock_guard<std::mutex> guard(test_settings_mutex);return test_library_root;}
std::atomic<unsigned> playlist_refreshes{0},saved_playlist_updates{0},episode_updates{0};
std::atomic<unsigned> deferred_playlist_updates{0};
std::atomic<unsigned> playlist_invalidations{0},playlist_update_attempts{0},index_write_failures{0};
std::atomic<bool> playlist_writer{false};
std::atomic<unsigned> playlist_writer_waits{0};
std::atomic<unsigned> migration_conflicts{0},migration_unavailable{0},wal_rejections{0};
int PlaylistWriterBusy(void*,int attempt) {
    ++playlist_writer_waits;Sleep(10);return attempt<500;
}
std::atomic<bool> defer_playlist_update{false}, pause_playlist_update{false}, playlist_update_entered{false};
void Configure(const std::wstring& root,bool enabled,const fs::path& storage={}) {
    {
        std::lock_guard<std::mutex> guard(test_settings_mutex);
        test_library_root=root;
        test_storage_root=storage.native();
    }
    history::ConfigureMarkedCatalog(root,enabled);
}
std::atomic<unsigned> replies_ready{0}, query_failures{0};
void ReplyReady() {
    // Delivery must be signalled outside the worker lock, after publication.
    assert(history::MarkedCatalogRevision() != 0);
    history::MarkedQueryReply reply;
    assert(history::TakeMarkedReply(reply) && reply.request == "notify");
    ++replies_ready;
}
template<class Predicate> void WaitFor(Predicate predicate,const char* condition="condition") {
    for (int attempt = 0; attempt != 2000; ++attempt) {
        if (predicate()) return;
        std::this_thread::sleep_for(5ms);
    }
    std::fprintf(stderr,"Timed out waiting for %s\n",condition);
    assert(false);
}
void Write(const fs::path& path, const std::string& date) {
    std::ofstream out(path);
    out << date << '\n';
}
bool Indexed(const fs::path& database,const char* path,const char* date=nullptr) {
    sqlite3* connection=nullptr;sqlite3_stmt* statement=nullptr;
    assert(sqlite3_open_v2(database.u8string().c_str(),&connection,SQLITE_OPEN_READONLY,nullptr)==SQLITE_OK);
    assert(sqlite3_busy_timeout(connection,1000)==SQLITE_OK);
    assert(sqlite3_prepare_v2(connection,"SELECT 1 FROM marked_files WHERE path=?1 AND (?2 IS NULL OR saved_utc=?2)",-1,&statement,nullptr)==SQLITE_OK);
    assert(sqlite3_bind_text(statement,1,path,-1,SQLITE_TRANSIENT)==SQLITE_OK);
    assert(sqlite3_bind_text(statement,2,date,-1,SQLITE_TRANSIENT)==SQLITE_OK);
    const auto status=sqlite3_step(statement);
    assert(status==SQLITE_ROW||status==SQLITE_DONE);
    sqlite3_finalize(statement);assert(sqlite3_close(connection)==SQLITE_OK);
    return status==SQLITE_ROW;
}
std::string Query() {
    assert(history::QueueMarkedQuery("request_1", {uri}));
    history::MarkedQueryReply reply;
    WaitFor([&] { return history::TakeMarkedReply(reply); });
    assert(reply.request == "request_1");
    if (reply.dates.empty()) return {};
    assert(reply.dates.size() == 1 && reply.dates.front().first == uri);
    return reply.dates.front().second;
}
}

// A second client publishes while the worker still holds the old file observation.
static std::atomic<unsigned> checks_before_publication{0};
static fs::path publication_file,publication_database;
static bool publish_replacement_file=true;
using FileAttributesEx=decltype(&GetFileAttributesExW);
extern "C" FileAttributesEx __real___imp_GetFileAttributesExW;
static BOOL WINAPI PublishAfterFileCheck(LPCWSTR path,GET_FILEEX_INFO_LEVELS level,LPVOID data) {
    const auto result=__real___imp_GetFileAttributesExW(path,level,data);
    const auto error=GetLastError();
    if(checks_before_publication&&path==history::WindowsPath(publication_file.native())&&--checks_before_publication==0) {
        if(publish_replacement_file)Write(publication_file,late+"\nreplacement from another client");
        WIN32_FILE_ATTRIBUTE_DATA stamp{};
        assert(__real___imp_GetFileAttributesExW(path,GetFileExInfoStandard,&stamp));
        sqlite3* publisher=nullptr;
        assert(sqlite3_open(publication_database.u8string().c_str(),&publisher)==SQLITE_OK);
        assert(sqlite3_busy_timeout(publisher,1000)==SQLITE_OK);
        sqlite3_stmt* row=nullptr;
        assert(sqlite3_prepare_v2(publisher,"INSERT OR REPLACE INTO marked_files VALUES('racing-file.ogg',?,?,?,?)",
                                  -1,&row,nullptr)==SQLITE_OK);
        assert(sqlite3_bind_text(row,1,uri.c_str(),-1,SQLITE_TRANSIENT)==SQLITE_OK);
        assert(sqlite3_bind_text(row,2,late.c_str(),-1,SQLITE_TRANSIENT)==SQLITE_OK);
        assert(sqlite3_bind_int64(row,3,(std::uint64_t{stamp.nFileSizeHigh}<<32)|stamp.nFileSizeLow)==SQLITE_OK);
        assert(sqlite3_bind_int64(row,4,(std::uint64_t{stamp.ftLastWriteTime.dwHighDateTime}<<32)|
                                    stamp.ftLastWriteTime.dwLowDateTime)==SQLITE_OK);
        assert(sqlite3_step(row)==SQLITE_DONE);
        assert(sqlite3_finalize(row)==SQLITE_OK);
        assert(sqlite3_close(publisher)==SQLITE_OK);
    }
    SetLastError(error);
    return result;
}
extern "C" { FileAttributesEx __wrap___imp_GetFileAttributesExW=PublishAfterFileCheck; }

// Count only application prepares, independent of SQLite's internal schema work.
static std::atomic<unsigned> catalog_prepares{0}, catalog_selects{0};
static std::atomic<bool> publish_competing_catalog{false};
static fs::path competing_catalog_path;
extern "C" int __real_sqlite3_step(sqlite3_stmt*);
extern "C" int __wrap_sqlite3_step(sqlite3_stmt* statement) {
    if (!sqlite3_stmt_busy(statement) && sqlite3_stmt_readonly(statement)) ++catalog_selects;
    return __real_sqlite3_step(statement);
}
extern "C" int __real_sqlite3_prepare_v2(sqlite3*, const char*, int, sqlite3_stmt**, const char**);
extern "C" int __wrap_sqlite3_prepare_v2(sqlite3* db, const char* sql, int length,
                                        sqlite3_stmt** statement, const char** tail) {
    if (std::strstr(sql, "marked_files")) ++catalog_prepares;
    if (std::strcmp(sql,"PRAGMA journal_mode=DELETE")==0&&publish_competing_catalog.exchange(false)) {
        // A second connection publishes while the worker is still finalizing
        // its backup. The completed staging file must not replace this winner.
        sqlite3* winner=nullptr;
        assert(sqlite3_open(competing_catalog_path.u8string().c_str(),&winner)==SQLITE_OK);
        assert(sqlite3_exec(winner,"CREATE TABLE winning_catalog(value TEXT); INSERT INTO winning_catalog VALUES('winner')",
                            nullptr,nullptr,nullptr)==SQLITE_OK);
        assert(sqlite3_close(winner)==SQLITE_OK);
    }
    return __real_sqlite3_prepare_v2(db, sql, length, statement, tail);
}

namespace history {
Settings GetSettings() {
    Settings settings;
    settings.metadata = backfill;
    settings.data_root=test_data_root;
    std::lock_guard<std::mutex> guard(test_settings_mutex);
    settings.root=test_library_root;
    settings.floggfy_data_location=test_storage_root.empty()?0:2;
    settings.floggfy_log_dir=test_storage_root;
    return settings;
}
bool RefreshPlaylistExports(const std::wstring& root,PlaylistRefreshResult& result,std::wstring&,
                            PlaylistExportPermit permit,void* context) {
    assert(fs::equivalent(fs::path(root),fs::path(TestLibraryRoot()))&&permit&&permit(context));
    ++playlist_refreshes;result={};return true;
}
bool RefreshSavedPlaylistsForTrack(const std::wstring& root,const std::wstring& path,const Catalog& track,
                                  std::wstring&,PlaylistExportPermit permit,void* context) {
    ++playlist_update_attempts;
    if(!permit||!permit(context)||!ValidSpotifyMediaUri(track.spotify_uri))return false;
    assert(fs::equivalent(fs::path(root),fs::path(TestLibraryRoot()))&&!path.empty()&&
           (track.spotify_uri==uri||track.spotify_uri==episode_uri));
    if(pause_playlist_update) {
        playlist_update_entered=true;
        WaitFor([] { return !pause_playlist_update.load(); },"release in-flight playlist update");
        return false;
    }
    if(defer_playlist_update)return false;
    // Preserve the production updater's recording identity check. The worker's
    // date index accepts only tracks, while saved playlist membership includes episodes.
    MarkedRecording recording;std::string error;
    if(!ReadMarkedRecording(path,recording,error)||!recording.complete||recording.uri!=track.spotify_uri)return false;
    if(playlist_writer) {
        sqlite3* writer=nullptr;
        const auto database=MarkedCatalogPath(test_data_root,root);
        assert(sqlite3_open(database.u8string().c_str(),&writer)==SQLITE_OK);
        assert(sqlite3_busy_handler(writer,PlaylistWriterBusy,nullptr)==SQLITE_OK);
        assert(sqlite3_exec(writer,"BEGIN IMMEDIATE; INSERT INTO playlist_writer_evidence VALUES('updated'); COMMIT",
                            nullptr,nullptr,nullptr)==SQLITE_OK);
        assert(sqlite3_close(writer)==SQLITE_OK);
    }
    if(track.spotify_uri==episode_uri)++episode_updates;
    ++saved_playlist_updates;return true;
}
void InvalidatePlaylistDetails(){++playlist_invalidations;}
void LogEvent(LogKind kind, const char*, const std::string& detail) {
    if (kind == LogKind::Warning && detail.find("multiple catalog migration sources") != std::string::npos) ++migration_conflicts;
    if (kind == LogKind::Warning && detail == "catalog migration source is unavailable") ++migration_unavailable;
    if (kind == LogKind::Warning && detail.find("rollback journal mode") != std::string::npos) ++wal_rejections;
    if (kind == LogKind::Warning && detail.find("could not change file evidence") != std::string::npos) ++index_write_failures;
    if (kind == LogKind::Warning && detail == "saved playlist update deferred; will retry") ++deferred_playlist_updates;
    if (kind == LogKind::Warning && detail == "could not read saved dates; query can be retried") ++query_failures;
    if (kind == LogKind::Activity && detail == "rebuild started") ++starts;
    if (kind == LogKind::Activity && detail == "rebuild cancelled") ++cancels;
    if (kind == LogKind::Finished && detail.find("scanned=") != std::string::npos &&
        detail.find(" indexed=") != std::string::npos && detail.find(" missing=") != std::string::npos &&
        detail.find(" errors=") != std::string::npos) ++finishes;
    if (kind == LogKind::Warning && detail.find("older.ogg") != std::string::npos &&
        detail.find("transient test error") != std::string::npos) ++read_warnings;
}
MarkedReadStatus ReadMarkedRecordingStatus(const std::wstring& path, MarkedRecording& record, std::string& error) {
    ++reads;
    if (block_reader) {
        reader_entered = true;
        WaitFor([] { return !block_reader.load(); });
    }
    if (fail_reader) {
        error = "transient test error";
        return MarkedReadStatus::Unavailable;
    }
    std::ifstream in{fs::path(path)};
    if (!in.is_open()) return MarkedReadStatus::Unavailable;
    if (!std::getline(in, record.saved_utc))
        return in.bad() ? MarkedReadStatus::Unavailable : MarkedReadStatus::Invalid;
    std::string replacement_uri;
    const bool explicit_uri=bool(std::getline(in, replacement_uri));
    record.uri = explicit_uri&&(replacement_uri.empty()||history::ValidSpotifyMediaUri(replacement_uri)) ? replacement_uri : uri;
    record.complete = record.owned = true;
    return MarkedReadStatus::Read;
}
bool ReadMarkedRecording(const std::wstring& path, MarkedRecording& record, std::string& error) {
    return ReadMarkedRecordingStatus(path,record,error)==MarkedReadStatus::Read;
}
bool BackfillMarkedDate(const std::wstring& path, unsigned) {
    if (!backfill) return false;
    Write(fs::path(path), late);
    return true;
}
}

int main() {
    SetErrorMode(SEM_FAILCRITICALERRORS|SEM_NOGPFAULTERRORBOX);
    _set_error_mode(_OUT_TO_STDERR);
    const auto base = fs::temp_directory_path() /
        (L"floggfy-marked-test-" + std::to_wstring(GetCurrentProcessId()));
    test_data_root=(base/L"Spotify"/L"Floggfy").wstring();
    const auto root = base / L"original";
    const auto other = base / L"other";
    fs::create_directories(root / L"Unmatched");
    fs::create_directories(root / L"DumpStreams");
    fs::create_directories(other);
    auto spelling=root.wstring();
    for(auto& c:spelling)if(c>=L'a'&&c<=L'z')c-=L'a'-L'A';
    assert(history::LibraryIdentity(root.wstring())==history::LibraryIdentity(spelling+L"\\.\\"));
    assert(history::LibraryIdentity(root.wstring()+L"\\\u00c4")==history::LibraryIdentity(root.wstring()+L"\\\u00e4"));
    assert(history::MarkedCatalogPath(test_data_root,root.wstring())!=history::MarkedCatalogPath(test_data_root,other.wstring()));
    const auto a = root / L"older.ogg";
    const auto b = root / L"new.flac";
    Write(a, early);
    Write(b, late);
    Write(root / L"Unmatched" / L"ignored.ogg", late);
    Write(root / L"DumpStreams" / L"ignored.flac", late);
    Write(root / L"ignored.flac.partial", late);
    Configure(root.wstring(), true);
    assert(Query().empty());
    assert(history::QueueMarkedQuery("notify", {uri}, ReplyReady));
    WaitFor([] { return replies_ready.load() == 1; });
    auto revision = history::MarkedCatalogRevision();
    Configure(root.wstring(), true);
    assert(history::MarkedCatalogRevision() == revision);
    history::QueueMarkedFile(root.wstring(), a.wstring());
    history::QueueMarkedFile(root.wstring(), b.wstring());
    WaitFor([&] { return Query() == late; });
    assert(fs::is_regular_file(history::MarkedCatalogPath(test_data_root,root.wstring())));

    const char* missing_uri = "spotify:track:0000000000000000000000";
    const auto before_mixed = catalog_selects.load();
    assert(history::QueueMarkedQuery("mixed", {missing_uri, uri}));
    history::MarkedQueryReply mixed;
    WaitFor([&] { return history::TakeMarkedReply(mixed); });
    assert(mixed.dates.size() == 1 && mixed.dates.front() == std::make_pair(uri, late));
    assert(catalog_prepares == 3 && catalog_selects == before_mixed + 1);

    sqlite3* competing = nullptr;
    assert(sqlite3_open((history::MarkedCatalogPath(test_data_root,root.wstring())).u8string().c_str(), &competing) == SQLITE_OK);
    assert(sqlite3_exec(competing,"CREATE TABLE migration_evidence(value TEXT); INSERT INTO migration_evidence VALUES('preserved')",nullptr,nullptr,nullptr)==SQLITE_OK);
    assert(sqlite3_exec(competing, "BEGIN EXCLUSIVE", nullptr, nullptr, nullptr) == SQLITE_OK);
    assert(history::QueueMarkedQuery("locked_query", {uri}));
    history::MarkedQueryReply locked;
    WaitFor([&] { return query_failures.load() || history::TakeMarkedReply(locked); });
    assert(locked.request.empty());
    assert(sqlite3_exec(competing, "ROLLBACK", nullptr, nullptr, nullptr) == SQLITE_OK);
    assert(sqlite3_close(competing) == SQLITE_OK);
    assert(history::QueueMarkedQuery("locked_query", {uri}));
    WaitFor([&] { return history::TakeMarkedReply(locked); });
    assert(locked.request == "locked_query" && locked.dates.size() == 1 && locked.dates[0].second == late);

    Write(b, late + "\n" + missing_uri);
    assert(history::QueueMarkedQuery("replaced", {missing_uri, uri}));
    history::MarkedQueryReply replaced;
    WaitFor([&] { return history::TakeMarkedReply(replaced); });
    assert(replaced.dates.size() == 2);
    assert(replaced.dates[0] == std::make_pair(std::string(missing_uri), late));
    assert(replaced.dates[1] == std::make_pair(uri, early));

    fs::remove(b);
    assert(Query() == early);
    Write(a, late + "\nchanged");
    fail_reader = true;
    assert(Query().empty());
    assert(read_warnings == 1);
    fail_reader = false;
    assert(Query() == late);
    Write(a, early + "\nchanged again");
    assert(Query() == early);

    Write(a, late + "\nchanged for duplicate request");
    const auto before_retry = reads.load();
    block_reader = true;
    reader_entered = false;
    fail_reader = true;
    assert(history::QueueMarkedQuery("retry", {uri}));
    WaitFor([] { return reader_entered.load(); });
    assert(history::QueueMarkedQuery("retry", {uri}));
    block_reader = false;
    history::MarkedQueryReply repeated;
    WaitFor([&] { return history::TakeMarkedReply(repeated); });
    assert(repeated.request == "retry" && repeated.dates.empty());
    assert(reads == before_retry + 1);
    fail_reader = false;
    assert(history::QueueMarkedQuery("retry", {uri}));
    WaitFor([&] { return history::TakeMarkedReply(repeated); });
    assert(repeated.request == "retry" && repeated.dates.size() == 1 && repeated.dates[0].second == late);
    Write(a, early + "\nrestore early date");
    assert(Query() == early);

    reader_entered = false;
    Write(root / L"new-from-scan.m4a", late);
    block_reader = true;
    assert(history::ToggleMarkedRebuild());
    WaitFor([] { return reader_entered.load(); });
    assert(history::MarkedRebuildRunning() && history::ToggleMarkedRebuild());
    block_reader = false;
    assert(Query() == early);

    assert(history::QueueMarkedQuery("stale", {uri}));
    Configure(other.wstring(), true);
    history::MarkedQueryReply reply;
    assert(!history::TakeMarkedReply(reply));
    assert(Query().empty());
    Configure(root.wstring(), true);
    assert(Query() == early);
    assert(history::ToggleMarkedRebuild());
    WaitFor([] { return !history::MarkedRebuildRunning(); });
    assert(Query() == late);
    fs::remove(root / L"new-from-scan.m4a");
    assert(Query() == early);

    const auto dirt = root / L"more";
    fs::create_directory(dirt);
    for (int index = 0; index != 35; ++index) {
        Write(dirt / (L"duplicate-" + std::to_wstring(index) + L".mp3"), early);
    }
    Write(dirt / L"other-track.flac", late + "\n" + missing_uri);
    const auto legacy = root / L"z-legacy.ogg";
    Write(legacy, {});
    assert(history::ToggleMarkedRebuild());
    WaitFor([] { return !history::MarkedRebuildRunning(); });
    assert(Query() == early);
    backfill = true;
    assert(history::ToggleMarkedRebuild());
    WaitFor([] { return !history::MarkedRebuildRunning(); });
    assert(Query() == late);
    const auto before_paged = catalog_selects.load();
    assert(history::QueueMarkedQuery("paged", {uri, missing_uri}));
    history::MarkedQueryReply paged;
    WaitFor([&] { return history::TakeMarkedReply(paged); });
    assert(paged.dates == (decltype(paged.dates){{uri, late}, {missing_uri, late}}));
    assert(catalog_selects == before_paged + 2);
    assert(starts == 4 && cancels == 1 && finishes == 3);
    assert(playlist_refreshes==3); // Full rebuilds only; cancelled rebuild did not refresh.
    fail_reader=true;
    assert(history::ToggleMarkedRebuild());
    WaitFor([] { return !history::MarkedRebuildRunning(); });
    fail_reader=false;
    assert(playlist_refreshes==3); // Failed reads prevent path refresh as well.

    // Migration copies the whole database (including metadata outside the date
    // index), isolates library identities, and never changes music files.
    Configure(other.wstring(),true);
    assert(Query().empty());
    const auto migrated=base/L"legacy-library";
    fs::create_directory(migrated);
    fs::copy_file(history::MarkedCatalogPath(test_data_root,root.wstring()),migrated/L"Floggfy-marked.db");
    fs::copy_file(a,migrated/a.filename());
    const auto original_audio_size=fs::file_size(migrated/a.filename());
    Configure(migrated.wstring(),true);
    const auto migrated_db=history::MarkedCatalogPath(test_data_root,migrated.wstring());
    // Changing libraries prepares and migrates the DB without a renderer query.
    WaitFor([&] { return fs::is_regular_file(migrated_db); });
    assert(Query()==early);
    assert(fs::is_regular_file(migrated_db));
    assert(!fs::exists(migrated/L"Floggfy-marked.db"));
    assert(fs::is_regular_file(migrated_db.parent_path()/L"Legacy-marked.db"));
    assert(fs::file_size(migrated/a.filename())==original_audio_size);
    sqlite3* migrated_connection=nullptr;
    assert(sqlite3_open_v2(migrated_db.u8string().c_str(),&migrated_connection,SQLITE_OPEN_READONLY,nullptr)==SQLITE_OK);
    sqlite3_stmt* evidence=nullptr;
    assert(sqlite3_prepare_v2(migrated_connection,"SELECT value FROM migration_evidence",-1,&evidence,nullptr)==SQLITE_OK);
    assert(sqlite3_step(evidence)==SQLITE_ROW);
    assert(std::strcmp(reinterpret_cast<const char*>(sqlite3_column_text(evidence,0)),"preserved")==0);
    sqlite3_finalize(evidence);sqlite3_close(migrated_connection);

    // A stale legacy path must not prevent opening an already migrated catalog.
    Configure(other.wstring(),true);
    assert(Query().empty());
    fs::create_directory(migrated/L"Floggfy-marked.db");
    Configure(migrated.wstring(),true);
    assert(Query()==early);

    // A live WAL database must be backed up through SQLite, never copied as
    // a bare .db or split from its sidecars. Keep the source open during migration.
    Configure(other.wstring(),true);
    assert(Query().empty());
    const auto wal_library=base/L"legacy-wal";
    fs::create_directory(wal_library);
    fs::copy_file(migrated_db,wal_library/L"Floggfy-marked.db");
    fs::copy_file(a,wal_library/a.filename());
    sqlite3* wal_source=nullptr;
    assert(sqlite3_open((wal_library/L"Floggfy-marked.db").u8string().c_str(),&wal_source)==SQLITE_OK);
    assert(sqlite3_exec(wal_source,"PRAGMA journal_mode=WAL; INSERT INTO migration_evidence VALUES('committed WAL')",nullptr,nullptr,nullptr)==SQLITE_OK);
    Configure(wal_library.wstring(),true);
    assert(Query()==early);
    assert(fs::exists(wal_library/L"Floggfy-marked.db"));
    const auto wal_destination=history::MarkedCatalogPath(test_data_root,wal_library.wstring());
    assert(sqlite3_open_v2(wal_destination.u8string().c_str(),&migrated_connection,SQLITE_OPEN_READONLY,nullptr)==SQLITE_OK);
    assert(sqlite3_prepare_v2(migrated_connection,"SELECT value FROM migration_evidence WHERE value='committed WAL'",-1,&evidence,nullptr)==SQLITE_OK);
    assert(sqlite3_step(evidence)==SQLITE_ROW);
    sqlite3_finalize(evidence);sqlite3_close(migrated_connection);sqlite3_close(wal_source);

    // Playlist metadata also needs legacy migration while Saved marking is off.
    const auto disabled_library=base/L"disabled-legacy";
    fs::create_directory(disabled_library);
    fs::copy_file(migrated_db,disabled_library/L"Floggfy-marked.db");
    Configure(disabled_library.wstring(),false);
    const auto disabled_db=history::MarkedCatalogPath(test_data_root,disabled_library.wstring());
    WaitFor([&] { return fs::is_regular_file(disabled_db); });
    assert(!history::QueueMarkedQuery("still_disabled",{uri})&&!history::ToggleMarkedRebuild());

    assert(saved_playlist_updates==0); // Index-only queries and scans never schedule this hook.
    const auto saved_file=disabled_library/a.filename();Write(saved_file,early);
    history::Catalog saved_track;saved_track.spotify_uri=uri;
    const auto full_refreshes=playlist_refreshes.load();
    defer_playlist_update=true;
    history::QueueMarkedFile(disabled_library.wstring(),saved_file.wstring(),&saved_track);
    WaitFor([] { return deferred_playlist_updates.load()>0; },"disabled Saved update deferral");
    assert(playlist_invalidations==0);
    defer_playlist_update=false;
    WaitFor([] { return saved_playlist_updates.load()==1&&playlist_invalidations.load()==1; },"disabled Saved update invalidation");
    assert(playlist_refreshes==full_refreshes&&!history::MarkedRebuildRunning());

    // Publication must update saved playlist episodes even though they never
    // qualify for the track-only Saved date index. No seeded index row is used.
    const auto episode_file=disabled_library/L"episode.ogg";
    Write(episode_file,early+"\n"+episode_uri);
    history::Catalog saved_episode;saved_episode.spotify_uri=episode_uri;
    history::QueueMarkedFile(disabled_library.wstring(),episode_file.wstring(),&saved_episode);
    WaitFor([] { return episode_updates.load()==1&&playlist_invalidations.load()==2; },"disabled Saved episode update");
    Configure(disabled_library.wstring(),true);
    history::QueueMarkedFile(disabled_library.wstring(),episode_file.wstring(),&saved_episode);
    WaitFor([] { return episode_updates.load()==2&&playlist_invalidations.load()==3; },"enabled Saved episode update");
    assert(Query()==early);

    // An index-only event queued while the original playlist update is in
    // flight must keep the original notification when that update retries.
    const auto pending_playlist_updates=saved_playlist_updates.load();
    pause_playlist_update=true;
    history::QueueMarkedFile(disabled_library.native(),saved_file.native(),&saved_track);
    WaitFor([] {return playlist_update_entered.load();},"in-flight playlist update");
    history::QueueMarkedFile(disabled_library.native(),saved_file.native());
    pause_playlist_update=false;
    WaitFor([&] {return saved_playlist_updates>pending_playlist_updates;},"merged playlist update retried");
    // A temporary metadata read failure must retain the publication in the
    // existing queue, so the update completes when the recording can be read.
    const auto deferred_before_read_failure=deferred_playlist_updates.load();
    const auto updates_before_read_failure=saved_playlist_updates.load();
    const auto invalidations_before_read_failure=playlist_invalidations.load();
    const auto locked_audio=CreateFileW(saved_file.c_str(),GENERIC_READ,0,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    assert(locked_audio!=INVALID_HANDLE_VALUE);
    history::QueueMarkedFile(disabled_library.wstring(),saved_file.wstring(),&saved_track);
    WaitFor([&] { return deferred_playlist_updates.load()>deferred_before_read_failure; },"locked recording update deferral");
    assert(saved_playlist_updates==updates_before_read_failure&&playlist_invalidations==invalidations_before_read_failure);
    assert(CloseHandle(locked_audio));
    WaitFor([&] { return saved_playlist_updates.load()==updates_before_read_failure+1&&
                        playlist_invalidations.load()==invalidations_before_read_failure+1; },"unlocked recording update invalidation");
    assert(playlist_refreshes==full_refreshes&&!history::MarkedRebuildRunning());

    // Empty publication URIs and recordings deleted before queue processing
    // must leave no playlist or index work retrying forever.
    const auto no_uri_file=disabled_library/L"fallback-no-uri.ogg";
    Write(no_uri_file,early);
    playlist_update_entered=false;
    pause_playlist_update=true;
    history::QueueMarkedFile(disabled_library.native(),no_uri_file.native(),&saved_track);
    WaitFor([] {return playlist_update_entered.load();},"playlist update before replacement");
    Write(no_uri_file,early+"\n");
    history::MarkedRecording no_uri_record;std::string no_uri_error;
    assert(history::ReadMarkedRecording(no_uri_file.wstring(),no_uri_record,no_uri_error)&&no_uri_record.uri.empty());
    history::Catalog no_uri_track;
    const auto deleted_file=disabled_library/L"replaced-before-processing.ogg";
    Write(deleted_file,early);
    assert(fs::remove(deleted_file)&&!fs::exists(deleted_file));
    const auto attempts_before_no_uri=playlist_update_attempts.load();
    const auto reads_before_no_uri=reads.load();
    history::QueueMarkedFile(disabled_library.wstring(),deleted_file.wstring(),&saved_track);
    history::QueueMarkedFile(disabled_library.wstring(),no_uri_file.wstring(),&no_uri_track);
    pause_playlist_update=false;
    WaitFor([&] { return reads.load()>reads_before_no_uri; },"empty-URI metadata read");
    std::this_thread::sleep_for(2200ms); // Observe more than two worker retry intervals.
    assert(playlist_update_attempts==attempts_before_no_uri&&reads==reads_before_no_uri+1);

    // Completed reads that confirm corrupt metadata prune stale evidence and
    // finish both kinds of publication, including an already deferred playlist.
    const auto corrupt_index=disabled_library/L"corrupt-index.ogg";
    const auto corrupt_saved=disabled_library/L"corrupt-saved.ogg";
    const auto corrupt_deferred=disabled_library/L"corrupt-deferred.ogg";
    const auto corrupt_db=history::MarkedCatalogPath(test_data_root,disabled_library.wstring());
    Write(corrupt_index,early);Write(corrupt_saved,early);Write(corrupt_deferred,early);
    history::QueueMarkedFile(disabled_library.wstring(),corrupt_index.wstring());
    history::QueueMarkedFile(disabled_library.wstring(),corrupt_saved.wstring());
    WaitFor([&] { return Indexed(corrupt_db,"corrupt-index.ogg")&&Indexed(corrupt_db,"corrupt-saved.ogg"); },
            "seed corrupt recording evidence");
    const auto deferred_before_corruption=deferred_playlist_updates.load();
    defer_playlist_update=true;
    history::QueueMarkedFile(disabled_library.wstring(),corrupt_deferred.wstring(),&saved_track);
    WaitFor([&] { return deferred_playlist_updates.load()>deferred_before_corruption; },"deferred recording before corruption");
    assert(Indexed(corrupt_db,"corrupt-deferred.ogg"));
    std::ofstream(corrupt_index,std::ios::trunc).close();
    std::ofstream(corrupt_saved,std::ios::trunc).close();
    std::ofstream(corrupt_deferred,std::ios::trunc).close();
    const auto attempts_before_corruption=playlist_update_attempts.load();
    const auto reads_before_corruption=reads.load();
    const auto updates_before_corruption=saved_playlist_updates.load();
    const auto invalidations_before_corruption=playlist_invalidations.load();
    defer_playlist_update=false;
    history::QueueMarkedFile(disabled_library.wstring(),corrupt_index.wstring());
    history::QueueMarkedFile(disabled_library.wstring(),corrupt_saved.wstring(),&saved_track);
    WaitFor([&] { return !Indexed(corrupt_db,"corrupt-index.ogg")&&!Indexed(corrupt_db,"corrupt-saved.ogg")&&
                        !Indexed(corrupt_db,"corrupt-deferred.ogg"); },"corrupt recording evidence removal");
    std::this_thread::sleep_for(2200ms);
    assert(reads==reads_before_corruption+3&&playlist_update_attempts==attempts_before_corruption);
    assert(saved_playlist_updates==updates_before_corruption&&playlist_invalidations==invalidations_before_corruption);
    const auto refreshes_before_corrupt_scan=playlist_refreshes.load();
    assert(history::ToggleMarkedRebuild());
    WaitFor([] { return !history::MarkedRebuildRunning(); });
    assert(playlist_refreshes==refreshes_before_corrupt_scan+1); // Corruption is not an I/O failure.

    // The index has a 100ms busy timeout. A separate playlist connection can
    // still wait for the same writer, succeed, and leave only index work to retry.
    const auto write_locked_file=disabled_library/L"writer-locked.ogg";
    Write(write_locked_file,late);
    const auto write_locked_db=history::MarkedCatalogPath(test_data_root,disabled_library.wstring());
    assert(sqlite3_open(write_locked_db.u8string().c_str(),&competing)==SQLITE_OK);
    assert(sqlite3_exec(competing,"CREATE TABLE playlist_writer_evidence(value TEXT); BEGIN IMMEDIATE",
                        nullptr,nullptr,nullptr)==SQLITE_OK);
    const auto failures_before_writer=index_write_failures.load();
    const auto updates_before_writer=saved_playlist_updates.load();
    const auto attempts_before_writer=playlist_update_attempts.load();
    const auto invalidations_before_writer=playlist_invalidations.load();
    playlist_writer=true;playlist_writer_waits=0;
    history::QueueMarkedFile(disabled_library.wstring(),write_locked_file.wstring(),&saved_track);
    WaitFor([] { return playlist_writer_waits.load()>0; },"playlist connection waiting for writer");
    assert(index_write_failures==failures_before_writer+1);
    assert(sqlite3_exec(competing,"ROLLBACK",nullptr,nullptr,nullptr)==SQLITE_OK);
    assert(sqlite3_close(competing)==SQLITE_OK);competing=nullptr;
    WaitFor([&] { return saved_playlist_updates.load()==updates_before_writer+1&&
                        playlist_invalidations.load()==invalidations_before_writer+1; },"playlist connection completed after writer release");
    sqlite3* observer=nullptr;sqlite3_stmt* indexed_recording=nullptr;
    assert(sqlite3_open_v2(write_locked_db.u8string().c_str(),&observer,SQLITE_OPEN_READONLY,nullptr)==SQLITE_OK);
    assert(sqlite3_prepare_v2(observer,"SELECT 1 FROM marked_files WHERE path='writer-locked.ogg'",-1,&indexed_recording,nullptr)==SQLITE_OK);
    const auto indexed=[&] {
        const auto status=sqlite3_step(indexed_recording);
        assert(status==SQLITE_ROW||status==SQLITE_DONE);
        assert(sqlite3_reset(indexed_recording)==SQLITE_OK);return status==SQLITE_ROW;
    };
    WaitFor(indexed,"independent index write retry after playlist success");
    sqlite3_finalize(indexed_recording);assert(sqlite3_close(observer)==SQLITE_OK);
    playlist_writer=false;
    assert(playlist_update_attempts==attempts_before_writer+1&&saved_playlist_updates==updates_before_writer+1&&
           playlist_invalidations==invalidations_before_writer+1);

    // Settings retain the user's trailing slash; worker paths are normalized.
    // Both rebuild publication and deferred targeted updates need the same permit.
    const auto slashed_root=disabled_library.wstring()+L"\\";
    Configure(slashed_root,true);
    const auto refreshes_before_slash=playlist_refreshes.load();
    assert(history::ToggleMarkedRebuild());
    WaitFor([] { return !history::MarkedRebuildRunning(); });
    assert(playlist_refreshes==refreshes_before_slash+1);
    const auto deferred_before_slash=deferred_playlist_updates.load();
    const auto updates_before_slash=saved_playlist_updates.load();
    const auto invalidations_before_slash=playlist_invalidations.load();
    defer_playlist_update=true;
    history::QueueMarkedFile(slashed_root,saved_file.wstring(),&saved_track);
    WaitFor([&] { return deferred_playlist_updates.load()>deferred_before_slash; },"trailing-slash update deferral");
    assert(playlist_invalidations==invalidations_before_slash);
    defer_playlist_update=false;
    WaitFor([&] { return saved_playlist_updates.load()==updates_before_slash+1&&
                        playlist_invalidations.load()==invalidations_before_slash+1; },"trailing-slash update invalidation");
    assert(playlist_refreshes==refreshes_before_slash+1);

    // Copy the current index and both playlist representations into the
    // configured storage. Leave the local installation's source intact.
    const auto custom_library=base/L"custom-library";
    const auto storage=base/L"outside Spotify";
    const auto custom_db=history::MarkedCatalogPath(storage.native(),custom_library.native());
    const auto current_db=history::MarkedCatalogPath(test_data_root,custom_library.wstring());
    fs::create_directories(custom_library);
    fs::create_directories(current_db.parent_path());
    fs::copy_file(migrated_db,current_db);
    fs::copy_file(a,custom_library/a.filename());
    assert(sqlite3_open(current_db.u8string().c_str(),&competing)==SQLITE_OK);
    assert(sqlite3_exec(competing,
        "CREATE TABLE playlist_details(uri TEXT,name TEXT); INSERT INTO playlist_details VALUES('playlist','kept');"
        "CREATE TABLE playlist_entries(playlist_uri TEXT,position INTEGER,media_uri TEXT);"
        "INSERT INTO playlist_entries VALUES('playlist',1,'live');"
        "CREATE TABLE playlist_export_entries(playlist_uri TEXT,position INTEGER,media_uri TEXT);"
        "INSERT INTO playlist_export_entries VALUES('playlist',2,'frozen');",nullptr,nullptr,nullptr)==SQLITE_OK);
    assert(sqlite3_close(competing)==SQLITE_OK);
    Configure(custom_library.wstring(),true,storage);
    assert(Query()==early);
    assert(fs::is_regular_file(custom_db)&&fs::is_regular_file(current_db));
    assert(sqlite3_open_v2(custom_db.u8string().c_str(),&observer,SQLITE_OPEN_READWRITE,nullptr)==SQLITE_OK);
    for(const auto* sql:{"SELECT 1 FROM playlist_details WHERE name='kept'",
                         "SELECT 1 FROM playlist_entries WHERE position=1 AND media_uri='live'",
                         "SELECT 1 FROM playlist_export_entries WHERE position=2 AND media_uri='frozen'"}) {
        sqlite3_stmt* row=nullptr;
        assert(sqlite3_prepare_v2(observer,sql,-1,&row,nullptr)==SQLITE_OK);
        assert(sqlite3_step(row)==SQLITE_ROW);
        assert(sqlite3_finalize(row)==SQLITE_OK);
    }
    assert(sqlite3_busy_timeout(observer,1000)==SQLITE_OK);
    const auto before_external=history::MarkedCatalogRevision();
    const auto invalidations_before_external=playlist_invalidations.load();
    const auto reads_before_external=reads.load();
    const auto scans_before_external=starts.load();
    assert(sqlite3_exec(observer,"UPDATE marked_files SET saved_utc='2025-02-01T10:00:01Z'",nullptr,nullptr,nullptr)==SQLITE_OK);
    const auto poll_deadline=std::chrono::steady_clock::now()+3s;
    while(playlist_invalidations==invalidations_before_external&&std::chrono::steady_clock::now()<poll_deadline)Sleep(5);
    assert(playlist_invalidations==invalidations_before_external+1);
    assert(history::MarkedCatalogRevision()==before_external+1);
    assert(reads==reads_before_external&&starts==scans_before_external);
    assert(Query()==late&&reads==reads_before_external);

    // A transient metadata error must not cache an absent date on shared storage.
    Write(custom_library/a.filename(),late+"\nchanged while metadata was unavailable");
    const auto failures_before_shared_read=query_failures.load();
    fail_reader=true;
    assert(history::QueueMarkedQuery("shared_retry",{uri}));
    WaitFor([&] { return query_failures>failures_before_shared_read; },"retryable shared catalog read");
    history::MarkedQueryReply shared_reply;
    assert(!history::TakeMarkedReply(shared_reply));
    fail_reader=false;
    assert(history::QueueMarkedQuery("shared_retry",{uri}));
    WaitFor([&] { return history::TakeMarkedReply(shared_reply); });
    assert(shared_reply.dates.size()==1&&shared_reply.dates.front()==std::make_pair(uri,late));

    // A second client holding a write reservation must leave the recording
    // queued until the shared catalog is writable again.
    const auto shared_recording=custom_library/L"shared-writer.ogg";
    Write(shared_recording,late);
    assert(sqlite3_exec(observer,"BEGIN IMMEDIATE",nullptr,nullptr,nullptr)==SQLITE_OK);
    const auto failures_before_shared=index_write_failures.load();
    history::QueueMarkedFile(custom_library.wstring(),shared_recording.wstring());
    WaitFor([&] { return index_write_failures>failures_before_shared; },"shared catalog write deferred");
    assert(!Indexed(custom_db,"shared-writer.ogg"));
    assert(sqlite3_exec(observer,"ROLLBACK",nullptr,nullptr,nullptr)==SQLITE_OK);
    WaitFor([&] { return Indexed(custom_db,"shared-writer.ogg"); },"shared catalog write retry");
    assert(sqlite3_close(observer)==SQLITE_OK);

    publication_file=custom_library/L"racing-file.ogg";
    publication_database=custom_db;
    Write(publication_file,early);
    history::QueueMarkedFile(custom_library.native(),publication_file.native());
    WaitFor([&] { return Indexed(custom_db,"racing-file.ogg",early.c_str()); },"initial race evidence");
    for(unsigned race=0;race<3;++race) {
        // Interleave a replacement after the missing/available observation,
        // then change only the catalog to check the cached-row guard too.
        if(race==0)fs::remove(publication_file);
        else Write(publication_file,early+"\nprevious version "+std::to_string(race));
        publish_replacement_file=race<2;
        const auto failed_before=query_failures.load();
        checks_before_publication=race==0?1:2;
        assert(history::QueueMarkedQuery("racing_date",{uri}));
        history::MarkedQueryReply raced;
        WaitFor([&] { return query_failures>failed_before||history::TakeMarkedReply(raced); },"shared recording race");
        assert(!checks_before_publication&&Indexed(custom_db,"racing-file.ogg",late.c_str()));
    }

    // A known previous custom catalog wins over both older candidate locations.
    const auto legacy_custom=custom_library/L"Floggfy-marked.db";
    fs::copy_file(migrated_db,legacy_custom);
    Configure(other.wstring(),true);
    assert(Query().empty());
    Configure(custom_library.wstring(),true,storage);
    assert(Query()==late);
    Configure(other.wstring(),true);
    assert(Query().empty());
    const auto other_storage=base/L"new custom storage";
    const auto moved_db=history::MarkedCatalogPath(other_storage.native(),custom_library.native());
    Configure(custom_library.wstring(),true,other_storage);
    assert(Query()==late);
    assert(fs::exists(moved_db)&&fs::exists(custom_db)&&fs::exists(current_db)&&fs::exists(legacy_custom));

    // If the newest catalog disappears temporarily, copying a known older
    // database would silently lose Saved and frozen playlist evidence.
    Configure(other.native(),true);
    assert(Query().empty());
    auto hidden_db=moved_db;hidden_db+=L".offline";
    fs::rename(moved_db,hidden_db);
    const auto retry_storage=base/L"retry custom storage";
    const auto retry_db=history::MarkedCatalogPath(retry_storage.native(),custom_library.native());
    const auto missing_before=migration_unavailable.load();
    Configure(custom_library.native(),true,retry_storage);
    WaitFor([&] {return migration_unavailable>missing_before;},"known recent catalog unavailable");
    assert(!fs::exists(retry_db));
    fs::rename(hidden_db,moved_db);
    WaitFor([&] {return fs::exists(retry_db);},"catalog migration after source returns");
    assert(Query()==late);

    // Reopening the same configured location must also wait for its database.
    Configure(other.native(),true);
    assert(Query().empty());
    hidden_db=retry_db;hidden_db+=L".offline";
    fs::rename(retry_db,hidden_db);
    const auto selected_missing_before=migration_unavailable.load();
    Configure(custom_library.native(),true,retry_storage);
    WaitFor([&] {return migration_unavailable>selected_missing_before;},"active catalog temporarily unavailable");
    assert(!fs::exists(retry_db));
    fs::rename(hidden_db,retry_db);
    assert(Query()==late);

    // A pre-upgrade mode-1 library can be discovered without a local history marker.
    const auto music_storage_library=base/L"library with mode 1 history";
    const auto mode_one=history::MarkedCatalogPath((music_storage_library/L"Floggfy").native(),music_storage_library.native());
    fs::create_directories(mode_one.parent_path());
    fs::copy_file(migrated_db,mode_one);
    fs::copy_file(a,music_storage_library/a.filename());
    const auto mode_one_destination=history::MarkedCatalogPath(other_storage.native(),music_storage_library.native());
    Configure(music_storage_library.native(),true,other_storage);
    assert(Query()==early);
    assert(fs::exists(mode_one)&&fs::exists(mode_one_destination));

    // Multiple unknown candidates are ambiguous. Preserve every original.
    const auto ambiguous_library=base/L"library with unknown prior locations";
    fs::create_directories(ambiguous_library);
    const auto local_candidate=history::MarkedCatalogPath(test_data_root,ambiguous_library.native());
    const auto legacy_candidate=ambiguous_library/L"Floggfy-marked.db";
    fs::create_directories(local_candidate.parent_path());
    fs::copy_file(migrated_db,local_candidate);
    fs::copy_file(migrated_db,legacy_candidate);
    const auto missing_db=history::MarkedCatalogPath(other_storage.native(),ambiguous_library.native());
    const auto conflicts_before=migration_conflicts.load();
    Configure(ambiguous_library.native(),true,other_storage);
    WaitFor([&] { return migration_conflicts>conflicts_before; },"conflicting catalog sources");
    assert(!fs::exists(missing_db)&&fs::exists(local_candidate)&&fs::exists(legacy_candidate));

    // A catalog published during the SQLite backup survives intact.
    const auto race_library=base/L"competing catalog initializers";
    fs::create_directories(race_library);
    const auto race_source=history::MarkedCatalogPath(test_data_root,race_library.native());
    fs::create_directories(race_source.parent_path());
    fs::copy_file(migrated_db,race_source);
    fs::copy_file(a,race_library/a.filename());
    competing_catalog_path=history::MarkedCatalogPath(storage.native(),race_library.native());
    publish_competing_catalog=true;
    Configure(race_library.wstring(),true,storage);
    assert(Query().empty()&&!publish_competing_catalog&&fs::exists(race_source));
    assert(sqlite3_open_v2(competing_catalog_path.u8string().c_str(),&observer,SQLITE_OPEN_READONLY,nullptr)==SQLITE_OK);
    assert(sqlite3_prepare_v2(observer,"SELECT value FROM winning_catalog",-1,&evidence,nullptr)==SQLITE_OK);
    assert(sqlite3_step(evidence)==SQLITE_ROW);
    assert(std::strcmp(reinterpret_cast<const char*>(sqlite3_column_text(evidence,0)),"winner")==0);
    assert(sqlite3_finalize(evidence)==SQLITE_OK);
    assert(sqlite3_close(observer)==SQLITE_OK);

    // A custom destination copied from a legacy WAL source receives committed
    // frames while leaving the database and the live WAL family in place.
    const auto custom_wal_library=base/L"custom legacy WAL";
    fs::create_directories(custom_wal_library);
    fs::copy_file(a,custom_wal_library/a.filename());
    const auto custom_wal_source=custom_wal_library/L"Floggfy-marked.db";
    fs::copy_file(migrated_db,custom_wal_source);
    assert(sqlite3_open(custom_wal_source.u8string().c_str(),&wal_source)==SQLITE_OK);
    assert(sqlite3_exec(wal_source,"PRAGMA journal_mode=WAL; INSERT INTO migration_evidence VALUES('shared WAL evidence')",
                        nullptr,nullptr,nullptr)==SQLITE_OK);
    const auto custom_wal_db=history::MarkedCatalogPath(storage.native(),custom_wal_library.native());
    Configure(custom_wal_library.wstring(),true,storage);
    assert(Query()==early);
    assert(sqlite3_open_v2(custom_wal_db.u8string().c_str(),&observer,SQLITE_OPEN_READONLY,nullptr)==SQLITE_OK);
    assert(sqlite3_prepare_v2(observer,"SELECT value FROM migration_evidence WHERE value='shared WAL evidence'",
                              -1,&evidence,nullptr)==SQLITE_OK);
    assert(sqlite3_step(evidence)==SQLITE_ROW);
    assert(sqlite3_finalize(evidence)==SQLITE_OK);
    assert(sqlite3_close(observer)==SQLITE_OK);
    assert(fs::exists(custom_wal_source)&&fs::exists(custom_wal_source.wstring()+L"-wal"));
    assert(sqlite3_close(wal_source)==SQLITE_OK);

    // An existing foreign WAL destination remains untouched, even while its
    // writer is live. Select it on a different root to force a fresh open.
    const auto foreign_library=base/L"foreign WAL";
    fs::create_directories(foreign_library);
    const auto foreign_db=history::MarkedCatalogPath(storage.native(),foreign_library.native());
    fs::create_directories(foreign_db.parent_path());
    fs::copy_file(migrated_db,foreign_db);
    assert(sqlite3_open(foreign_db.u8string().c_str(),&wal_source)==SQLITE_OK);
    assert(sqlite3_exec(wal_source,"PRAGMA journal_mode=WAL; BEGIN IMMEDIATE",nullptr,nullptr,nullptr)==SQLITE_OK);
    const auto rejections_before=wal_rejections.load();
    Configure(foreign_library.wstring(),true,storage);
    WaitFor([&] { return wal_rejections>rejections_before; },"foreign WAL catalog rejected");
    assert(sqlite3_prepare_v2(wal_source,"PRAGMA journal_mode",-1,&evidence,nullptr)==SQLITE_OK);
    assert(sqlite3_step(evidence)==SQLITE_ROW);
    assert(std::strcmp(reinterpret_cast<const char*>(sqlite3_column_text(evidence,0)),"wal")==0);
    sqlite3_finalize(evidence);assert(sqlite3_close(wal_source)==SQLITE_OK);

    // Recover from an unavailable destination without copying or writing to a
    // fallback. The worker must retry the already queued recording.
    const auto offline_library=base/L"temporarily unavailable catalog";
    fs::create_directories(offline_library);
    const auto offline_file=offline_library/L"queued.ogg";
    Write(offline_file,early);
    const auto blocked_parent=storage/L"blocked";
    Write(blocked_parent,"obstructed");
    const auto blocked_db=history::MarkedCatalogPath(blocked_parent.native(),offline_library.native());
    const auto deferred_before_offline=deferred_playlist_updates.load();
    const auto saved_before_offline=saved_playlist_updates.load();
    Configure(offline_library.wstring(),true,blocked_parent);
    history::QueueMarkedFile(offline_library.wstring(),offline_file.wstring(),&saved_track);
    WaitFor([&] { return deferred_playlist_updates>deferred_before_offline; },"unavailable custom catalog update deferred");
    assert(!fs::exists(history::MarkedCatalogPath(test_data_root,offline_library.wstring())));
    fs::remove(blocked_parent);
    WaitFor([&] { return saved_playlist_updates>saved_before_offline; },"custom catalog recovered");
    assert(Indexed(blocked_db,"queued.ogg"));

    assert(!history::QueueMarkedQuery("invalid token", {uri}));
    assert(!history::QueueMarkedQuery("large", std::vector<std::string>(257, uri)));
    Configure(root.wstring(), false);
    assert(!history::QueueMarkedQuery("disabled", {uri}));
    assert(!history::TakeMarkedReply(reply) && !history::ToggleMarkedRebuild());
    history::StopMarkedCatalog();
    fs::remove_all(base);
}
