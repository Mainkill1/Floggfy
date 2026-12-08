#include "../../native/reorganizer/links.h"
#include "../../native/tooling/runtime_paths.h"
#include "../../native/tooling/settings_file.h"
#include "../../native/tooling/sqlite.h"
#include <cassert>
#include <fstream>
#include <iostream>
namespace fs=std::filesystem;
static void Write(const fs::path& path,const std::string& text) {
    fs::create_directories(path.parent_path());std::ofstream out(path,std::ios::binary);out<<text;assert(out.good());
}
static std::string Read(const fs::path& path){std::ifstream in(path,std::ios::binary);return {std::istreambuf_iterator<char>(in),{}};}
static void Sql(sqlite3* db,const std::string& sql){assert(sqlite3_exec(db,sql.c_str(),nullptr,nullptr,nullptr)==SQLITE_OK);}
int wmain(int argc,wchar_t** argv) {
    assert(argc==3);const fs::path root=argv[1];fs::create_directories(root);const unsigned mode=unsigned(std::stoul(argv[2]));const auto custom=root.parent_path()/L"custom catalog";
    wchar_t exe[32768]{};assert(GetModuleFileNameW(nullptr,exe,32768));
    const auto ini=fs::path(exe).parent_path()/L"SpotifyHistory.ini";
    auto configured=root.native()+L"\\";
    if(mode==1)std::replace(configured.begin(),configured.end(),L'\\',L'/');
    if(mode==2) {
        assert(SetEnvironmentVariableW(L"FLOGGFY_REORGANIZER_TEST_LIBRARY",root.c_str()));
        configured=L"\\\\?\\%FLOGGFY_REORGANIZER_TEST_LIBRARY%\\";
    }
    assert(history::settings_file::Write(ini.native(),L"[To Disk]\r\nSave Location=\""+configured+L"\"\r\n[Storage]\r\nFloggfyDataLocation="+std::to_wstring(mode)+L"\r\nFloggfyLogDir=\""+custom.native()+L"\"\r\n",true));
    const auto first=root/L"first.ogg",second=root/L"second.flac",winner=root/L"Music"/L"Artists"/L"音楽"/L"Album"/L"Title.flac";
    Write(winner,"new recording");
    const auto playlist=root/L"PlayLists"/L"Mix.m3u8";
    const std::string original="#EXTM3U\r\n#FLOGGFY-PLAYLIST:spotify:playlist:AAAAAAAAAAAAAAAAAAAAAA\r\n#saved date preserved\r\n#FLOGGFY-URI:spotify:track:AAAAAAAAAAAAAAAAAAAAAA\r\n#EXTINF:20,Artist - Title\r\n..\\first.ogg\r\n..\\second.flac\r\n";
    Write(playlist,original);
    history::Settings settings;settings.data_root=history::RuntimeDataRoot(ini.native());settings.floggfy_data_location=mode;settings.floggfy_log_dir=custom.native();
    const auto catalog=history::CatalogDatabasePath(settings,root.native());fs::create_directories(catalog.parent_path());
    Write(catalog,"invalid database fixture");std::wstring noop_error;assert(reorganizer::RepairLinks(root,{},noop_error)&&noop_error.empty());assert(DeleteFileW(catalog.c_str()));
    auto db=sqlite::Open(catalog.u8string(),SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE,"win32-longpath");assert(db);
    Sql(db.get(),"CREATE TABLE marked_files(path TEXT PRIMARY KEY COLLATE NOCASE,uri TEXT,saved_utc TEXT,bytes INTEGER,write_time INTEGER);"
        "INSERT INTO marked_files VALUES('first.ogg','song','2020-01-01T00:00:00Z',1,1),('second.flac','song','2021-01-01T00:00:00Z',1,1);"
        "CREATE TABLE playlist_entries(playlist_uri TEXT,position INTEGER,media_uri TEXT,local_path TEXT);"
        "CREATE TABLE playlist_export_entries(playlist_uri TEXT,position INTEGER,media_uri TEXT,local_path TEXT);"
        "CREATE TABLE playlist_details(uri TEXT,local INTEGER);INSERT INTO playlist_details VALUES('playlist',0);");
    for(const char* table:{"playlist_entries","playlist_export_entries"}) {
        auto insert=sqlite::Prepare(db,(std::string("INSERT INTO ")+table+" VALUES('playlist',0,'song',?)").c_str());assert(insert);
        sqlite::Execution row(insert);assert(row.BindText(1,first.u8string())&&row.Step()==SQLITE_DONE);
    }
    const std::vector<reorganizer::PathChange> changes{{first,second},{second,winner}};
    // A second connection permits writes but blocks commit. The old M3U8 and
    // catalog must both survive after the staged playlist was published.
    auto reader=sqlite::Open(catalog.u8string(),SQLITE_OPEN_READWRITE,"win32-longpath");assert(reader);
    Sql(reader.get(),"BEGIN;SELECT * FROM marked_files");std::wstring error;
    assert(!reorganizer::RepairLinks(root,changes,error));assert(!error.empty()&&Read(playlist)==original);
    Sql(reader.get(),"ROLLBACK");
    assert(reorganizer::RepairLinks(root,changes,error)&&error.empty());
    const auto updated=Read(playlist);
    const auto relative=winner.lexically_relative(playlist.parent_path()).u8string();
    assert(updated==original.substr(0,original.find("..\\first"))+relative+"\r\n"+relative+"\r\n");
    auto query=sqlite::Prepare(db,"SELECT path,uri,saved_utc,bytes FROM marked_files");assert(query);
    {sqlite::Execution row(query);assert(row.Step()==SQLITE_ROW&&row.Text(0)==winner.lexically_relative(root).u8string()&&row.Text(1)=="song"&&row.Text(2)=="2020-01-01T00:00:00Z"&&row.Integer(3)==13&&row.Step()==SQLITE_DONE);}
    auto local=sqlite::Prepare(db,"SELECT local_path FROM playlist_entries UNION ALL SELECT local_path FROM playlist_export_entries");assert(local);
    {sqlite::Execution row(local);assert(row.Step()==SQLITE_ROW&&row.Text(0)==winner.u8string());assert(row.Step()==SQLITE_ROW&&row.Text(0)==winner.u8string()&&row.Step()==SQLITE_DONE);}
    Sql(db.get(),"DROP TABLE playlist_details;DROP TABLE playlist_entries;DROP TABLE playlist_export_entries");
    const auto final_path=winner.parent_path()/L"Moved again.flac";fs::rename(winner,final_path);
    assert(reorganizer::RepairLinks(root,{{winner,final_path}},error)&&error.empty());
    {auto check=sqlite::Prepare(db,"SELECT path FROM marked_files");assert(check);sqlite::Execution row(check);assert(row.Step()==SQLITE_ROW&&row.Text(0)==final_path.lexically_relative(root).u8string());}
    std::wcout<<L"PASS: Unicode playlist repair, transitive collapse, Saved timestamps, DB paths and commit rollback\n";
    return 0;
}
