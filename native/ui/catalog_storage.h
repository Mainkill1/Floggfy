#pragma once

#include "../tooling/runtime_paths.h"
#include "../tooling/sqlite.h"
#include "../tooling/settings_file.h"

namespace history::catalog_storage {
namespace fs = std::filesystem;

enum class FileState { Missing, Present, Unavailable };

inline FileState Inspect(const fs::path& path) {
    const auto attributes = GetFileAttributesW(WindowsPath(path.native()).c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES)
        return win32::PathMissing(GetLastError()) ? FileState::Missing : FileState::Unavailable;
    return win32::IsFile(attributes) && !(attributes & FILE_ATTRIBUTE_REPARSE_POINT)
        ? FileState::Present : FileState::Unavailable;
}

inline bool MakeDirectory(const fs::path& directory) {
    if (directory.empty()) return false;
    const auto path = WindowsPath(directory.native());
    if (CreateDirectoryW(path.c_str(), nullptr)) return true;
    const auto error = GetLastError();
    if (win32::IsPlainDirectory(win32::DirectoryAttributes(path))) return true;
    // Try creating a child before inspecting its parent. The parent can be a
    // bare UNC share root, where GetFileAttributesW can fail.
    const auto parent = directory.parent_path();
    if (!win32::PathMissing(error) || parent == directory || !MakeDirectory(parent)) return false;
    return CreateDirectoryW(path.c_str(), nullptr) || win32::IsPlainDirectory(win32::DirectoryAttributes(path));
}

struct MigrationSources {
    fs::path first;
    bool ambiguous = false;
    bool unavailable = false;
};

// The previous successful open is stored locally, per library, so changing
// custom destinations can find the catalog even after a process restart.
inline fs::path SelectionRecord(const Settings& settings, const fs::path& root) {
    const auto local = MarkedCatalogPath(settings.data_root, root.native());
    if (local.empty()) return {};
    return local.parent_path() / L"LastCatalog.txt";
}

inline bool RememberSelection(const Settings& settings, const fs::path& root, const fs::path& selected) {
    const auto record = SelectionRecord(settings, root);
    if (record.empty()) return false;
    const auto state = Inspect(record);
    if (state == FileState::Unavailable) return false;
    const auto path = WindowsPath(record.native());
    std::wstring previous;
    bool unicode = false;
    if (state == FileState::Present) {
        if (!settings_file::Read(path, previous, unicode)) return false;
        if (previous == selected.native()) return true;
    } else if (!MakeDirectory(record.parent_path())) return false;
    return settings_file::Write(path, selected.native(), state == FileState::Missing);
}

inline MigrationSources FindSources(const Settings& settings, const fs::path& root,
                                    const fs::path& destination) {
    MigrationSources sources;
    const auto selected = LibraryIdentity(destination.native());
    const auto local = MarkedCatalogPath(settings.data_root, root.native());
    const auto record = SelectionRecord(settings, root);
    if (!record.empty()) {
        const auto state = Inspect(record);
        std::wstring previous;
        bool unicode = false;
        if (state == FileState::Unavailable ||
            (state == FileState::Present && !settings_file::Read(WindowsPath(record.native()), previous, unicode)))
            return {{}, false, true};
        if (state == FileState::Present) {
            const fs::path prior(previous);
            const auto library = prior.parent_path();
            if (!prior.is_absolute() || prior.filename() != local.filename() ||
                library.filename() != local.parent_path().filename() || library.parent_path().filename() != L"Catalogs")
                return {{}, false, true};
            if (LibraryIdentity(prior.native()) != selected && Inspect(prior) == FileState::Present)
                return {prior, false, false};
            // A missing active catalog must not be replaced by an older copy.
            return {{}, false, true};
        }
    }
    const auto with_music = MarkedCatalogPath((root / L"Floggfy").native(), root.native());
    for (const auto& candidate : {local, with_music, root / L"Floggfy-marked.db"}) {
        if (candidate.empty() || LibraryIdentity(candidate.native()) == selected) continue;
        const auto state = Inspect(candidate);
        if (state == FileState::Unavailable) sources.unavailable = true;
        if (state != FileState::Present) continue;
        if (sources.first.empty()) sources.first = candidate;
        else if (LibraryIdentity(sources.first.native()) != LibraryIdentity(candidate.native())) sources.ambiguous = true;
    }
    return sources;
}

enum class JournalMode { Rollback, Unsupported, Unavailable };

inline JournalMode CheckJournalMode(const sqlite::Connection& db) {
    // Observing a foreign WAL database must not trigger a checkpoint on close.
    if (sqlite3_db_config(db.get(), SQLITE_DBCONFIG_NO_CKPT_ON_CLOSE, 1, nullptr) != SQLITE_OK)
        return JournalMode::Unavailable;
    const auto statement = sqlite::Prepare(db, "PRAGMA journal_mode");
    if (!statement) return JournalMode::Unavailable;
    sqlite::Execution row(statement);
    if (row.Step() != SQLITE_ROW) return JournalMode::Unavailable;
    const auto mode = row.Text(0);
    return mode == "delete" || mode == "truncate" || mode == "persist"
        ? JournalMode::Rollback : JournalMode::Unsupported;
}
}
