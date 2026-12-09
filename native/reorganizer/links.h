#pragma once
#include <filesystem>
#include <string>
#include <vector>

namespace reorganizer {
struct PathChange { std::filesystem::path from,to; };
// Repair existing playlists and the configured Saved catalog after file moves.
// Missing catalogs are left absent. Failures leave original playlists recoverable.
// Changes are ordered completed operations. A journal ID makes retries idempotent.
bool RepairLinks(const std::filesystem::path& root,const std::vector<PathChange>& changes,std::wstring& error,
    const std::string& journal_id={});
}
