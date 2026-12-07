#pragma once

#include <windows.h>
#include <string>

namespace updates {
// The state directory holds durable ownership intent for the parent delete-child
// guard. Keep it outside Spotify\Update; retain it until protection is disabled.
// Existing child ACLs keep their explicit entries and inheritance protection.
bool SetUpdateFolderProtection(const std::wstring& spotify_directory,
    const std::wstring& state_directory,bool enabled,DWORD* error=nullptr) noexcept;
bool ConfigureUpdateFolderProtection(const std::wstring& state_directory,
    bool enabled,DWORD* error=nullptr) noexcept;
}
