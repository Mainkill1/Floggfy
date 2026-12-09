#include "links.h"
#include "../tooling/runtime_paths.h"
#include "../tooling/settings_file.h"
#include "../tooling/sqlite.h"
#include "../tooling/text_encoding.h"
#include "../tooling/windows_file_read.h"
#include "../tooling/windows_file_write.h"
#include "../media/spotify_uri.h"
#include <shlobj.h>
#include <map>
#include <algorithm>
#include <memory>
#include <stdexcept>

namespace reorganizer {
#ifdef FLOGGFY_REORGANIZER_TEST
void TestPhase(const wchar_t* phase,const std::filesystem::path& path);
#endif
namespace {
namespace fs=std::filesystem;
using history::WindowsPath;
struct PathLess {
    bool operator()(const fs::path& a,const fs::path& b) const {return _wcsicmp(a.c_str(),b.c_str())<0;}
};
using Paths=std::map<fs::path,fs::path,PathLess>;
struct Stamp {uint64_t bytes,written;};
using Stamps=std::map<fs::path,Stamp,PathLess>;
using Uris=std::map<fs::path,std::pair<std::string,bool>,PathLess>;
void CheckUri(const Uris& identities,const fs::path& source,const std::string& expected) {
    const auto actual=identities.find(source);
    if(actual==identities.end())return;
    if(actual->second.second&&(!history::ValidSpotifyMediaUri(expected)||actual->second.first!=expected))
        throw std::runtime_error("legacy recording identity is unverifiable; manual recovery needed");
    if(history::ValidSpotifyMediaUri(expected)&&actual->second.first!=expected)
        throw std::runtime_error("recording identity disagrees with a saved reference");
}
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
    std::string journal_id_;
    win32::Handle old_;
    history::StagingFile staged_;
    bool displaced_=false,published_=false,accepted_=false;
public:
    explicit PlaylistWrite(const fs::path& path,const std::string& journal_id):path_(path),
        temporary_(journal_id.empty()?fs::path(history::UniqueSibling(path.native(),L".reorganizer-")):
            fs::path(path.native()+L".reorganizer-"+fs::u8path(journal_id).native()+L".pending")),
        previous_(journal_id.empty()?fs::path(temporary_.native()+L".previous"):
            fs::path(path.native()+L".reorganizer-"+fs::u8path(journal_id).native()+L".previous")),journal_id_(journal_id),
        old_(CreateFileW(WindowsPath(path.native()).c_str(),GENERIC_READ|DELETE,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr)) {}
    ~PlaylistWrite() {
        if(accepted_)return;
        try {
            if(published_&&!staged_.Retract(temporary_.native()))return;
            if(displaced_)history::RenameWithoutReplacing(old_.value,path_.native());
        }catch(...){}
    }
    bool Prepare(const Paths& changes,const Uris& identities) {
        BY_HANDLE_FILE_INFORMATION info{};LARGE_INTEGER size{};
        Require(old_.value!=INVALID_HANDLE_VALUE&&GetFileInformationByHandle(old_.value,&info)&&
            !(info.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT))&&
            GetFileSizeEx(old_.value,&size)&&size.QuadPart>=0&&size.QuadPart<=8*1024*1024);
        std::vector<uint8_t> bytes;Require(win32::ReadFileBytes(old_.value,size_t(size.QuadPart),bytes));
        const std::string input(bytes.begin(),bytes.end());
        Require(text_encoding::ValidUtf8(input,text_encoding::Ascii::NoNull));
        std::string output,uri;size_t offset=0;bool changed=false;
        const std::string marker="#FLOGGFY-REORGANIZER:";
        while(offset<input.size()) {
            const auto newline=input.find('\n',offset);
            const auto end=newline==input.npos?input.size():newline;
            const auto value_end=end>offset&&input[end-1]=='\r'?end-1:end;
            const auto value=input.substr(offset,value_end-offset);
            if(!journal_id_.empty()&&value==marker+journal_id_)return false;
            if(!journal_id_.empty()&&value.rfind(marker,0)==0){offset=newline==input.npos?input.size():newline+1;continue;}
            if(value.rfind("#FLOGGFY-URI:",0)==0)uri=value.substr(13);
            auto replacement=value;
            if(!value.empty()&&value.front()!='#') {
                const auto old=Normal(path_.parent_path()/fs::u8path(value));
                const auto found=changes.find(old);
                if(found!=changes.end()) {
                    CheckUri(identities,old,uri);
                    replacement=found->second.lexically_relative(path_.parent_path()).u8string();
                }
                uri.clear();
                changed|=replacement!=value;
            }
            output+=replacement;output.append(input,value_end,end-value_end);
            if(newline!=input.npos)output+='\n';
            offset=newline==input.npos?input.size():newline+1;
        }
        if(!changed)return false;
        if(!journal_id_.empty()) {
            const auto first_line=output.find('\n');
            const auto at=output.rfind("#EXTM3U",0)==0&&first_line!=output.npos?first_line+1:0;
            output.insert(at,marker+journal_id_+(input.find("\r\n")!=input.npos?"\r\n":"\n"));
        }
        Require(staged_.WriteNew(temporary_.native(),output.data(),output.size(),FILE_ATTRIBUTE_TEMPORARY));return true;
    }
    void Publish() {
        Require(history::RenameWithoutReplacing(old_.value,previous_.native()));displaced_=true;
#ifdef FLOGGFY_REORGANIZER_TEST
        TestPhase(L"playlist displaced",path_);
#endif
        Require(staged_.Publish(path_.native()));published_=true;
#ifdef FLOGGFY_REORGANIZER_TEST
        TestPhase(L"playlist published",path_);
#endif
    }
    void Accept() {accepted_=true;win32::DeleteOnClose(old_.value);}
};
bool HasTable(const sqlite::Connection& db,const char* table) {
    auto select=sqlite::Prepare(db,"SELECT 1 FROM sqlite_master WHERE type='table' AND name=?");Require(bool(select));
    sqlite::Execution row(select);Require(row.BindText(1,table));const auto status=row.Step();
    Require(status==SQLITE_ROW||status==SQLITE_DONE);return status==SQLITE_ROW;
}
void UpdateCatalog(const sqlite::Connection& db,const fs::path& root,const Paths& changes,const Stamps& stamps,const Uris& identities) {
    if(HasTable(db,"marked_files")) {
        struct Row {std::string old,path,uri,date;uint64_t bytes,written;};std::vector<Row> rows;
        auto select=sqlite::Prepare(db,"SELECT path,uri,saved_utc FROM marked_files");Require(bool(select));
        {sqlite::Execution query(select);int status;
            while((status=query.Step())==SQLITE_ROW) {
                const auto source=Normal(root/fs::u8path(query.Text(0)));const auto change=changes.find(source);
                if(change==changes.end())continue;
                CheckUri(identities,source,query.Text(1));
                const auto& info=stamps.at(change->second);
                rows.push_back({query.Text(0),change->second.lexically_relative(root).u8string(),query.Text(1),query.Text(2),
                    info.bytes,info.written});
            }
            Require(status==SQLITE_DONE);
        }
        // Insert an existing canonical row first so aliases keep its Saved date.
        std::stable_partition(rows.begin(),rows.end(),[&](const Row& row){return Equal(root/fs::u8path(row.old),root/fs::u8path(row.path));});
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
        std::vector<std::pair<int64_t,std::string>> rows;
        auto select=sqlite::Prepare(db,(std::string("SELECT rowid,local_path,media_uri FROM ")+table).c_str());Require(bool(select));
        {sqlite::Execution row(select);int status;
            while((status=row.Step())==SQLITE_ROW) {
                const auto change=changes.find(Normal(fs::u8path(row.Text(1))));
                if(change!=changes.end()) {
                    CheckUri(identities,change->first,row.Text(2));
                    rows.emplace_back(row.Integer(0),change->second.u8string());
                }
            }
            Require(status==SQLITE_DONE);
        }
        auto update=sqlite::Prepare(db,(std::string("UPDATE ")+table+" SET local_path=? WHERE rowid=?").c_str());Require(bool(update));
        for(const auto& value:rows){sqlite::Execution row(update);Require(row.BindText(1,value.second)&&
            row.BindInteger(2,value.first)&&row.Step()==SQLITE_DONE);}
    }
    if(HasTable(db,"playlist_details")&&HasTable(db,"playlist_entries"))
        Require(sqlite3_exec(db.get(),"UPDATE playlist_details SET local=(SELECT count(*) FROM playlist_entries WHERE playlist_uri=playlist_details.uri AND local_path<>'')",nullptr,nullptr,nullptr)==SQLITE_OK);
}
}
bool RepairLinks(const fs::path& library,const std::vector<PathChange>& moved,std::wstring& error,const std::string& journal_id) {
    error.clear();sqlite::Connection db;bool transaction=false;
    std::vector<std::unique_ptr<PlaylistWrite>> playlists;
    try {
        const auto root=Normal(library);Paths changes;Uris identities;
        for(const auto& move:moved) {
            const auto from=Normal(move.from),to=Normal(move.to);
            Require(from.is_absolute()&&to.is_absolute()&&Within(root,from)&&Within(root,to));
            changes[from]=to;if(move.uri)identities[from]={*move.uri,move.require_identity};
        }
        const auto directory=root/L"PlayLists";
        const auto attributes=win32::DirectoryAttributes(WindowsPath(directory.native()));
        const auto suffix=L".reorganizer-"+fs::u8path(journal_id).native()+L".previous";
        std::vector<fs::path> backups,pending;
        if(attributes!=INVALID_FILE_ATTRIBUTES) {
            Require(win32::IsPlainDirectory(attributes));
            if(!journal_id.empty())for(const auto& entry:fs::directory_iterator(directory)) {
                const auto name=entry.path().native();
                const auto staging_suffix=L".reorganizer-"+fs::u8path(journal_id).native()+L".pending";
                if(name.size()>staging_suffix.size()&&name.compare(name.size()-staging_suffix.size(),staging_suffix.size(),staging_suffix)==0) {
                    pending.push_back(entry.path());continue;
                }
                if(name.size()<=suffix.size()||name.compare(name.size()-suffix.size(),suffix.size(),suffix))continue;
                const fs::path original=name.substr(0,name.size()-suffix.size());
                Require(_wcsicmp(original.extension().c_str(),L".m3u8")==0);
                backups.push_back(entry.path());
                if(!FileExists(original)) {
                    win32::Handle backup{CreateFileW(WindowsPath(name).c_str(),GENERIC_READ|DELETE,FILE_SHARE_READ,
                        nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr)};
                    Require(backup.value!=INVALID_HANDLE_VALUE&&history::RenameWithoutReplacing(backup.value,original.native()));
                }
            }
        }else Require(win32::PathMissing(GetLastError()));
        for(const auto& path:pending) {
            const auto name=path.native();const auto end=name.rfind(L".reorganizer-");
            Require(FileExists(fs::path(name.substr(0,end)))&&FileExists(path)&&DeleteFileW(WindowsPath(name).c_str()));
        }
        if(changes.empty())return true;
        Stamps stamps;std::vector<std::unique_ptr<win32::Handle>> held;
        for(const auto& change:changes)if(!stamps.count(change.second)) {
            auto file=std::make_unique<win32::Handle>(CreateFileW(WindowsPath(change.second.native()).c_str(),GENERIC_READ,
                FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
            BY_HANDLE_FILE_INFORMATION info{};
            Require(file->value!=INVALID_HANDLE_VALUE&&GetFileInformationByHandle(file->value,&info)&&
                !(info.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)));
            stamps.emplace(change.second,Stamp{(uint64_t(info.nFileSizeHigh)<<32)|info.nFileSizeLow,
                (uint64_t(info.ftLastWriteTime.dwHighDateTime)<<32)|info.ftLastWriteTime.dwLowDateTime});
            held.push_back(std::move(file));
        }
        if(attributes!=INVALID_FILE_ATTRIBUTES) {
            for(const auto& entry:fs::directory_iterator(directory))if(_wcsicmp(entry.path().extension().c_str(),L".m3u8")==0) {
                auto write=std::make_unique<PlaylistWrite>(entry.path(),journal_id);
                if(write->Prepare(changes,identities))playlists.push_back(std::move(write));
            }
        }
        const auto catalog=CatalogPath(root);
        if(!catalog.empty()) {
            db=sqlite::Open(catalog.u8string(),SQLITE_OPEN_READWRITE,"win32-longpath");Require(bool(db));
            Require(sqlite3_busy_timeout(db.get(),2000)==SQLITE_OK&&sqlite3_exec(db.get(),"BEGIN IMMEDIATE",nullptr,nullptr,nullptr)==SQLITE_OK);
            transaction=true;bool applied=false;
            if(!journal_id.empty()) {
                Require(sqlite3_exec(db.get(),"CREATE TABLE IF NOT EXISTS reorganizer_repair(singleton INTEGER PRIMARY KEY CHECK(singleton=1),job TEXT NOT NULL)",nullptr,nullptr,nullptr)==SQLITE_OK);
                auto select=sqlite::Prepare(db,"SELECT job FROM reorganizer_repair WHERE singleton=1");Require(bool(select));
                sqlite::Execution row(select);const auto status=row.Step();Require(status==SQLITE_ROW||status==SQLITE_DONE);
                applied=status==SQLITE_ROW&&row.Text(0)==journal_id;
            }
            if(!applied)UpdateCatalog(db,root,changes,stamps,identities);
            if(!journal_id.empty()) {
                auto update=sqlite::Prepare(db,"INSERT OR REPLACE INTO reorganizer_repair VALUES(1,?)");Require(bool(update));
                sqlite::Execution row(update);Require(row.BindText(1,journal_id)&&row.Step()==SQLITE_DONE);
            }
        }
        for(auto& write:playlists)write->Publish();
        if(transaction){Require(sqlite3_exec(db.get(),"COMMIT",nullptr,nullptr,nullptr)==SQLITE_OK);transaction=false;}
#ifdef FLOGGFY_REORGANIZER_TEST
        TestPhase(L"catalog committed",root);
#endif
        for(auto& write:playlists)write->Accept();
        playlists.clear();
        // Already-published files were skipped by their job comment; retire their
        // old backups only after this attempt's database transaction commits.
        for(const auto& backup:backups)if(FileExists(backup))Require(DeleteFileW(WindowsPath(backup.native()).c_str())!=0);
        return true;
    }catch(const std::exception& failure) {
        if(transaction)sqlite3_exec(db.get(),"ROLLBACK",nullptr,nullptr,nullptr);
        if(std::string(failure.what()).find("legacy recording identity")!=std::string::npos) {
            error=L"Legacy repair identity could not be verified. Manual recovery is needed; the repair journal and original references were retained.";return false;
        }
        error=L"Could not repair playlist or Saved database paths. Close Spotify and any playlist editor, then retry. Displaced originals remain in .previous files if restoration was blocked.";
        return false;
    }
}
}
