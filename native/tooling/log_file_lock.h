#pragma once
#include "windows_last_error.h"

namespace win32 {
// Serialize log updates on the underlying file, including across SMB clients.
// The range begins at offset zero and covers the capped logs and future appends.
class LockedLogFile {
public:
    explicit LockedLogFile(const wchar_t* path, DWORD wait_ms) noexcept {
        const auto started = GetTickCount64();
        for (;;) {
            if (file_ == INVALID_HANDLE_VALUE) {
                file_ = CreateFileW(path, GENERIC_READ | GENERIC_WRITE,
                    FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            }
            if (file_ != INVALID_HANDLE_VALUE &&
                LockFileEx(file_, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, MAXDWORD, 0, &range_)) {
                locked_ = true;
                return;
            }
            const auto error = GetLastError();
            busy_ = error == ERROR_SHARING_VIOLATION || error == ERROR_LOCK_VIOLATION;
            if (!busy_ || GetTickCount64() - started >= wait_ms) {
                SetLastError(error);
                return;
            }
            Sleep(5);
        }
    }

    ~LockedLogFile() {
        LastError error;
        if (locked_) UnlockFileEx(file_, 0, MAXDWORD, 0, &range_);
        if (file_ != INVALID_HANDLE_VALUE) CloseHandle(file_);
    }

    LockedLogFile(const LockedLogFile&) = delete;
    LockedLogFile& operator=(const LockedLogFile&) = delete;

    explicit operator bool() const noexcept { return locked_; }
    HANDLE get() const noexcept { return file_; }
    bool busy() const noexcept { return !locked_ && busy_; }

private:
    HANDLE file_ = INVALID_HANDLE_VALUE;
    OVERLAPPED range_{};
    bool locked_ = false, busy_ = false;
};
}
