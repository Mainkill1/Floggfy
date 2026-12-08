#include "../../native/reorganizer/library.h"
#include "../../native/media/existing_quality.h"
#include "../../native/media/flac_history_core.h"
#include "../recording_fixture.h"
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
static void Flac(const fs::path& path,char id,unsigned bits=16,const char* isrc="TEST1",bool custom=false) {
    auto tags=Identity(id,isrc);if(custom)tags.fields.emplace_back("CUSTOM_NOTE","keep this");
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
int wmain(int argc,wchar_t** argv) {
    assert(argc==2);const fs::path base=argv[1];fs::create_directories(base);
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
        {std::ofstream file(playlist);file<<"#EXTM3U\n#FLOGGFY-PLAYLIST:spotify:playlist:AAAAAAAAAAAAAAAAAAAAAA\n..\\Old\\A.flac\n";}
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
