#pragma once
#include <filesystem>

namespace history {
// Called by the catalog worker before opening the new database.
bool MigrateLegacyCatalog(const std::filesystem::path& root, const std::filesystem::path& destination);
} // namespace history
