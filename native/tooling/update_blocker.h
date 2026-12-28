#pragma once
#include <windows.h>
#include "startup_failure.h"

namespace updates {
// Configure the requested state before Spotify.dll is available.
bool Initialize(bool enabled);
// Discover and permanently attach pass-through-capable hooks to Spotify.dll.
// The enabled state suppresses both update functions and redirects the mapped
// update URL; disabling calls through and restores the URL.
bool Attach(HMODULE spotify);
// The intercepted Windows loader call has returned, so code and unwind data
// are stable even if Spotify retains lazy import tokens for later resolution.
bool AttachAfterLoaderReturn(HMODULE spotify);
bool SetBlocked(bool blocked);
bool Blocked();
bool Available();
DWORD LastError();
// Static labels only; safe to retain after a failed attachment and its rollback.
using Failure=startup::Failure;
Failure LastFailure();
}
