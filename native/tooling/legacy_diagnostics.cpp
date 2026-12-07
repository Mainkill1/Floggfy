#define WIN32_LEAN_AND_MEAN
#include "legacy_diagnostics.h"
#include "async_log.h"
#include "windows_handle.h"
#include "windows_path.h"
#include <algorithm>
#include <filesystem>
#include <memory>
#include <string_view>
#include <vector>

namespace history {
namespace {
bool DumpTimestamp(std::wstring_view name) {
    constexpr std::wstring_view shape=L"0000-00-00_00-00-00.000Z";
    if(name.size()!=shape.size())return false;
    for(size_t i=0;i<shape.size();++i) {
        const bool matches=shape[i]==L'0' ? name[i]>=L'0'&&name[i]<=L'9' : name[i]==shape[i];
        if(!matches)return false;
    }
    return true;
}
bool DumpArtifact(const std::filesystem::path& path) {
    const auto extension=path.extension();
    if(extension!=L".bin"&&extension!=L".jsonl")return false;
    const auto stem=path.stem().wstring();
    constexpr size_t stamp_length=24;
    if(stem.size()<=stamp_length||!DumpTimestamp(std::wstring_view(stem).substr(0,stamp_length)))return false;
    auto suffix=std::wstring_view(stem).substr(stamp_length);
    if(suffix.substr(0,8)==L"-stream-")suffix.remove_prefix(8);
    else if(suffix.substr(0,9)==L"-capture-")suffix.remove_prefix(9);
    else return false;
    return !suffix.empty()&&std::all_of(suffix.begin(),suffix.end(),[](wchar_t c){return c>=L'0'&&c<=L'9';});
}
bool DumpSession(const std::filesystem::path& path) {
    if(!DumpTimestamp(path.filename().wstring()))return false;
    const win32::Handle journal{CreateFileW(WindowsPath((path/L"session.jsonl").wstring()).c_str(),GENERIC_READ,
        FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr)};
    BY_HANDLE_FILE_INFORMATION info{};
    if(journal.value==INVALID_HANDLE_VALUE||!GetFileInformationByHandle(journal.value,&info)||
       (info.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)))return false;
    char header[512];DWORD size=0;
    if(!ReadFile(journal.value,header,sizeof(header),&size,nullptr))return false;
    constexpr std::string_view prefix="{\"kind\":\"session_start\",\"utc_ms\":";
    std::string_view line(header,size);
    const auto newline=line.find('\n');
    if(newline==line.npos||line.substr(0,prefix.size())!=prefix)return false;
    line=line.substr(prefix.size(),newline-prefix.size());
    const auto comma=line.find(',');
    constexpr std::string_view schema=",\"schema\":1,";
    if(comma==0||comma==line.npos||line.substr(comma,schema.size())!=schema||
       !std::all_of(line.begin(),line.begin()+comma,[](char c){return c>='0'&&c<='9';}))return false;

    std::error_code error;
    for(std::filesystem::directory_iterator it(WindowsPath(path.wstring()),error),end;!error&&it!=end;it.increment(error)) {
        const auto& file=it->path();
        const auto attributes=GetFileAttributesW(file.c_str());
        if(!win32::IsFile(attributes)||(attributes&FILE_ATTRIBUTE_REPARSE_POINT))return false;
        if(file.filename()!=L"session.jsonl"&&!DumpArtifact(file))return false;
    }
    return !error;
}
bool MigrateDumpSessions(const std::filesystem::path& source, const std::filesystem::path& destination) {
    const auto attributes=GetFileAttributesW(WindowsPath(source.wstring()).c_str());
    if(attributes==INVALID_FILE_ATTRIBUTES)return win32::PathMissing(GetLastError());
    if(!(attributes&FILE_ATTRIBUTE_DIRECTORY)||(attributes&FILE_ATTRIBUTE_REPARSE_POINT))return false;

    std::error_code error;
    // Collect before moving: renaming entries during enumeration may skip sessions.
    std::vector<std::filesystem::path> sessions;
    for(std::filesystem::directory_iterator it(WindowsPath(source.wstring()),error),end;!error&&it!=end;it.increment(error)) {
        const auto path=it->path();
        const auto flags=GetFileAttributesW(path.c_str());
        if(flags!=INVALID_FILE_ATTRIBUTES&&(flags&FILE_ATTRIBUTE_DIRECTORY)&&!(flags&FILE_ATTRIBUTE_REPARSE_POINT)&&
           DumpTimestamp(path.filename().wstring()))sessions.push_back(path);
    }
    if(error)return false;
    bool destination_ready=false;
    bool complete=true;
    for(const auto& session:sessions) {
        const auto flags=GetFileAttributesW(session.c_str());
        if(flags==INVALID_FILE_ATTRIBUTES||!(flags&FILE_ATTRIBUTE_DIRECTORY)||
           (flags&FILE_ATTRIBUTE_REPARSE_POINT)||!DumpSession(session))continue;
        if(!destination_ready) {
            if(!EnsureDirectory(destination.wstring()))return false;
            const auto target=GetFileAttributesW(WindowsPath(destination.wstring()).c_str());
            if(target==INVALID_FILE_ATTRIBUTES||(target&FILE_ATTRIBUTE_REPARSE_POINT))return false;
            destination_ready=true;
        }
        // Move each verified session as a unit. A collision or different volume
        // leaves the source intact and the shared DumpStreams folder stays put.
        if(!MoveFileExW(session.c_str(),WindowsPath((destination/session.filename()).wstring()).c_str(),
                        MOVEFILE_WRITE_THROUGH))complete=false;
    }
    return complete;
}
}

