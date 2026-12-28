#pragma once

#include <windows.h>

namespace updates {

// Install the executable's loader import gate before application entry.
// Configuration and update-hook attachment happen later, outside loader lock.
bool InstallSpotifyDllPreload(HMODULE owner) noexcept;

// Publish the strict startup preference. A Spotify.dll load that reached the
// gate first remains stopped until this call. Required failures follow the
// StartupProtection policy: stop by default, or report missing coverage and
// return to Spotify when the user explicitly selects bypass.
void ConfigureSpotifyDllPreload(bool required) noexcept;
// Release only an unconfigured gate after an explicitly bypassed bootstrap
// failure. Existing configured protection and active hooks remain unchanged.
void BypassPendingSpotifyDllPreload() noexcept;

bool SpotifyDllPreloadInstalled() noexcept;
// The executable mapping passed through the loader gate. Holding a reference
// before this can accidentally keep an inspection mapping loaded.
bool SpotifyDllExecutableLoadComplete() noexcept;

} // namespace updates

