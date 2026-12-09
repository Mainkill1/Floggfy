#pragma once
#include <filesystem>
#include <string>
#include <optional>
#include <vector>

namespace reorganizer {
struct PathChange { std::filesystem::path from,to; std::optional<std::string> uri={}; bool require_identity=false; };
// Repair existing playlists and the configured Saved catalog after file moves.
// Missing catalogs are left absent. Failures leave original playlists recoverable.
// Changes map original paths directly to their final locations. Optional recording
// identities protect older journals. A journal ID makes retries idempotent.
bool RepairLinks(const std::filesystem::path& root,const std::vector<PathChange>& changes,std::wstring& error,
    const std::string& journal_id={});
}
