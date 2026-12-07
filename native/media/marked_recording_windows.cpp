#define WIN32_LEAN_AND_MEAN
#include "../tooling/windows_handle.h"
#include <windows.h>
#include "marked_recording.h"
#include "../tooling/history_settings.h"
#include "metadata_update_windows.h"

namespace history {
namespace {
MarkedReadStatus OpenFailure(DWORD error) {
    switch(error) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
    case ERROR_INVALID_NAME:
    case ERROR_BAD_PATHNAME:
    case ERROR_DIRECTORY:
        return MarkedReadStatus::Invalid;
    default:
        return MarkedReadStatus::Unavailable;
    }
}
}
MarkedReadStatus ReadMarkedRecordingStatus(const std::wstring& path,MarkedRecording& out,std::string& error) {
    out={};
    error="cannot open recording metadata";
    SetLastError(ERROR_SUCCESS);
    const win32::Handle file{CreateFileW(WindowsPath(path).c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_DELETE,
                                  nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_BACKUP_SEMANTICS,nullptr)};
    const auto open_error=GetLastError();
    if(file.value==INVALID_HANDLE_VALUE)return OpenFailure(open_error);
    SetLastError(ERROR_SUCCESS);
    const auto type=GetFileType(file.value);
    const auto type_error=GetLastError();
    if(type!=FILE_TYPE_DISK)
        return type==FILE_TYPE_UNKNOWN && type_error!=ERROR_SUCCESS?
            OpenFailure(type_error):MarkedReadStatus::Invalid;
    BY_HANDLE_FILE_INFORMATION info{};
    SetLastError(ERROR_SUCCESS);
    const bool have_info=GetFileInformationByHandle(file.value,&info)!=FALSE;
    const auto info_error=GetLastError();
    if(!have_info)return OpenFailure(info_error);
    if(info.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT))return MarkedReadStatus::Invalid;
    const auto size=uint64_t(info.nFileSizeHigh)<<32|info.nFileSizeLow;
    const auto status=ReadMarkedRecordingStatus(size,[&](uint64_t at,void* dest,size_t bytes){
        LARGE_INTEGER pos{};
        pos.QuadPart=static_cast<LONGLONG>(at);
        DWORD read=0;
        return SetFilePointerEx(file.value,pos,nullptr,FILE_BEGIN) &&
               ReadFile(file.value,dest,DWORD(bytes),&read,nullptr) && read==bytes;
    },out,error);
    if(status!=MarkedReadStatus::Read)return status;
    out.write_time=uint64_t(info.ftLastWriteTime.dwHighDateTime)<<32|info.ftLastWriteTime.dwLowDateTime;
    return MarkedReadStatus::Read;
}
bool ReadMarkedRecording(const std::wstring& path,MarkedRecording& out,std::string& error) {
    return ReadMarkedRecordingStatus(path,out,error)==MarkedReadStatus::Read;
}
bool BackfillMarkedDate(const std::wstring& path,unsigned expected_generation) {
    const auto settings=GetSettings();
    if(settings.generation!=expected_generation || !settings.downloads ||
       !settings.metadata || !settings.update_existing_metadata || !settings.marked_when_downloaded)return false;
    MarkedRecording marked;
    std::string error;
    if(!ReadMarkedRecording(path,marked,error) || !marked.complete || !marked.owned ||
       marked.uri.empty() || !marked.saved_utc.empty())return false;
    Catalog catalog;
    catalog.spotify_uri=marked.uri;
    return UpdateRecordingMetadata(path,{},catalog,expected_generation)==FileMetadataUpdate::Updated;
}
}
