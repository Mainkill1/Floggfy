#pragma once
#include "playlist_export.h"
#include "../tooling/sqlite.h"
#include <filesystem>
#include <unordered_map>

namespace history {
struct PlaylistStoredEntry {std::string uri;bool unavailable=false;};
enum class PlaylistStoreMode { Snapshot, LegacyImport };
// Worker-owned persistence alongside the Saved index. No audio or M3U8 writes.
class PlaylistDatabase {
    sqlite::Connection db_;
    bool transaction_=false;
public:
    ~PlaylistDatabase();
    bool Open(const std::filesystem::path& root);
    bool Exec(const char* sql);
    bool Begin();
    bool Commit();
    bool Lookup(const std::filesystem::path& root,const std::unordered_set<std::string>& wanted,
                std::unordered_map<std::string,std::filesystem::path>& found,PlaylistExportPermit permit,void* context);
    bool Read(const std::string& uri,PlaylistDetails& detail,bool validate_saved=true,bool* missing=nullptr);
    bool HasMembership(const std::string& media_uri,bool& present);
    bool SavedPlaylistsContaining(const std::string& media_uri,std::vector<std::string>& playlists);
    bool ReadEntries(const std::string& uri,std::vector<PlaylistStoredEntry>& entries);
    // Update current cached membership even when no M3U8 has been exported.
    // Caller owns the transaction and validates the arriving recording.
    bool UpdateLiveTrackPath(const std::string& media_uri,const std::filesystem::path& audio_path);
    bool UpdateTrackPath(const std::string& playlist_uri,const std::string& media_uri,
                         const std::filesystem::path& audio_path);
    // Live details/counts always follow the latest snapshot; replacing frozen
    // export membership/order requires the path from an explicit extraction.
    // Legacy imports preserve any existing live snapshot and attach export data only.
    bool Store(const PlaylistSnapshot& snapshot,const std::vector<std::filesystem::path>& paths,
               const std::wstring& saved_path={},const std::string& date={},
               PlaylistStoreMode mode=PlaylistStoreMode::Snapshot);
    bool RefreshCounts(const std::filesystem::path& root,PlaylistExportPermit permit,void* context);
};
}
