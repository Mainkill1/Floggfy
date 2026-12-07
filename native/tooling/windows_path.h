#pragma once
#include "windows_handle.h"
#include <string>

namespace win32 {
inline bool PathMissing(DWORD error) noexcept {
    return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
}

inline bool IsFile(DWORD attributes) noexcept {
    return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}
inline bool IsPlainDirectory(DWORD attributes) noexcept {
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) &&
        !(attributes & FILE_ATTRIBUTE_REPARSE_POINT);
}

inline DWORD DirectoryAttributes(const std::wstring& native_path) noexcept {
    const auto attributes = GetFileAttributesW(native_path.c_str());
    if (attributes != INVALID_FILE_ATTRIBUTES || GetLastError() != ERROR_BAD_NETPATH) return attributes;
    // Windows can refuse attribute queries on a share root that still opens as a directory.
    {
        const Handle directory{CreateFileW(native_path.c_str(), FILE_READ_ATTRIBUTES,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
            FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr)};
        BY_HANDLE_FILE_INFORMATION info{};
        if (directory.value != INVALID_HANDLE_VALUE && GetFileInformationByHandle(directory.value, &info) &&
            IsPlainDirectory(info.dwFileAttributes)) return info.dwFileAttributes;
    }
    // Preserve the failure so the caller will not treat an inaccessible share as missing.
    SetLastError(ERROR_BAD_NETPATH);
    return INVALID_FILE_ATTRIBUTES;
}
}

namespace history {
inline std::wstring WindowsPath(const std::wstring& p) {
    if(p.rfind(L"\\\\?\\",0)==0) return p;
    if(p.rfind(L"\\\\",0)==0) return L"\\\\?\\UNC\\"+p.substr(2);
    if(p.size()>2 && p[1]==L':') return L"\\\\?\\"+p;
    return p;
}
inline bool IsPlainDirectoryPath(const std::wstring& path) {
    return win32::IsPlainDirectory(win32::DirectoryAttributes(WindowsPath(path)));
}
inline bool EnsureDirectory(const std::wstring& path) {
    if(path.empty()) return false;
    const auto native_path=WindowsPath(path);
    DWORD attributes=win32::DirectoryAttributes(native_path);
    if(attributes==INVALID_FILE_ATTRIBUTES) {
        // A bare UNC share may not expose attributes even when creating its
        // children works. Try the child before recursively inspecting parents.
        if(CreateDirectoryW(native_path.c_str(),nullptr)) return true;
        const auto error=GetLastError();
        if(error!=ERROR_ALREADY_EXISTS&&!win32::PathMissing(error))return false;
        const auto slash=path.find_last_of(L"\\/");
        if(error!=ERROR_ALREADY_EXISTS) {
            if(slash!=std::wstring::npos && slash>2 && !EnsureDirectory(path.substr(0,slash))) return false;
            if(CreateDirectoryW(native_path.c_str(),nullptr)) return true;
            if(GetLastError()!=ERROR_ALREADY_EXISTS) return false;
        }
        attributes=win32::DirectoryAttributes(native_path);
    }
    return attributes!=INVALID_FILE_ATTRIBUTES && (attributes&FILE_ATTRIBUTE_DIRECTORY)!=0;
}
}
