#pragma once
#include <string>
#include <string_view>
#include "playlist_export.h"
namespace history {
struct Settings;
// RAM-only request/console boundaries; all filesystem work is dispatched.
bool BeginPlaylistExport(const Settings&);
bool BeginPlaylistRebuild(const Settings&);
// Menu callbacks copy this view only; SQLite and filesystem work stay on workers.
bool ReadPlayingPlaylistDetails(PlaylistDetails&);
void InvalidatePlaylistDetails();
std::wstring PlaylistExportPollScript();
void ConsumePlaylistExportMessage(std::wstring_view) noexcept;
}
