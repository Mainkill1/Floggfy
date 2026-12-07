#pragma once
#include "windows_handle.h"
#include "windows_path.h"
#include <cstdint>
#include <cstring>
#include <vector>
#include <cstddef>

namespace win32 {
inline bool DeleteOnClose(HANDLE file) noexcept {
    FILE_DISPOSITION_INFO disposition{TRUE};
    return SetFileInformationByHandle(file, FileDispositionInfo, &disposition, sizeof(disposition)) != 0;
}
}

namespace history {
inline bool WriteAllBytes(HANDLE file,const void* bytes,std::size_t size) {
    auto data=static_cast<const char*>(bytes);
    while(size) {
        const DWORD chunk=size>MAXDWORD?MAXDWORD:static_cast<DWORD>(size);
        DWORD written=0;
        if(!WriteFile(file,data,chunk,&written,nullptr)||!written)return false;
        data+=written;
        size-=written;
    }
    return true;
}

// Rename the object verified by the caller. An occupied destination must survive.
inline bool RenameWithoutReplacing(HANDLE file, const std::wstring& destination) {
    const auto path = WindowsPath(destination);
    const auto bytes = offsetof(FILE_RENAME_INFO, FileName) + (path.size() + 1) * sizeof(wchar_t);
    std::vector<std::uint8_t> buffer(bytes, 0);
    auto* info = reinterpret_cast<FILE_RENAME_INFO*>(buffer.data());
    info->FileNameLength = static_cast<DWORD>(path.size() * sizeof(wchar_t));
    std::memcpy(info->FileName, path.data(), info->FileNameLength);
    return SetFileInformationByHandle(file, FileRenameInfo, info, static_cast<DWORD>(bytes)) != 0;
}

inline std::wstring UniqueSibling(const std::wstring& path,const wchar_t* label) {
    static volatile LONG sequence=0;
    return path+label+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(InterlockedIncrement(&sequence));
}

class StagingFile {
    win32::Handle file_;
    bool published_=false;
public:
    StagingFile()=default;
    StagingFile(const StagingFile&)=delete;
    StagingFile& operator=(const StagingFile&)=delete;
    ~StagingFile() {
        if(file_.value!=INVALID_HANDLE_VALUE && !published_)
            win32::DeleteOnClose(file_.value);
    }
    bool WriteNew(const std::wstring& path,const void* bytes,size_t size,DWORD attributes=FILE_ATTRIBUTE_NORMAL) {
        if(!bytes || !size || size>MAXDWORD)return false;
        file_.value=CreateFileW(WindowsPath(path).c_str(),GENERIC_WRITE|DELETE,0,nullptr,
                                CREATE_NEW,attributes,nullptr);
        return file_.value!=INVALID_HANDLE_VALUE && WriteAllBytes(file_.value,bytes,size) && FlushFileBuffers(file_.value);
    }
    bool Publish(const std::wstring& path) {
        published_=RenameWithoutReplacing(file_.value,path);
        return published_;
    }
    // Withdraw this exact publication before rolling back its associated data.
    bool Retract(const std::wstring& temporary) {
        if(!published_||!RenameWithoutReplacing(file_.value,temporary))return false;
        published_=false;
        return true;
    }
};
}
