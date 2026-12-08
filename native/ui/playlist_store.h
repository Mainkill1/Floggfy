#pragma once
#include "playlist_export.h"
#include "../tooling/sqlite.h"
#include <filesystem>
#include <unordered_map>

namespace history {
struct PlaylistStoredEntry {std::string uri;bool unavailable=false;};
enum class PlaylistStoreMode { Snapshot, LegacyImport, ClientView };
enum class PlaylistReadResult { Found, Missing, Error };
enum class PlaylistWriteResult { Started, Changed, Error };
// Worker-owned persistence alongside the Saved index. No audio or M3U8 writes.
class PlaylistDatabase {
    sqlite::Connection db_;
    bool transaction_=false;
    bool shared_storage_=false;
    bool Rollback();
public:
    ~PlaylistDatabase();
    bool Open(const std::filesystem::path& root);
    bool Exec(const char* sql);
    bool Begin();
    // Sample the same connection around a detached read/verification pass.
    bool DataVersion(sqlite3_int64& version);
    PlaylistWriteResult Begin(sqlite3_int64 version);
    bool Commit();
    bool Lookup(const std::filesystem::path& root,const std::unordered_set<std::string>& wanted,
                std::unordered_map<std::string,std::filesystem::path>& found,PlaylistExportPermit permit,void* context);
    PlaylistReadResult Read(const std::string& uri,PlaylistDetails& detail,bool validate_saved=true);
    // Current-client statistics share the existing tables without changing
    // another client's observations or the real URI's frozen export order.
    PlaylistReadResult ReadObservation(const std::string& uri,PlaylistDetails& detail);
    bool StoreObservation(const PlaylistSnapshot&,const std::vector<std::filesystem::path>& paths);
    bool HasMembership(const std::string& media_uri,bool& present);
    bool SavedPlaylistsContaining(const std::string& media_uri,std::vector<std::string>& playlists);
    bool ReadEntries(const std::string& uri,std::vector<PlaylistStoredEntry>& entries);
    // Update current cached membership even when no M3U8 has been exported.
    // Caller owns the transaction and validates the arriving recording.
    bool UpdateLiveTrackPath(const std::string& media_uri,const std::filesystem::path& audio_path);
    bool UpdateTrackPath(const std::string& playlist_uri,const std::string& media_uri,
                         const std::filesystem::path& audio_path);
    // Passive observations refresh local playlists. Shared catalogs can seed
    // membership and refresh matching paths, and require explicit extraction
    // to replace conflicting membership.
    // Legacy imports attach export data and preserve a complete live snapshot.
    bool Store(const PlaylistSnapshot& snapshot,const std::vector<std::filesystem::path>& paths,
               const std::wstring& saved_path={},const std::string& date={},
               PlaylistStoreMode mode=PlaylistStoreMode::Snapshot);
    bool RefreshCounts(const std::filesystem::path& root,PlaylistExportPermit permit,void* context);
};
}
