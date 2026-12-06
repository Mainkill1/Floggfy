#pragma once
#include <string>
#include <string_view>
namespace history {
struct Settings;
// RAM-only request/console boundaries; all filesystem work is dispatched.
bool BeginPlaylistExport(const Settings&);
bool BeginPlaylistRebuild(const Settings&);
std::wstring PlaylistExportPollScript();
void ConsumePlaylistExportMessage(std::wstring_view) noexcept;
}