// Run on the post-startup worker. Only known log files and verified dump
// sessions are relocated. Unrelated files and directories stay in the library.
bool MigrateLegacyDiagnostics(const std::wstring& library_root,const std::wstring& data_root,
                             const std::wstring& log_directory) {
    if(library_root.empty()||data_root.empty())return false;
    std::error_code error;
    std::filesystem::create_directories(data_root,error);
    if(error)return false;
    const auto logs=log_directory.empty()?data_root:log_directory;
    std::filesystem::create_directories(logs,error);
    if(error)return false;
    bool complete=true;
    for(const auto* name:{L"Floggfy.log",L"Floggfy-diagnostics.log",L"Floggfy-networking.log",
                         L"Floggfy-hook-diagnostics.log",L"Floggfy-telemetry.log"}) {
        const auto source=std::filesystem::path(library_root)/name;
        const auto destination=std::filesystem::path(logs)/name;
        if(source==destination)continue;
        const auto attributes=GetFileAttributesW(WindowsPath(source.wstring()).c_str());
        if(attributes==INVALID_FILE_ATTRIBUTES){if(!win32::PathMissing(GetLastError()))complete=false;continue;}
        if(attributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)) {
            complete=false;
            continue;
        }
        if(!MoveFileExW(WindowsPath(source.wstring()).c_str(),WindowsPath(destination.wstring()).c_str(),
                        MOVEFILE_COPY_ALLOWED|MOVEFILE_WRITE_THROUGH))complete=false;
    }
    const auto dumps=std::filesystem::path(library_root)/L"DumpStreams";
    const auto destination=std::filesystem::path(data_root)/L"DumpStreams";
    if(dumps!=destination&&!MigrateDumpSessions(dumps,destination))complete=false;
    return complete;
}

struct LegacyDiagnosticsJob {
    std::wstring root, destination,logs;
};
static DWORD WINAPI RunLegacyDiagnosticsMigration(void* context) {
    const std::unique_ptr<LegacyDiagnosticsJob> job(static_cast<LegacyDiagnosticsJob*>(context));
    try {
        if(!MigrateLegacyDiagnostics(job->root,job->destination,job->logs))
            LogEvent(LogKind::Warning,"warning","some legacy diagnostics could not be relocated; original files retained in Save Location");
    }catch(...) {/* Migration is best effort and must not interrupt Spotify. */}
    return 0;
}
void StartLegacyDiagnosticsMigration(const std::wstring& root,const std::wstring& destination,
                                    const std::wstring& logs) noexcept {
    if(root.empty()||destination.empty())return;
    try {
        auto job=std::make_unique<LegacyDiagnosticsJob>();
        job->root=root;
        job->destination=destination;
        job->logs=logs;
        if(const auto thread=CreateThread(nullptr,0,RunLegacyDiagnosticsMigration,job.get(),0,nullptr)) {
            job.release();
            CloseHandle(thread);
        }
    }catch(...) {/* Leave the original files for a later startup. */}
}
} // namespace history
