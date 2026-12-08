#include "links.h"
#include "../tooling/runtime_paths.h"
#include "../tooling/settings_file.h"
#include "../tooling/sqlite.h"
#include "../tooling/text_encoding.h"
#include "../tooling/windows_file_read.h"
#include "../tooling/windows_file_write.h"
#include <shlobj.h>
#include <map>
#include <memory>
#include <stdexcept>

namespace reorganizer {
namespace {
namespace fs=std::filesystem;
using history::WindowsPath;
struct PathLess {
    bool operator()(const fs::path& a,const fs::path& b) const {return _wcsicmp(a.c_str(),b.c_str())<0;}
};
using Paths=std::map<fs::path,fs::path,PathLess>;
struct Stamp {uint64_t bytes,written;};
using Stamps=std::map<fs::path,Stamp,PathLess>;
fs::path Normal(fs::path path) {return path.lexically_normal();}
void Require(bool ok) {if(!ok)throw std::runtime_error("could not repair library links");}
bool Equal(const fs::path& a,const fs::path& b) {return !PathLess{}(a,b)&&!PathLess{}(b,a);}
bool Within(const fs::path& root,const fs::path& path) {
    const auto relative=path.lexically_relative(root);
    return !relative.empty()&&!relative.has_root_path()&&*relative.begin()!=L"..";
}
bool FileExists(const fs::path& path) {
    const auto attributes=GetFileAttributesW(WindowsPath(path.native()).c_str());
    if(attributes==INVALID_FILE_ATTRIBUTES){Require(win32::PathMissing(GetLastError()));return false;}
    Require(win32::IsFile(attributes)&&!(attributes&FILE_ATTRIBUTE_REPARSE_POINT));return true;
}
fs::path DefaultLibrary() {
    PWSTR music=nullptr;Require(SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Music,0,nullptr,&music)));
    const fs::path path=music;CoTaskMemFree(music);return path/L"Spotify";
}
fs::path CatalogPath(const fs::path& root) {
    const auto identity=history::LibraryIdentity(root.native());Require(!identity.empty());
    wchar_t executable[32768]{},appdata[32768]{};
    Require(GetModuleFileNameW(nullptr,executable,32768)!=0);
    std::vector<fs::path> files{fs::path(executable).parent_path()/L"SpotifyHistory.ini"};
    const auto length=GetEnvironmentVariableW(L"APPDATA",appdata,32768);
    if(length&&length<32768)files.emplace_back(fs::path(appdata)/L"Spotify"/L"SpotifyHistory.ini");
    for(const auto& ini:files) {
        if(!FileExists(ini))continue;
        history::settings_file::Snapshot file(WindowsPath(ini.native()));Require(file.readable);
        const auto location=history::settings_file::Find(file.text,L"Save Location");
        if(location.duplicate)continue;
        std::wstring value(location.value);
        if(value.size()>=2&&value.front()==L'"'&&value.back()==L'"')value=value.substr(1,value.size()-2);
        const auto count=ExpandEnvironmentStringsW(value.c_str(),nullptr,0);Require(count&&count<=32768);
        std::wstring expanded(count,L'\0');Require(ExpandEnvironmentStringsW(value.c_str(),expanded.data(),count)==count);
        expanded.pop_back();
        const auto library=value.empty()?DefaultLibrary():fs::path(expanded);
        if(history::LibraryIdentity(library.native())!=identity)continue;
        history::Settings settings;settings.root=root.native();settings.data_root=history::RuntimeDataRoot(ini.native());
        const auto mode=history::settings_file::Find(file.text,L"FloggfyDataLocation",L"[Storage]");
        Require(!mode.duplicate);
        if(mode.present){Require(mode.value==L"0"||mode.value==L"1"||mode.value==L"2");settings.floggfy_data_location=unsigned(mode.value[0]-L'0');}
        const auto directory=history::settings_file::Find(file.text,L"FloggfyLogDir",L"[Storage]");
        if(directory.present) {
            Require(!directory.duplicate&&directory.value.size()>=2&&directory.value.front()==L'"'&&directory.value.back()==L'"');
            settings.floggfy_log_dir=directory.value.substr(1,directory.value.size()-2);
        }
        const auto selected=history::CatalogDatabasePath(settings,root.native());Require(!selected.empty());
        if(FileExists(selected))return selected;
    }
    const auto with_music=history::MarkedCatalogPath((root/L"Floggfy").native(),root.native());
    if(FileExists(with_music))return with_music;
    const auto legacy=root/L"Floggfy-marked.db";
    return FileExists(legacy)?legacy:fs::path{};
}
class PlaylistWrite {
    fs::path path_,temporary_,previous_;
    win32::Handle old_;
    history::StagingFile staged_;
    bool displaced_=false,published_=false,accepted_=false;
public:
    explicit PlaylistWrite(const fs::path& path):path_(path),
        temporary_(history::UniqueSibling(path.native(),L".reorganizer-")),previous_(temporary_.native()+L".previous"),
        old_(CreateFileW(WindowsPath(path.native()).c_str(),GENERIC_READ|DELETE,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr)) {}
    ~PlaylistWrite() {
        if(accepted_)return;
        try {
            if(published_&&!staged_.Retract(temporary_.native()))return;
            if(displaced_)history::RenameWithoutReplacing(old_.value,path_.native());
        }catch(...){}
    }
    bool Prepare(const Paths& changes) {
        BY_HANDLE_FILE_INFORMATION info{};LARGE_INTEGER size{};
        Require(old_.value!=INVALID_HANDLE_VALUE&&GetFileInformationByHandle(old_.value,&info)&&
            !(info.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT))&&
            GetFileSizeEx(old_.value,&size)&&size.QuadPart>=0&&size.QuadPart<=8*1024*1024);
        std::vector<uint8_t> bytes;Require(win32::ReadFileBytes(old_.value,size_t(size.QuadPart),bytes));
        const std::string input(bytes.begin(),bytes.end());
        Require(text_encoding::ValidUtf8(input,text_encoding::Ascii::NoNull));
        std::string output;size_t offset=0;
        while(offset<input.size()) {
            const auto newline=input.find('\n',offset);
            const auto end=newline==input.npos?input.size():newline;
            const auto value_end=end>offset&&input[end-1]=='\r'?end-1:end;
            const auto value=input.substr(offset,value_end-offset);
            auto replacement=value;
            if(!value.empty()&&value.front()!='#') {
                const auto old=Normal(path_.parent_path()/fs::u8path(value));
                const auto found=changes.find(old);
                if(found!=changes.end())replacement=found->second.lexically_relative(path_.parent_path()).u8string();
            }
            output+=replacement;output.append(input,value_end,end-value_end);
            if(newline!=input.npos)output+='\n';
            offset=newline==input.npos?input.size():newline+1;
        }
        if(input==output)return false;
        Require(staged_.WriteNew(temporary_.native(),output.data(),output.size(),FILE_ATTRIBUTE_TEMPORARY));return true;
    }
    void Publish() {
        Require(history::RenameWithoutReplacing(old_.value,previous_.native()));displaced_=true;
        Require(staged_.Publish(path_.native()));published_=true;
    }
    void Accept() {accepted_=true;win32::DeleteOnClose(old_.value);}
};
bool HasTable(const sqlite::Connection& db,const char* table) {
    auto select=sqlite::Prepare(db,"SELECT 1 FROM sqlite_master WHERE type='table' AND name=?");Require(bool(select));
    sqlite::Execution row(select);Require(row.BindText(1,table));const auto status=row.Step();
    Require(status==SQLITE_ROW||status==SQLITE_DONE);return status==SQLITE_ROW;
}
void UpdateCatalog(const sqlite::Connection& db,const fs::path& root,const Paths& changes,const Stamps& stamps) {
    if(HasTable(db,"marked_files")) {
        struct Row {std::string old,path,uri,date;uint64_t bytes,written;};std::vector<Row> rows;
        auto select=sqlite::Prepare(db,"SELECT path,uri,saved_utc FROM marked_files");Require(bool(select));
        {sqlite::Execution query(select);int status;
            while((status=query.Step())==SQLITE_ROW) {
                const auto source=Normal(root/fs::u8path(query.Text(0)));const auto change=changes.find(source);
                if(change==changes.end())continue;
                const auto& info=stamps.at(change->second);
                rows.push_back({query.Text(0),change->second.lexically_relative(root).u8string(),query.Text(1),query.Text(2),
                    info.bytes,info.written});
            }
            Require(status==SQLITE_DONE);
        }
        auto erase=sqlite::Prepare(db,"DELETE FROM marked_files WHERE path=?");
        auto insert=sqlite::Prepare(db,"INSERT INTO marked_files(path,uri,saved_utc,bytes,write_time) VALUES(?,?,?,?,?) "
            "ON CONFLICT(path) DO UPDATE SET saved_utc=CASE WHEN marked_files.uri=excluded.uri THEN marked_files.saved_utc ELSE excluded.saved_utc END,"
            "uri=excluded.uri,bytes=excluded.bytes,write_time=excluded.write_time");Require(bool(erase)&&bool(insert));
        for(const auto& value:rows){sqlite::Execution row(erase);Require(row.BindText(1,value.old)&&row.Step()==SQLITE_DONE);}
        for(const auto& value:rows){sqlite::Execution row(insert);Require(row.BindText(1,value.path)&&row.BindText(2,value.uri)&&
            row.BindText(3,value.date)&&row.BindInteger(4,value.bytes)&&row.BindInteger(5,value.written)&&row.Step()==SQLITE_DONE);}
    }
    for(const char* table:{"playlist_entries","playlist_export_entries"}) {
        if(!HasTable(db,table))continue;
        const auto sql=std::string("UPDATE ")+table+" SET local_path=? WHERE local_path=? COLLATE NOCASE";
        auto update=sqlite::Prepare(db,sql.c_str());Require(bool(update));
        for(const auto& change:changes){sqlite::Execution row(update);Require(row.BindText(1,change.second.u8string())&&
            row.BindText(2,change.first.u8string())&&row.Step()==SQLITE_DONE);}
    }
    if(HasTable(db,"playlist_details")&&HasTable(db,"playlist_entries"))
        Require(sqlite3_exec(db.get(),"UPDATE playlist_details SET local=(SELECT count(*) FROM playlist_entries WHERE playlist_uri=playlist_details.uri AND local_path<>'')",nullptr,nullptr,nullptr)==SQLITE_OK);
}
}
bool RepairLinks(const fs::path& library,const std::vector<PathChange>& moved,std::wstring& error) {
    error.clear();sqlite::Connection db;bool transaction=false;
    std::vector<std::unique_ptr<PlaylistWrite>> playlists;
    try {
        const auto root=Normal(library);Paths changes;
        for(const auto& change:moved) {
            const auto from=Normal(change.from),to=Normal(change.to);
            Require(from.is_absolute()&&to.is_absolute()&&Within(root,from)&&Within(root,to));
            if(!Equal(from,to))changes[from]=to;
        }
        for(auto& change:changes) {
            for(size_t count=0;;++count) {
                Require(count<=changes.size());const auto next=changes.find(change.second);
                if(next==changes.end())break;
                change.second=next->second;
            }
        }
        if(changes.empty())return true;
        Stamps stamps;
        for(const auto& change:changes)if(!stamps.count(change.second)) {
            WIN32_FILE_ATTRIBUTE_DATA info{};
            Require(GetFileAttributesExW(WindowsPath(change.second.native()).c_str(),GetFileExInfoStandard,&info)&&
                !(info.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)));
            stamps.emplace(change.second,Stamp{(uint64_t(info.nFileSizeHigh)<<32)|info.nFileSizeLow,
                (uint64_t(info.ftLastWriteTime.dwHighDateTime)<<32)|info.ftLastWriteTime.dwLowDateTime});
        }
        const auto directory=root/L"PlayLists";
        const auto attributes=win32::DirectoryAttributes(WindowsPath(directory.native()));
        if(attributes!=INVALID_FILE_ATTRIBUTES) {
            Require(win32::IsPlainDirectory(attributes));
            for(const auto& entry:fs::directory_iterator(directory))if(_wcsicmp(entry.path().extension().c_str(),L".m3u8")==0) {
                auto write=std::make_unique<PlaylistWrite>(entry.path());
                if(write->Prepare(changes))playlists.push_back(std::move(write));
            }
        }else Require(win32::PathMissing(GetLastError()));
        const auto catalog=CatalogPath(root);
        if(!catalog.empty()) {
            db=sqlite::Open(catalog.u8string(),SQLITE_OPEN_READWRITE,"win32-longpath");Require(bool(db));
            Require(sqlite3_busy_timeout(db.get(),2000)==SQLITE_OK&&sqlite3_exec(db.get(),"BEGIN IMMEDIATE",nullptr,nullptr,nullptr)==SQLITE_OK);
            transaction=true;UpdateCatalog(db,root,changes,stamps);
        }
        for(auto& write:playlists)write->Publish();
        if(transaction){Require(sqlite3_exec(db.get(),"COMMIT",nullptr,nullptr,nullptr)==SQLITE_OK);transaction=false;}
        for(auto& write:playlists)write->Accept();
        return true;
    }catch(...) {
        if(transaction)sqlite3_exec(db.get(),"ROLLBACK",nullptr,nullptr,nullptr);
        error=L"Could not repair playlist or Saved database paths. Close Spotify and any playlist editor, then retry. Displaced originals remain in .previous files if restoration was blocked.";
        return false;
    }
}
}
