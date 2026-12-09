#include "../../native/reorganizer/library.h"
#include "../../native/media/existing_quality.h"
#include "../../native/media/flac_history_core.h"
#include "../../native/media/aac_stream.h"
#include "../../native/media/mp3_stream.h"
#include "../spac_fixture.h"
#include "../recording_fixture.h"
#include "../artwork_fixture.h"
#include "../../native/tooling/sqlite.h"
#include <windows.h>
#include <algorithm>
#include <cassert>
#include <fstream>
#include <iomanip>
#include <iostream>

namespace fs=std::filesystem;
using namespace history;
static Tags Identity(char id,const char* isrc="TEST1") {
    Tags tags;
    tags.fields={{"TITLE","Track"},{"ARTIST","Artist"},{"ALBUMARTIST","Artist"},{"ALBUM","Album"},
        {"SPOTIFY_URI","spotify:track:"+std::string(22,id)},{"ISRC",isrc},
        {"HISTORY_COMPLETE_STREAM","1"},{"HISTORY_MEDIA_DURATION","1.0"},
        {"HISTORY_CAPTURE","native compressed FLAC input"}};
    return tags;
}
static void Write(const fs::path& path,const std::vector<uint8_t>& bytes) {
    fs::create_directories(path.parent_path());std::ofstream file(path,std::ios::binary);
    file.write(reinterpret_cast<const char*>(bytes.data()),std::streamsize(bytes.size()));assert(file.good());
}
static void Flac(const fs::path& path,char id,unsigned bits=16,const char* isrc="TEST1",bool custom=false,const char* title="Track") {
    auto tags=Identity(id,isrc);if(custom)tags.fields.emplace_back("CUSTOM_NOTE","keep this");
    for(auto& field:tags.fields)if(field.first=="TITLE")field.second=title;
    std::vector<uint8_t> bytes;std::string error;
    assert(TagFlac(recording_fixture::fixture(44100,bits),tags,bytes,error));Write(path,bytes);
}
static void Ogg(const fs::path& path,char id,unsigned bitrate) {
    auto header=recording_fixture::identification();
    for(unsigned i=0;i<4;++i)header[20+i]=uint8_t(bitrate>>(8*i));
    const auto source=recording_fixture::ogg_headers(header,recording_fixture::setup());
    auto tags=Identity(id);for(auto& field:tags.fields)if(field.first=="HISTORY_CAPTURE")field.second="native compressed Ogg pages";
    std::vector<uint8_t> bytes;std::string error;assert(TagOgg(source,tags,bytes,error));Write(path,bytes);
}
static fs::path Home(const fs::path& root,const wchar_t* extension=L".flac") {
    return root/L"Music"/L"Artists"/L"Artist"/L"Album"/(std::wstring(L"Track")+extension);
}
static size_t Count(const fs::path& root,const wchar_t* extension) {
    size_t count=0;for(const auto& entry:fs::recursive_directory_iterator(root))if(entry.is_regular_file()&&entry.path().extension()==extension)++count;
    return count;
}
static reorganizer::Result Run(const fs::path& root,bool preview=false) {
    reorganizer::Options options;options.root=root;options.preview=preview;
    reorganizer::Result result;std::wstring error;
    if(!reorganizer::Run(options,result,error)){std::wcerr<<error<<L'\n';assert(false);}
    return result;
}
static std::string ReadText(const fs::path& path) {
    std::ifstream file(path,std::ios::binary);assert(file.good());return {std::istreambuf_iterator<char>(file),{}};
}
static std::string ReadPlaylist(const fs::path& path) {
    auto text=ReadText(path);text.erase(std::remove(text.begin(),text.end(),'\r'),text.end());return text;
}
static std::wstring interrupt_phase;
static fs::path probe_target;
static unsigned lock_probes=0,metadata_acks=0;
namespace history {
void PublicationTestPhase(const wchar_t* phase,const std::wstring&) {
    if(interrupt_phase==phase)ExitProcess(77);
}
}
namespace reorganizer {
void TestPhase(const wchar_t* phase,const fs::path&) {
    if(!probe_target.empty()&&(std::wstring(phase)==L"playlist published"||std::wstring(phase)==L"catalog committed")) {
        const auto file=CreateFileW(probe_target.c_str(),GENERIC_WRITE|DELETE,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
            nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
        assert(file==INVALID_HANDLE_VALUE&&GetLastError()==ERROR_SHARING_VIOLATION);++lock_probes;
    }
    if(std::wstring(phase)==L"metadata acknowledged"&&++metadata_acks==2&&interrupt_phase==L"second metadata acknowledged")ExitProcess(77);
    if(interrupt_phase==phase)ExitProcess(77);
}
}
static void InterruptRepair(const fs::path& root,const wchar_t* phase) {
    wchar_t executable[32768]{};assert(GetModuleFileNameW(nullptr,executable,32768));
    std::wstring command=L"\""+std::wstring(executable)+L"\" \""+root.native()+L"\" --interrupt \""+phase+L"\"";
    STARTUPINFOW startup{};startup.cb=sizeof(startup);PROCESS_INFORMATION process{};
    assert(CreateProcessW(nullptr,command.data(),nullptr,nullptr,FALSE,0,nullptr,nullptr,&startup,&process));
    assert(WaitForSingleObject(process.hProcess,10000)==WAIT_OBJECT_0);
    DWORD status=0;assert(GetExitCodeProcess(process.hProcess,&status)&&status==77);
    CloseHandle(process.hThread);CloseHandle(process.hProcess);
}
static void ReviewCase(const fs::path& base,const std::wstring& name) {
    const auto root=base/name;
    if(name==L"unowned metadata") {
        auto external=Identity('A');
        external.fields.erase(std::remove_if(external.fields.begin(),external.fields.end(),[](const auto& field) {
            return field.first=="SPOTIFY_URI"||field.first.rfind("HISTORY_",0)==0;
        }),external.fields.end());
        auto owned=Identity('A');owned.fields.emplace_back("HISTORY_SAVED_UTC","2025-01-01T00:00:00Z");
        owned.fields.emplace_back("LYRICS","Only this copy has the user's lyrics");
        std::vector<uint8_t> outside,saved;std::string tag_error;
        assert(TagFlac(recording_fixture::fixture(44100,16),external,outside,tag_error));
        assert(TagFlac(recording_fixture::fixture(44100,16),owned,saved,tag_error));
        const auto source=root/L"Old"/L"saved.flac";Write(Home(root),outside);Write(source,saved);
        RecordingFile check;assert(ReadRecording(Home(root).native(),check)&&check.complete&&!check.owned);
        reorganizer::Options options;options.root=root;reorganizer::Result result;std::wstring error;
        options.preview=true;assert(reorganizer::Run(options,result,error)&&result.preserved==1&&result.consolidated==0);
        options.preview=false;assert(reorganizer::Run(options,result,error)&&result.preserved==1&&result.consolidated==0);
        assert(Count(root,L".flac")==2&&ReadText(Home(root))==std::string(outside.begin(),outside.end()));
        assert(ReadText(source)==std::string(saved.begin(),saved.end()));
    } else if(name==L"MP3 unique metadata") {
        auto tags=Identity('A');
        for(auto& field:tags.fields) {
            if(field.first=="SPOTIFY_URI")field.second="spotify:episode:0000000000000000000001";
            if(field.first=="HISTORY_CAPTURE")field.second="native compressed MP3 input";
        }
        tags.fields.emplace_back("HISTORY_SAMPLES","2304");tags.fields.emplace_back("HISTORY_SAVED_UTC","2025-01-01T00:00:00Z");
        std::vector<uint8_t> frames(417*2),winner,loser;std::string error;
        for(size_t at:{size_t(0),size_t(417)}){frames[at]=0xff;frames[at+1]=0xfb;frames[at+2]=0x90;}
        assert(MakeOwnedMp3(frames.data(),frames.size(),tags,winner,error));
        tags.fields.emplace_back("LYRICS","Only this podcast copy has lyrics");tags.fields.emplace_back("DATE","2025-04-06");
        assert(MakeOwnedMp3(frames.data(),frames.size(),tags,loser,error));
        for(bool flac:{false,true}) {
            const auto library=root/(flac?L"FLAC winner":L"MP3 winner");
            auto retained=winner;
            if(flac) {
                auto flac_tags=Identity('A');
                for(auto& field:flac_tags.fields)if(field.first=="SPOTIFY_URI")field.second="spotify:episode:0000000000000000000001";
                assert(TagFlac(recording_fixture::fixture(44100,16),flac_tags,retained,error));
            }
            const auto target=library/L"Podcasts"/L"Album"/(flac?L"Track.flac":L"Track.mp3");
            const auto source=library/L"Old"/L"podcast.mp3",playlist=library/L"PlayLists"/L"Podcast.m3u8";
            Write(target,retained);Write(source,loser);fs::create_directories(playlist.parent_path());
            {std::ofstream out(playlist);out<<"#EXTM3U\n#FLOGGFY-URI:spotify:episode:0000000000000000000001\n..\\Old\\podcast.mp3\n";}
            const auto original=ReadText(playlist);
            reorganizer::Options options;options.root=library;reorganizer::Result result;std::wstring run_error;
            assert(!reorganizer::Run(options,result,run_error)&&result.failed==1);
            assert(result.consolidated==0&&Count(library,L".mp3")==size_t(flac?1:2));
            assert(ReadText(source)==std::string(loser.begin(),loser.end()));
            assert(ReadText(target)==std::string(retained.begin(),retained.end())&&ReadText(playlist)==original);
        }
    } else if(name==L"metadata recovery") {
        for(bool moved:{false,true})for(const auto* phase:{L"reserved",L"metadata published",L"metadata acknowledged"}) {
            const auto library=root/(moved?L"moved":L"canonical")/phase;
            if(moved)Flac(library/L"Old"/L"winner.flac",'A',24);
            else Flac(library/L"Track.flac",'A',24);
            Flac(library/L"Old"/L"loser.flac",'A',16,"TEST1",true);
            const auto playlist=library/L"PlayLists"/L"List.m3u8";fs::create_directories(playlist.parent_path());
            {std::ofstream out(playlist);out<<"#EXTM3U\n..\\Old\\loser.flac\n";}
            InterruptRepair(library,phase);
            reorganizer::Options options;options.root=library;options.layout=MusicLayout::Flat;
            reorganizer::Result result;std::wstring error;
            assert(reorganizer::Run(options,result,error));
            assert(fs::exists(library/L"Track.flac")&&!fs::exists(library/L"Track.flac.previous"));
            RecordingFile file;assert(ReadRecording((library/L"Track.flac").native(),file)&&file.complete);
            assert(std::find(file.tags.fields.begin(),file.tags.fields.end(),std::make_pair(std::string("CUSTOM_NOTE"),std::string("keep this")))!=file.tags.fields.end());
            assert(ReadPlaylist(playlist).find("..\\Track.flac")!=std::string::npos);
        }
    } else if(name==L"repeated metadata recovery") {
        Flac(root/L"Track.flac",'A',24);
        Flac(root/L"Old"/L"first.flac",'A',16,"TEST1",true);
        auto tags=Identity('A');tags.fields.emplace_back("LYRICS","second merge");
        std::vector<uint8_t> bytes;std::string tag_error;
        assert(TagFlac(recording_fixture::fixture(44100,16),tags,bytes,tag_error));Write(root/L"Old"/L"second.flac",bytes);
        const auto playlist=root/L"PlayLists"/L"List.m3u8";fs::create_directories(playlist.parent_path());
        {std::ofstream out(playlist);out<<"#EXTM3U\n..\\Old\\first.flac\n..\\Old\\second.flac\n";}
        InterruptRepair(root,L"second metadata acknowledged");
        reorganizer::Options options;options.root=root;options.layout=MusicLayout::Flat;
        reorganizer::Result result;std::wstring error;assert(reorganizer::Run(options,result,error));
        assert(Count(root,L".flac")==1);
        const auto text=ReadPlaylist(playlist);assert(text.find("..\\Track.flac\n..\\Track.flac")!=text.npos);
        RecordingFile file;assert(ReadRecording((root/L"Track.flac").native(),file)&&file.complete);
        for(const auto& field:{std::make_pair(std::string("CUSTOM_NOTE"),std::string("keep this")),
                              std::make_pair(std::string("LYRICS"),std::string("second merge"))})
            assert(std::find(file.tags.fields.begin(),file.tags.fields.end(),field)!=file.tags.fields.end());
    } else if(name==L"locked repair target") {
        Flac(root/L"Old"/L"source.flac",'A');
        const auto playlist=root/L"PlayLists"/L"List.m3u8";fs::create_directories(playlist.parent_path());
        {std::ofstream out(playlist);out<<"#EXTM3U\n..\\Old\\source.flac\n";}
        probe_target=Home(root);lock_probes=0;
        assert(Run(root).moved==1&&lock_probes==2);probe_target.clear();
    } else if(name==L"identical AAC and MP3") {
        auto tags=Identity('A');tags.cover=artwork_fixture::png();tags.mime="image/png";
        for(auto& field:tags.fields)if(field.first=="HISTORY_CAPTURE")field.second="native compressed SpAC AAC packets";
        AacInfo info;std::vector<std::vector<uint8_t>> packets;std::vector<uint8_t> aac,mp3;std::string error;
        assert(ReadSpac(spac_fixture::stream(),info,packets,error)&&MakeAacM4a(info,packets,tags,aac,error));
        std::vector<uint8_t> frames(417*2);for(size_t at:{size_t(0),size_t(417)}){frames[at]=0xff;frames[at+1]=0xfb;frames[at+2]=0x90;}
        for(auto& field:tags.fields)if(field.first=="HISTORY_CAPTURE")field.second="native compressed MP3 input";
        tags.fields.emplace_back("HISTORY_SAMPLES","2304");assert(MakeOwnedMp3(frames.data(),frames.size(),tags,mp3,error));
        for(bool is_mp3:{false,true}) {
            const auto library=root/(is_mp3?L"MP3":L"AAC");const auto extension=is_mp3?L".mp3":L".m4a";
            const auto& bytes=is_mp3?mp3:aac;Write(Home(library,extension),bytes);
            Write(library/L"Old"/(std::wstring(L"copy")+extension),bytes);
            assert(Run(library,true).consolidated==1);
            const auto result=Run(library);assert(result.consolidated==1&&result.failed==0&&Count(library,extension)==1);
            assert(ReadText(Home(library,extension))==std::string(bytes.begin(),bytes.end()));
        }
    } else if(name==L"legacy identity recovery") {
        for(bool conflict:{false,true}) {
            const auto library=root/(conflict?L"conflict":L"no evidence");Flac(Home(library),'A');
            const auto original=library/L"Old"/L"source.flac";
            {std::ofstream journal(library/L"Floggfy-reorganizer.pending");journal<<std::quoted(original.u8string())<<' '<<std::quoted(Home(library).u8string())<<'\n';}
            const auto playlist=library/L"PlayLists"/L"List.m3u8";fs::create_directories(playlist.parent_path());
            {std::ofstream out(playlist);out<<"#EXTM3U\n";if(conflict)out<<"#FLOGGFY-URI:spotify:track:BBBBBBBBBBBBBBBBBBBBBB\n";out<<"..\\Old\\source.flac\n";}
            const auto before=ReadText(playlist);reorganizer::Options options;options.root=library;
            reorganizer::Result result;std::wstring error;
            assert(!reorganizer::Run(options,result,error)&&error.find(L"Manual recovery")!=error.npos);
            assert(ReadText(playlist)==before&&fs::exists(library/L"Floggfy-reorganizer.pending"));
        }
    } else if(name==L"foreign recovery target") {
        for(bool inplace:{false,true}) {
            const auto library=root/(inplace?L"inplace":L"replaced");
            const auto old=library/L"Old"/L"source.flac",target=library/L"Track.flac";
            Flac(old,'A');
            const auto playlist=library/L"PlayLists"/L"List.m3u8";fs::create_directories(playlist.parent_path());
            {std::ofstream out(playlist);out<<"#EXTM3U\n..\\Old\\source.flac\n";}
            const auto database=library/L"Floggfy-marked.db";
            {auto db=sqlite::Open(database.u8string(),SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE,"win32-longpath");assert(db);
                assert(sqlite3_exec(db.get(),"CREATE TABLE marked_files(path TEXT PRIMARY KEY,uri TEXT,saved_utc TEXT,bytes INTEGER,write_time INTEGER);"
                    "INSERT INTO marked_files VALUES('Old/source.flac','spotify:track:AAAAAAAAAAAAAAAAAAAAAA','2020',1,1);",nullptr,nullptr,nullptr)==SQLITE_OK);}
            InterruptRepair(library,L"playlist published");
            const auto before=ReadText(playlist);if(!inplace)assert(fs::remove(target));Flac(target,'B');
            reorganizer::Options options;options.root=library;options.layout=MusicLayout::Flat;
            reorganizer::Result result;std::wstring error;
            assert(!reorganizer::Run(options,result,error)&&fs::exists(library/L"Floggfy-reorganizer.pending"));
            assert(ReadText(playlist)==before);
            auto db=sqlite::Open(database.u8string(),SQLITE_OPEN_READWRITE,"win32-longpath");assert(db);
            auto select=sqlite::Prepare(db,"SELECT path FROM marked_files");assert(select);
            sqlite::Execution row(select);assert(row.Step()==SQLITE_ROW&&row.Text(0)=="Old/source.flac");
        }
    } else if(name==L"reused filename") {
        Flac(root/L"Z.flac",'A',16,"TEST1",false,"A");
        Flac(root/L"Old"/L"other.flac",'B',16,"TEST2",false,"Z");
        fs::create_directories(root/L"PlayLists");const auto playlist=root/L"PlayLists"/L"List.m3u8";
        {std::ofstream out(playlist);out<<"#EXTM3U\n..\\Z.flac\n..\\Old\\other.flac\n";}
        reorganizer::Options options;options.root=root;options.layout=MusicLayout::Flat;
        reorganizer::Result result;std::wstring error;
        assert(reorganizer::Run(options,result,error)&&result.moved==2);
        assert(ReadPlaylist(playlist).find("\n..\\A.flac\n..\\Z.flac\n")!=std::string::npos);
        RecordingFile a,z;assert(ReadRecording((root/L"A.flac").native(),a)&&ReadRecording((root/L"Z.flac").native(),z));
        assert(a.tags.fields!=z.tags.fields);
    } else if(name==L"artwork consolidation") {
        for(bool front:{false,true}) {
            const auto library=root/(front?L"with front":L"without front");
            auto tags=Identity('A');Tags art;art.cover=artwork_fixture::png();art.mime="image/png";
            std::vector<uint8_t> back;assert(BuildPicture(art,back));back[3]=4;
            const std::vector<std::vector<uint8_t>> pictures{back,{0,0,0,5,1,2,3}};
            std::vector<uint8_t> low,high;std::string error;
            assert(TagFlacWithPictures(recording_fixture::fixture(44100,16),tags,low,error,&pictures));
            Write(Home(library),low);
            if(front){tags.cover=art.cover;tags.mime=art.mime;}
            assert(TagFlac(recording_fixture::fixture(44100,24),tags,high,error));
            Write(library/L"Old"/L"high.flac",high);
            assert(Run(library).consolidated==1&&Count(library,L".flac")==1);
            const auto text=ReadText(Home(library));const std::vector<uint8_t> bytes(text.begin(),text.end());
            FlacInfo info;size_t audio=0;assert(ParseFlacMetadata(bytes,info,audio)==FlacParse::Valid);
            std::vector<std::vector<uint8_t>> retained;
            for(size_t at=4;at<audio;) {
                const size_t size=(size_t(bytes[at+1])<<16)|(size_t(bytes[at+2])<<8)|bytes[at+3];
                if((bytes[at]&127)==6)retained.emplace_back(bytes.begin()+at+4,bytes.begin()+at+4+size);
                at+=4+size;
            }
            for(const auto& picture:pictures)assert(std::find(retained.begin(),retained.end(),picture)!=retained.end());
            assert(retained.size()==(front?3:2));
        }
    } else if(name==L"empty directories") {
        fs::create_directories(root/L"PreExisting"/L"Keep");Flac(Home(root),'A');
        assert(Run(root).moved==0&&fs::is_directory(root/L"PreExisting"/L"Keep"));
        Flac(root/L"Old"/L"Deep"/L"move.flac",'B',16,"TEST2",false,"Other");
        assert(Run(root).moved==1&&!fs::exists(root/L"Old")&&fs::is_directory(root/L"PreExisting"/L"Keep"));
    } else if(name==L"interrupted playlist") {
        for(const auto* phase:{L"playlist displaced",L"playlist published",L"catalog committed",L"recording moved"}) {
            const auto library=root/phase;
            Flac(library/L"Z.flac",'A',16,"TEST1",false,"A");
            Flac(library/L"Old"/L"other.flac",'B',16,"TEST2",false,"Z");
            const auto playlist=library/L"PlayLists"/L"List.m3u8";fs::create_directories(playlist.parent_path());
            {std::ofstream out(playlist);out<<"#EXTM3U\n..\\Z.flac\n..\\Old\\other.flac\n";}
            const auto database=library/L"Floggfy-marked.db";
            {
                auto db=sqlite::Open(database.u8string(),SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE,"win32-longpath");assert(db);
                assert(sqlite3_exec(db.get(),"CREATE TABLE marked_files(path TEXT PRIMARY KEY,uri TEXT,saved_utc TEXT,bytes INTEGER,write_time INTEGER);"
                    "INSERT INTO marked_files VALUES('Z.flac','A','2020-01-01T00:00:00Z',1,1),('Old/other.flac','B','2020-01-02T00:00:00Z',1,1);"
                    "CREATE TABLE playlist_entries(playlist_uri TEXT,position INTEGER,media_uri TEXT,local_path TEXT);",nullptr,nullptr,nullptr)==SQLITE_OK);
                auto insert=sqlite::Prepare(db,"INSERT INTO playlist_entries VALUES('mix',?,?,?)");assert(insert);
                for(int i=0;i<2;++i) {sqlite::Execution row(insert);assert(row.BindInteger(1,i)&&row.BindText(2,i?"B":"A")&&
                    row.BindText(3,(library/(i?L"Old/other.flac":L"Z.flac")).u8string())&&row.Step()==SQLITE_DONE);}
            }
            InterruptRepair(library,phase);
            assert(fs::exists(playlist)==(std::wstring(phase)!=L"playlist displaced"));
            assert(fs::exists(library/L"Floggfy-reorganizer.pending"));
            reorganizer::Options options;options.root=library;options.layout=MusicLayout::Flat;
            reorganizer::Result result;std::wstring error;
            assert(reorganizer::Run(options,result,error));
            assert(fs::exists(playlist)&&ReadPlaylist(playlist).find("\n..\\A.flac\n..\\Z.flac\n")!=std::string::npos);
            assert(!fs::exists(library/L"Floggfy-reorganizer.pending"));
            const auto repaired=ReadText(playlist);assert(reorganizer::Run(options,result,error)&&ReadText(playlist)==repaired);
            auto db=sqlite::Open(database.u8string(),SQLITE_OPEN_READWRITE,"win32-longpath");assert(db);
            auto select=sqlite::Prepare(db,"SELECT path FROM marked_files ORDER BY uri");assert(select);
            {sqlite::Execution row(select);assert(row.Step()==SQLITE_ROW&&row.Text(0)=="A.flac");
                assert(row.Step()==SQLITE_ROW&&row.Text(0)=="Z.flac"&&row.Step()==SQLITE_DONE);}
            select=sqlite::Prepare(db,"SELECT local_path FROM playlist_entries ORDER BY position");assert(select);
            {sqlite::Execution row(select);assert(row.Step()==SQLITE_ROW&&row.Text(0)==(library/L"A.flac").u8string());
                assert(row.Step()==SQLITE_ROW&&row.Text(0)==(library/L"Z.flac").u8string()&&row.Step()==SQLITE_DONE);}
            for(const auto& entry:fs::directory_iterator(playlist.parent_path()))assert(entry.path()==playlist);
        }
    } else assert(false);
    std::wcout<<L"PASS: "<<name<<L'\n';
}
int wmain(int argc,wchar_t** argv) {
    assert(argc==2||argc==3||argc==4);const fs::path base=argv[1];fs::create_directories(base);
    if(argc==4&&std::wstring(argv[2])==L"--interrupt") {
        interrupt_phase=argv[3];reorganizer::Options options;options.root=base;options.layout=MusicLayout::Flat;
        reorganizer::Result result;std::wstring error;reorganizer::Run(options,result,error);return 2;
    }
    if(argc==3){ReviewCase(base,argv[2]);return 0;}
    for(const auto* name:{L"unowned metadata",L"MP3 unique metadata",L"metadata recovery",L"repeated metadata recovery",L"locked repair target",L"identical AAC and MP3",L"legacy identity recovery",L"foreign recovery target",L"reused filename",L"artwork consolidation",L"empty directories",L"interrupted playlist"})ReviewCase(base,name);
    {
        const auto root=base/L"quality";Flac(Home(root),'A',16,"TEST1",true);
        Flac(root/L"Old"/L"high.flac",'A',24);
        assert(Run(root,true).consolidated==1&&fs::exists(root/L"Old"/L"high.flac"));
        assert(!fs::exists(root/L"Floggfy-reorganizer.pending"));
        const auto result=Run(root);assert(result.consolidated==1&&Count(root,L".flac")==1);
        RecordingFile file;assert(ReadRecording(Home(root).native(),file)&&file.complete&&file.quality.bits==24);
        assert(std::find(file.tags.fields.begin(),file.tags.fields.end(),std::make_pair(std::string("CUSTOM_NOTE"),std::string("keep this")))!=file.tags.fields.end());
        assert(Run(root).moved==0&&Run(root).consolidated==0);
    }
    {
        const auto root=base/L"format";Ogg(Home(root,L".ogg"),'A',96000);
        Flac(root/L"Old"/L"high.flac",'A',24);
        assert(Run(root).consolidated==1&&fs::exists(Home(root))&&Count(root,L".ogg")==0);
    }
    {
        const auto root=base/L"bitrate";Ogg(Home(root,L".ogg"),'A',96000);
        Ogg(root/L"Old"/L"high.ogg",'A',320000);
        assert(Run(root).consolidated==1&&Count(root,L".ogg")==1);
        RecordingFile file;assert(ReadRecording(Home(root,L".ogg").native(),file)&&file.quality.bitrate==320000);
    }
    for(bool isrc_conflict:{false,true}) {
        const auto root=base/(isrc_conflict?L"isrc conflict":L"URI conflict");
        Flac(Home(root),'A');Flac(root/L"Old"/L"other.flac",isrc_conflict?'A':'B',24,isrc_conflict?"DIFFERENT":"TEST1");
        Flac(root/L"Old"/L"lower-copy.flac",isrc_conflict?'A':'B',16,isrc_conflict?"DIFFERENT":"TEST1");
        const auto result=Run(root);
        assert(result.conflicts==1&&result.consolidated==1&&Count(root,L".flac")==2);
        assert(Count(root/L"Reorganizer Duplicates",L".flac")==1);
        RecordingFile file;assert(ReadRecording(Home(root).native(),file)&&file.quality.bits==16);
    }
    {
        const auto root=base/L"incomplete higher quality";Flac(Home(root),'A',16);
        const auto source=root/L"Old"/L"high.flac";Flac(source,'A',24);
        fs::resize_file(source,fs::file_size(source)-1);
        reorganizer::Options options;options.root=root;
        reorganizer::Result result;std::wstring error;
        assert(!reorganizer::Run(options,result,error)&&result.failed==1);
        RecordingFile file;assert(ReadRecording(Home(root).native(),file)&&file.complete&&file.quality.bits==16);
        assert(fs::exists(source)&&Count(root,L".flac")==2);
    }
    {
        const auto root=base/L"interrupted path repair";Flac(Home(root),'A');
        const auto original=root/L"Old"/L"A.flac",intermediate=root/L"Old"/L"B.flac";
        {std::ofstream journal(root/L"Floggfy-reorganizer.pending");
            journal<<std::quoted(original.u8string())<<' '<<std::quoted(intermediate.u8string())<<'\n'
                   <<std::quoted(intermediate.u8string())<<' '<<std::quoted(Home(root).u8string())<<'\n';}
        fs::create_directories(root/L"PlayLists");
        const auto playlist=root/L"PlayLists"/L"List.m3u8";
        {std::ofstream file(playlist);file<<"#EXTM3U\n#FLOGGFY-PLAYLIST:spotify:playlist:AAAAAAAAAAAAAAAAAAAAAA\n#FLOGGFY-URI:spotify:track:AAAAAAAAAAAAAAAAAAAAAA\n..\\Old\\A.flac\n";}
        assert(Run(root).scanned==1&&!fs::exists(root/L"Floggfy-reorganizer.pending"));
        std::ifstream file(playlist);std::string text{std::istreambuf_iterator<char>(file),{}};
        assert(text.find("..\\Music\\Artists\\Artist\\Album\\Track.flac")!=text.npos);
    }
    {
        const auto root=base/L"incomparable";Flac(Home(root),'A',24);
        auto tags=Identity('A');std::vector<uint8_t> bytes;std::string error;
        assert(TagFlac(recording_fixture::fixture(96000,16),tags,bytes,error));Write(root/L"Old"/L"high.flac",bytes);
        assert(Run(root).preserved==1&&Count(root,L".flac")==2);
        assert(Run(root).moved==0&&Count(root,L".flac")==2);
    }
    {
        const auto root=base/L"cancel scan";Flac(root/L"Old"/L"first.flac",'A');
        Flac(root/L"Old"/L"second.flac",'B');
        reorganizer::Options options;options.root=root;
        std::vector<reorganizer::Progress> events;
        options.progress=[&](const auto& progress) {
            events.push_back(progress);
            return progress.result.scanned==0;
        };
        reorganizer::Result result;std::wstring error;
        assert(!reorganizer::Run(options,result,error)&&error.empty());
        assert(result.cancelled&&result.scanned==1&&result.moved==0);
        assert(fs::exists(root/L"Old"/L"first.flac")&&fs::exists(root/L"Old"/L"second.flac"));
        assert(!fs::exists(root/L"Floggfy-reorganizer.pending"));
        assert(events.front().phase==reorganizer::Phase::Scanning&&events.back().phase==reorganizer::Phase::Complete);
        assert(events.back().result.cancelled&&events.back().result.scanned==1);
    }
    {
        const auto root=base/L"cancel after promotion";Flac(Home(root),'A',16);
        const auto source=root/L"Old"/L"high.flac",untouched=root/L"Old"/L"other.flac";
        Flac(source,'A',24);Flac(untouched,'B');
        fs::create_directories(root/L"PlayLists");
        const auto playlist=root/L"PlayLists"/L"List.m3u8";
        {std::ofstream file(playlist);file<<"#EXTM3U\n..\\Old\\high.flac\n";}
        reorganizer::Options options;options.root=root;
        std::vector<reorganizer::Progress> events;
        options.progress=[&](const auto& progress) {
            events.push_back(progress);
            return progress.result.moved==0;
        };
        reorganizer::Result result;std::wstring error;
        assert(!reorganizer::Run(options,result,error)&&error.empty());
        assert(result.cancelled&&result.moved==1&&result.consolidated==1&&result.failed==0&&result.conflicts==0);
        RecordingFile kept;assert(ReadRecording(Home(root).native(),kept)&&kept.complete&&kept.quality.bits==24);
        assert(fs::exists(untouched)&&!fs::exists(source)&&Count(root,L".flac")==2);
        assert(!fs::exists(root/L"Floggfy-reorganizer.pending"));
        std::ifstream file(playlist);std::string text{std::istreambuf_iterator<char>(file),{}};
        assert(text.find("..\\Music\\Artists\\Artist\\Album\\Track.flac")!=text.npos);
        assert(events.front().phase==reorganizer::Phase::Scanning&&events.back().phase==reorganizer::Phase::Complete);
        assert(std::any_of(events.begin(),events.end(),[](const auto& progress){return progress.phase==reorganizer::Phase::Repairing;}));
        const auto& last=events.back();
        assert(last.result.cancelled&&last.result.consolidated==1&&last.completed==2&&last.total==3);
        size_t completed=0;
        for(const auto& progress:events)if(progress.phase==reorganizer::Phase::Processing) {
            assert(progress.completed>=completed&&progress.completed<=progress.total);
            completed=progress.completed;
        }
    }
    std::puts("PASS: reorganizer preview, quality replacement, Ogg bitrate/FLAC upgrades, custom tags, URI/ISRC conflicts, incomparable quality and reruns");
    return 0;
}
