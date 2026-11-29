#pragma once

#include <windows.h>

namespace updates {
// One-time migration from Floggfy's retired Update-folder blocker. Only the
// exact deny ACE previously written by Floggfy is removed.
bool RemoveLegacyUpdateAcl(const wchar_t* spotify_directory,DWORD* error=nullptr) noexcept;
bool MigrateLegacyUpdateAcl(DWORD* error=nullptr) noexcept;
}
