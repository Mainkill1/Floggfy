#pragma once
#include "playlist_export.h"
#include "../tooling/sqlite.h"
#include <filesystem>
#include <unordered_map>

namespace history {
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
    bool Read(const std::string& uri,PlaylistDetails& detail);
    bool Store(const PlaylistSnapshot& snapshot,const std::vector<std::filesystem::path>& paths,
               const std::wstring& saved_path={},const std::string& date={});
    bool RefreshCounts(const std::filesystem::path& root,PlaylistExportPermit permit,void* context);
};
}
