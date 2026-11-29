#pragma once

#include <windows.h>

namespace updates {

// Install the executable's loader import gate before application entry.
// Configuration and update-hook attachment happen later, outside loader lock.
bool InstallSpotifyDllPreload(HMODULE owner) noexcept;

// Publish the strict startup preference. A Spotify.dll load that reached the
// gate first remains stopped until this call. Required failures terminate the
// process before the loader wrapper returns to Spotify.
void ConfigureSpotifyDllPreload(bool required) noexcept;

bool SpotifyDllPreloadInstalled() noexcept;
// The executable mapping passed through the loader gate. Holding a reference
// before this can accidentally keep an inspection mapping loaded.
bool SpotifyDllExecutableLoadComplete() noexcept;

} // namespace updates

