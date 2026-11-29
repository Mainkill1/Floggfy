#pragma once
#include <windows.h>

namespace updates {
// Configure the requested state before Spotify.dll is available.
bool Initialize(bool enabled);
// Discover and permanently attach pass-through-capable hooks to Spotify.dll.
// The enabled state suppresses both update functions and redirects the mapped
// update URL; disabling calls through and restores the URL.
bool Attach(HMODULE spotify);
bool SetBlocked(bool blocked);
bool Blocked();
bool Available();
DWORD LastError();
}
