#define WIN32_LEAN_AND_MEAN
#include "marked_catalog_migration.h"
#include "../tooling/async_log.h"
#include "../tooling/sqlite.h"
#include "../tooling/windows_file_write.h"
#include "../tooling/windows_handle.h"

namespace history {
namespace fs = std::filesystem;

// Run only on the catalog worker. SQLite backup includes committed WAL state;
// publishing the completed snapshot never replaces an existing destination.
bool MigrateLegacyCatalog(const fs::path& root,const fs::path& destination) {
    const auto target=GetFileAttributesW(WindowsPath(destination.native()).c_str());
    if(target!=INVALID_FILE_ATTRIBUTES)
        return win32::IsFile(target)&&!(target&FILE_ATTRIBUTE_REPARSE_POINT);
    if(!win32::PathMissing(GetLastError()))return false;
    const auto source=root/L"Floggfy-marked.db";
    const auto attributes=GetFileAttributesW(WindowsPath(source.wstring()).c_str());
    if(attributes==INVALID_FILE_ATTRIBUTES)return win32::PathMissing(GetLastError());
    if(attributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT))return false;
    auto staging=destination;
    staging+=L".migration-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64());
    {
        win32::Handle reserve{CreateFileW(WindowsPath(staging.wstring()).c_str(),GENERIC_WRITE,0,nullptr,
                                         CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr)};
        if(reserve.value==INVALID_HANDLE_VALUE)return false;
    }
    bool copied=false;
    {
        auto old=sqlite::Open(source.u8string(),SQLITE_OPEN_READONLY|SQLITE_OPEN_NOMUTEX,"win32-longpath");
        auto next=sqlite::Open(staging.u8string(),SQLITE_OPEN_READWRITE|SQLITE_OPEN_NOMUTEX,"win32-longpath");
        if(old&&next) {
            sqlite3_busy_timeout(old.get(),100);
            if(auto* backup=sqlite3_backup_init(next.get(),"main",old.get(),"main")) {
                const int status=sqlite3_backup_step(backup,-1);
                const int finished=sqlite3_backup_finish(backup);
                copied=status==SQLITE_DONE&&finished==SQLITE_OK;
            }
        }
    }
    if(!copied||!MoveFileExW(WindowsPath(staging.wstring()).c_str(),WindowsPath(destination.wstring()).c_str(),
                            MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(WindowsPath(staging.wstring()).c_str());
        LogEvent(LogKind::Warning, "marked-catalog", "legacy catalog migration could not complete; original catalog retained");
        return false;
    }
    // Do not split a journal/WAL family or rename a database another process has
    // open. Failure to archive is safe: the completed new snapshot is authoritative.
    bool sidecars=false;
    for(const auto* suffix:{L"-journal",L"-wal",L"-shm"}) {
        const auto attr=GetFileAttributesW(WindowsPath(source.wstring()+suffix).c_str());
        if(attr!=INVALID_FILE_ATTRIBUTES||!win32::PathMissing(GetLastError()))sidecars=true;
    }
    bool archived=false;
    if(!sidecars) {
        win32::Handle exclusive{CreateFileW(WindowsPath(source.wstring()).c_str(),GENERIC_READ|DELETE,0,
                                           nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr)};
        if(exclusive.value!=INVALID_HANDLE_VALUE)
            archived=RenameWithoutReplacing(exclusive.value,(destination.parent_path()/L"Legacy-marked.db").wstring());
    }
    if(!archived)LogEvent(LogKind::Warning, "marked-catalog", "legacy catalog copied; original evidence retained because it could not be safely archived");
    return true;
}

} // namespace history
