#include "library.h"
#include "links.h"
#include "../tooling/windows_file_write.h"
#include "../tooling/windows_file_read.h"
#include "../tooling/fnv1a.h"
#include "../media/existing_quality.h"
#include "../media/file_publication.h"
#include "../media/metadata_update_core.h"
#include "../media/soggfy_lookup.h"
#include "../media/recording_formats.h"
#include <objbase.h>
#include <algorithm>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <sstream>

namespace reorganizer {
#ifdef FLOGGFY_REORGANIZER_TEST
void TestPhase(const wchar_t* phase,const std::filesystem::path& path);
#endif
namespace {
namespace fs=std::filesystem;
using namespace history;
using win32::Handle;

std::wstring Wide(const std::string& text) {
    const auto count=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,text.data(),int(text.size()),nullptr,0);
    if(!text.empty()&&!count)throw std::runtime_error("invalid UTF-8 metadata");
    std::wstring result(count,L'\0');
    if(count)MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,text.data(),int(text.size()),result.data(),count);
    return result;
}
std::string Utf8(const std::wstring& text) {
    const auto count=WideCharToMultiByte(CP_UTF8,0,text.data(),int(text.size()),nullptr,0,nullptr,nullptr);
    std::string result(count,'\0');
    if(count)WideCharToMultiByte(CP_UTF8,0,text.data(),int(text.size()),result.data(),count,nullptr,nullptr);
    return result;
}
std::wstring Key(const fs::path& path) {
    auto value=path.lexically_normal().native();
    std::transform(value.begin(),value.end(),value.begin(),towlower);
    return value;
}
std::string Field(const Tags& tags,const char* key) {
    for(const auto& field:tags.fields)if(_stricmp(field.first.c_str(),key)==0)return field.second;
    return {};
}
unsigned Number(const std::string& value) {
    char* end=nullptr;const auto number=std::strtoul(value.c_str(),&end,10);
    return end!=value.c_str()&&(!*end||*end=='/')&&number<10000000?unsigned(number):0;
}
struct Item {
    fs::path path,destination;
    Catalog catalog;
    Quality quality;
    std::string isrc;
    bool owned=false;
};
Item Describe(const fs::path& path,const RecordingFile& file,const Options& options) {
    Item item;item.path=path;item.quality=file.quality;item.owned=file.owned;
    auto& catalog=item.catalog;
    catalog.title=Wide(Field(file.tags,"TITLE"));catalog.album=Wide(Field(file.tags,"ALBUM"));
    auto artist=Field(file.tags,"ALBUMARTIST");if(artist.empty())artist=Field(file.tags,"ARTIST");
    catalog.artist=Wide(artist);catalog.folder_artist=catalog.artist;
    catalog.track_artist=Wide(Field(file.tags,"ARTIST"));
    catalog.spotify_uri=Field(file.tags,"SPOTIFY_URI");
    if(!catalog.spotify_uri.empty()&&!ValidSpotifyMediaUri(catalog.spotify_uri))
        throw std::runtime_error("invalid Spotify recording identifier");
    for(const auto& field:file.tags.fields) {
        auto id=SoggfyTrackId(field.first,field.second);
        if(id.empty())continue;
        const auto uri="spotify:track:"+std::string(id);
        if(!catalog.spotify_uri.empty()&&catalog.spotify_uri!=uri)throw std::runtime_error("conflicting recording identifiers");
        catalog.spotify_uri=uri;
    }
    catalog.track=Number(Field(file.tags,"TRACKNUMBER"));catalog.disc=Number(Field(file.tags,"DISCNUMBER"));
    catalog.duration=std::strtod(Field(file.tags,"HISTORY_MEDIA_DURATION").c_str(),nullptr);
    catalog.year=Number(Field(file.tags,"YEAR"));
    if(!catalog.year)catalog.year=Number(Field(file.tags,"DATE").substr(0,4));
    if(catalog.title.empty()||catalog.artist.empty())throw std::runtime_error("missing title or artist metadata");
    if(catalog.spotify_uri.rfind("spotify:episode:",0)==0){catalog.kind=MediaKind::Podcast;catalog.show=catalog.album;}
    else if(_wcsicmp(catalog.artist.c_str(),L"Various Artists")==0)catalog.kind=MediaKind::VariousArtists;
    else {
        const auto relative=path.lexically_relative(options.root);
        for(const auto& part:relative) {
            if(part==L"Compilations")catalog.kind=MediaKind::Compilation;
            if(part==L"Soundtracks")catalog.kind=MediaKind::Soundtrack;
        }
    }
    catalog.music_layout=options.layout;catalog.path_template=options.path_template;
    for(const auto& format:kRecordingFormats)if(format.codec==file.quality.codec)
        item.destination=OutputPath(options.root.native(),catalog,format.extension,options.music_folder,options.track_numbers);
    for(unsigned char ch:Field(file.tags,"ISRC"))if(std::isalnum(ch))item.isrc+=char(std::toupper(ch));
    return item;
}
bool SameSong(const Item& a,const Item& b) {
    if(!a.isrc.empty()&&!b.isrc.empty()&&a.isrc!=b.isrc)return false;
    if(!a.catalog.spotify_uri.empty()&&!b.catalog.spotify_uri.empty())return a.catalog.spotify_uri==b.catalog.spotify_uri;
    const auto& x=a.catalog;const auto& y=b.catalog;
    return x.title==y.title&&x.artist==y.artist&&x.album==y.album&&x.track==y.track&&x.disc==y.disc&&
        ((!a.isrc.empty()&&a.isrc==b.isrc)||(x.duration>0&&y.duration>0&&std::fabs(x.duration-y.duration)<=.005));
}
bool SkippedDirectory(const fs::path& path) {
    const auto name=Key(path.filename());
    return name==L"unmatched"||name==L"dumpstreams"||name==L"floggfy"||name==L"reorganizer duplicates";
}
bool Audio(const fs::path& path) {
    const auto extension=Key(path.extension());
    return extension==L".flac"||extension==L".ogg"||extension==L".m4a"||extension==L".mp3";
}
bool InspectForLayout(const fs::path& path,RecordingFile& file) {
    // Inventory FLAC metadata without checksumming every audio frame. The
    // held-object checks in Move/Consolidate still validate complete audio.
    if(Key(path.extension())!=L".flac")return ReadRecording(path.native(),file)&&file.complete;
    Handle source{CreateFileW(WindowsPath(path.native()).c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_DELETE,
        nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr)};
    if(source.value==INVALID_HANDLE_VALUE)return false;
    std::vector<uint8_t> bytes(4);DWORD read=0;
    if(!ReadFile(source.value,bytes.data(),4,&read,nullptr)||read!=4||std::memcmp(bytes.data(),"fLaC",4))return false;
    for(;;) {
        uint8_t header[4];
        if(!ReadFile(source.value,header,4,&read,nullptr)||read!=4)return false;
        const size_t size=(size_t(header[1])<<16)|(size_t(header[2])<<8)|header[3];
        if(bytes.size()+4+size>16*1024*1024)return false;
        bytes.insert(bytes.end(),header,header+4);const auto offset=bytes.size();bytes.resize(offset+size);
        if(!ReadFile(source.value,bytes.data()+offset,DWORD(size),&read,nullptr)||read!=size)return false;
        if(header[0]&128)return InspectRecording(bytes.data(),bytes.size(),file);
    }
}

// Durable ordered receipts distinguish completed moves from later filename reuse.
// Only the final unacknowledged operation needs filesystem recovery.
using FileId=std::pair<DWORD,uint64_t>;
FileId Identity(HANDLE file) {
    BY_HANDLE_FILE_INFORMATION info{};
    if(!GetFileInformationByHandle(file,&info))throw std::runtime_error("cannot identify journal recording");
    return {info.dwVolumeSerialNumber,(uint64_t(info.nFileIndexHigh)<<32)|info.nFileIndexLow};
}
std::optional<FileId> Identity(const fs::path& path) {
    Handle file{CreateFileW(WindowsPath(path.native()).c_str(),0,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
        nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr)};
    if(file.value!=INVALID_HANDLE_VALUE)return Identity(file.value);
    if(win32::PathMissing(GetLastError()))return {};
    throw std::runtime_error("cannot inspect pending recording move");
}
HANDLE OpenRecording(const fs::path& path,DWORD access=GENERIC_READ|DELETE);
using Content=std::pair<uint64_t,uint64_t>;
Content Fingerprint(const std::vector<uint8_t>& bytes) {return {bytes.size(),Fnv1a64(bytes.data(),bytes.size())};}
class Journal {
    struct Intent {PathChange path;FileId source{},target{};Content before{},after{};bool done=false,legacy=false,rewrite=false,verified=false;};
    Handle file_;
    std::vector<Intent> entries_;
    std::string id_;
    void Append(const std::string& text) {
        if(!WriteAllBytes(file_.value,text.data(),text.size())||!FlushFileBuffers(file_.value))
            throw std::runtime_error("cannot persist repair journal");
    }
public:
    explicit Journal(const fs::path& root):file_(CreateFileW(WindowsPath((root/L"Floggfy-reorganizer.pending").native()).c_str(),
        GENERIC_READ|GENERIC_WRITE|DELETE,FILE_SHARE_READ,nullptr,OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr)) {
        LARGE_INTEGER size{};
        if(file_.value==INVALID_HANDLE_VALUE||!GetFileSizeEx(file_.value,&size)||size.QuadPart>16*1024*1024)
            throw std::runtime_error("library repair journal is unavailable or another reorganizer is running");
        std::vector<uint8_t> bytes;
        if(!win32::ReadFileBytes(file_.value,size_t(size.QuadPart),bytes)||(!bytes.empty()&&bytes.back()!='\n'))
            throw std::runtime_error("incomplete repair journal");
        std::istringstream rows(std::string(bytes.begin(),bytes.end()));std::string line;
        while(std::getline(rows,line)) {
            std::istringstream row(line);std::string token,from,to;row>>std::quoted(token);
            if(token=="job") {
                std::string id;GUID guid{};
                if(!id_.empty()||!(row>>std::quoted(id))||FAILED(CLSIDFromString(Wide(id).c_str(),&guid)))
                    throw std::runtime_error("invalid repair journal ID");
                id_=id;
            } else if(token=="done"||token=="cancel") {
                if(entries_.empty()||entries_.back().done||entries_.back().legacy)throw std::runtime_error("invalid repair receipt");
                if(token=="done") {
                    auto& entry=entries_.back();entry.done=true;
                    if(entry.rewrite&&!(row>>entry.target.first>>entry.target.second))throw std::runtime_error("incomplete metadata receipt");
                }else entries_.pop_back();
            } else {
                Intent entry;
                if(token=="intent"||token=="move"||token=="rewrite") {
                    row>>std::quoted(from)>>std::quoted(to)>>entry.source.first>>entry.source.second>>entry.target.first>>entry.target.second;
                    entry.verified=token!="intent";entry.rewrite=token=="rewrite";
                    if(entry.verified)row>>entry.before.first>>entry.before.second>>entry.after.first>>entry.after.second;
                }
                else {from=token;row>>std::quoted(to);entry.legacy=true;}
                if(!row)throw std::runtime_error("incomplete repair journal");
                entry.path={Wide(from),Wide(to)};
                for(const auto& path:{entry.path.from,entry.path.to}) {
                    const auto relative=path.lexically_relative(root);
                    if(relative.empty()||relative.has_root_path()||*relative.begin()==L"..")
                        throw std::runtime_error("repair journal contains a path outside the library");
                }
                if(!entries_.empty()&&!entries_.back().done&&!entries_.back().legacy)throw std::runtime_error("unfinished repair intent");
                entries_.push_back(std::move(entry));
            }
            row>>std::ws;if(!row.eof())throw std::runtime_error("invalid repair journal row");
        }
        if(id_.empty()) {
            GUID guid{};wchar_t id[40]{};
            if(FAILED(CoCreateGuid(&guid))||!StringFromGUID2(guid,id,40))throw std::runtime_error("cannot create repair journal ID");
            id_=Utf8(id);Append("job \""+id_+"\"\n");
        }
    }
    bool Empty() const {return entries_.empty();}
    void Record(const fs::path& from,const fs::path& to,HANDLE source,HANDLE target,
                const std::vector<uint8_t>& before,const std::vector<uint8_t>& after,bool rewrite=false) {
        if(!entries_.empty()&&!entries_.back().done)throw std::runtime_error("unfinished recording operation");
        Intent entry;entry.path={from,to};entry.source=Identity(source);entry.target=Identity(target);
        entry.before=Fingerprint(before);entry.after=Fingerprint(after);entry.rewrite=rewrite;entry.verified=true;
        std::ostringstream row;row<<(rewrite?"rewrite ":"move ")<<std::quoted(Utf8(from.native()))<<' '<<std::quoted(Utf8(to.native()))<<' '
            <<entry.source.first<<' '<<entry.source.second<<' '<<entry.target.first<<' '<<entry.target.second<<' '
            <<entry.before.first<<' '<<entry.before.second<<' '<<entry.after.first<<' '<<entry.after.second<<'\n';
        Append(row.str());entries_.push_back(entry);
    }
    void Finish(bool changed,HANDLE replacement=INVALID_HANDLE_VALUE) {
        auto& entry=entries_.back();std::ostringstream row;row<<(changed?"done":"cancel");
        if(changed&&entry.rewrite) {
            entry.target=Identity(replacement);row<<' '<<entry.target.first<<' '<<entry.target.second;
        }
        row<<'\n';Append(row.str());if(changed)entry.done=true;else entries_.pop_back();
    }
    bool Complete(const fs::path& root,std::wstring& error) {
        auto inspect=[](HANDLE file,Content expected) {
            RecordingFile recording;std::vector<uint8_t> bytes;
            return ReadLockedRecording(file,bytes,recording)&&recording.complete&&Fingerprint(bytes)==expected;
        };
        if(!entries_.empty()&&!entries_.back().done&&!entries_.back().legacy) {
            const auto& entry=entries_.back();
            if(entry.rewrite) {
                Handle current{OpenRecording(entry.path.to)};
                if(current.value==INVALID_HANDLE_VALUE&&win32::PathMissing(GetLastError())) {
                    Handle previous{OpenRecording(entry.path.to.native()+L".previous")};
                    if(previous.value==INVALID_HANDLE_VALUE||Identity(previous.value)!=entry.source||!inspect(previous.value,entry.before)||
                       !RenameWithoutReplacing(previous.value,entry.path.to.native()))
                        throw std::runtime_error("cannot verify interrupted metadata backup; repair journal retained");
                    Finish(false);
                }else if(current.value!=INVALID_HANDLE_VALUE&&Identity(current.value)==entry.source&&inspect(current.value,entry.before))Finish(false);
                else if(current.value!=INVALID_HANDLE_VALUE&&inspect(current.value,entry.after))Finish(true,current.value);
                else throw std::runtime_error("interrupted metadata identity changed; repair journal retained");
            }else if(Identity(entry.path.from)==entry.source)Finish(false);
            else if(Identity(entry.path.to)==entry.target)Finish(true);
            else throw std::runtime_error("pending recording identity changed; repair journal retained");
        }
        // Resolve object transitions backwards. File IDs distinguish reuse of a
        // pathname; same-path metadata replacements link old and new objects.
        struct Final {fs::path path;FileId id;Content content;bool verified;};
        std::map<std::pair<std::wstring,FileId>,Final> endpoints;
        struct Original {fs::path path;Final final;bool needs_identity;};
        std::map<std::wstring,Original> originals;
        for(auto it=entries_.rbegin();it!=entries_.rend();++it) {
            const auto& entry=*it;
            if(entry.legacy&&Identity(entry.path.from)) {
                if(Identity(entry.path.to))throw std::runtime_error("ambiguous legacy move; repair journal retained");
                continue;
            }
            if(!entry.legacy&&!entry.done)continue;
            Final final{entry.path.to,entry.target,entry.after,entry.verified};
            const auto later=endpoints.find({Key(entry.path.to),entry.legacy?FileId{}:entry.target});
            if(later!=endpoints.end())final=later->second;
            endpoints.insert_or_assign({Key(entry.path.from),entry.legacy?FileId{}:entry.source},final);
            originals.insert_or_assign(Key(entry.path.from),Original{entry.path.from,final,!entry.verified});
        }
        struct Held {
            Handle file;Content content;std::string uri;
            explicit Held(const fs::path& path):file(OpenRecording(path,GENERIC_READ)) {
                RecordingFile recording;std::vector<uint8_t> bytes;
                if(file.value==INVALID_HANDLE_VALUE||!ReadLockedRecording(file.value,bytes,recording)||!recording.complete)
                    throw std::runtime_error("cannot verify final recording; repair journal retained");
                content=Fingerprint(bytes);Options options;options.root=path.parent_path();
                uri=Describe(path,recording,options).catalog.spotify_uri;
            }
        };
        std::vector<PathChange> completed;std::map<std::wstring,std::unique_ptr<Held>> held;
        for(const auto& original:originals) {
            const auto& from=original.second.path;const auto& final=original.second.final;
            auto found=held.find(Key(final.path));
            if(found==held.end())found=held.emplace(Key(final.path),std::make_unique<Held>(final.path)).first;
            const auto& retained=*found->second;
            if((final.id!=FileId{}&&Identity(retained.file.value)!=final.id)||
               (final.verified&&retained.content!=final.content))
                throw std::runtime_error("completed recording changed; repair journal retained");
            completed.push_back({from,final.path,retained.uri,original.second.needs_identity});
        }
        if(!RepairLinks(root,completed,error,id_))return false;
        // Only prune ancestors actually emptied by a confirmed move or deletion.
        for(const auto& change:completed)for(auto parent=change.from.parent_path();parent!=root&&!parent.empty();parent=parent.parent_path()) {
            if(RemoveDirectoryW(WindowsPath(parent.native()).c_str()))continue;
            if(!win32::PathMissing(GetLastError()))break;
        }
        return win32::DeleteOnClose(file_.value);
    }
};
HANDLE OpenRecording(const fs::path& path,DWORD access) {
    const auto file=CreateFileW(WindowsPath(path.native()).c_str(),access,FILE_SHARE_READ,
        nullptr,OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
    BY_HANDLE_FILE_INFORMATION information{};
    if(file!=INVALID_HANDLE_VALUE&&(!GetFileInformationByHandle(file,&information)||
       (information.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)))) {
        CloseHandle(file);return INVALID_HANDLE_VALUE;
    }
    return file;
}
bool Move(Item& item,const fs::path& destination,Journal& journal) {
    if(Key(item.path)==Key(destination))return true;
    Handle source{OpenRecording(item.path)};
    RecordingFile actual;std::vector<uint8_t> bytes;
    if(source.value==INVALID_HANDLE_VALUE||!ReadLockedRecording(source.value,bytes,actual)||!actual.complete||
       !SameQuality(actual.quality,item.quality))return false;
    Options options;options.root=destination.parent_path();
    if(!SameSong(item,Describe(item.path,actual,options)))return false;
    if(!EnsureDirectory(destination.parent_path().native()))return false;
    journal.Record(item.path,destination,source.value,source.value,bytes,bytes);
    const bool moved=RenameWithoutReplacing(source.value,destination.native());
#ifdef FLOGGFY_REORGANIZER_TEST
    if(moved)TestPhase(L"recording moved",destination);
#endif
    journal.Finish(moved);if(!moved)return false;
    item.path=destination;return true;
}
bool Consolidate(Item& loser,Item& winner,Journal& journal) {
    Handle source{OpenRecording(loser.path)};
    Handle target{OpenRecording(winner.path)};
    RecordingFile old,kept;std::vector<uint8_t> source_bytes,target_bytes;
    if(source.value==INVALID_HANDLE_VALUE||target.value==INVALID_HANDLE_VALUE||
       !ReadLockedRecording(source.value,source_bytes,old)||!old.complete||
       !ReadLockedRecording(target.value,target_bytes,kept)||!kept.complete)return false;
    Options options;options.root=winner.path.parent_path();
    const auto current=Describe(loser.path,old,options),retained=Describe(winner.path,kept,options);
    if(!SameSong(loser,current)||!SameSong(winner,retained)||!SameSong(current,retained)||
       (!SameQuality(kept.quality,old.quality)&&!HigherQuality(kept.quality,old.quality)))return false;
    // An external winner cannot accept our metadata. Only exact copies can
    // be retired without losing fields such as URI, Saved date or lyrics.
    if(!kept.owned&&target_bytes!=source_bytes)return false;
    Handle published;
    if(kept.owned&&target_bytes!=source_bytes) {
        std::vector<uint8_t> merged;std::string error;
        const auto result=FillRecordingMetadata(target_bytes,kept,source_bytes,old,winner.catalog,merged,error);
        if(result==MetadataUpdate::Invalid)return false;
        if(result==MetadataUpdate::Updated) {
            journal.Record(winner.path,winner.path,target.value,target.value,target_bytes,merged,true);
            if(PublishMetadataBytes(winner.path.native(),merged.data(),merged.size(),winner.catalog,target.value)!=FilePublication::Upgraded)return false;
#ifdef FLOGGFY_REORGANIZER_TEST
            TestPhase(L"metadata published",winner.path);
#endif
            published.value=OpenRecording(winner.path,GENERIC_READ);
            RecordingFile checked;
            if(published.value==INVALID_HANDLE_VALUE||!ReadLockedRecording(published.value,checked)||!checked.complete||
               !SameQuality(checked.quality,kept.quality)||!SameSong(retained,Describe(winner.path,checked,options)))return false;
            journal.Finish(true,published.value);target_bytes=std::move(merged);
#ifdef FLOGGFY_REORGANIZER_TEST
            TestPhase(L"metadata acknowledged",winner.path);
#endif
        }
    }
    journal.Record(loser.path,winner.path,source.value,published.value!=INVALID_HANDLE_VALUE?published.value:target.value,source_bytes,target_bytes);
    const bool removed=win32::DeleteOnClose(source.value);
    if(removed){CloseHandle(source.value);source.value=INVALID_HANDLE_VALUE;}
    journal.Finish(removed);return removed;
}
fs::path Available(const fs::path& path) {
    for(unsigned index=0;index<10000;++index) {
        auto candidate=index?path.parent_path()/(path.stem().native()+L" ["+std::to_wstring(index)+L"]"+path.extension().native()):path;
        std::error_code error;
        if(!fs::exists(candidate,error)&&!error)return candidate;
        if(error)break;
    }
    throw std::runtime_error("no available destination");
}
void Failed(Result& result,const fs::path& path,bool quiet) {
    ++result.failed;result.last_failed=path;
    if(!quiet)std::wcerr<<L"Could not process "<<path.native()<<L". Source retained.\n";
}
}
bool Run(const Options& input,Result& result,std::wstring& error) {
    result={};error.clear();
    auto options=input;
    size_t completed=0,total=0;
    std::unique_ptr<Journal> journal;
    const auto report=[&](Phase phase,const fs::path& source,const fs::path& destination,const wchar_t* action) {
        if(options.progress&&!options.progress({phase,result,phase==Phase::Scanning?result.scanned:completed,total,source,destination,action})&&
           (phase==Phase::Scanning||phase==Phase::Processing))result.cancelled=true;
    };
    bool success=false;
    try {
        success=[&] {
            options.root=fs::absolute(options.root).lexically_normal();
            if(!IsPlainDirectoryPath(options.root.native()))throw std::runtime_error("choose an existing plain library folder");
            if(options.layout==MusicLayout::Custom&&!ValidMusicPathTemplate(options.path_template))
                throw std::runtime_error("layout 4 requires a valid quoted --template");
            if(!options.preview) {
                journal=std::make_unique<Journal>(options.root);
                if(!journal->Empty()) {
                    if(!journal->Complete(options.root,error))return false;
                    journal.reset();journal=std::make_unique<Journal>(options.root);
                }
            }
            std::map<std::wstring,std::vector<Item>> groups;
            report(Phase::Scanning,{}, {},L"Scanning recordings");
            if(result.cancelled)return false;
            for(fs::recursive_directory_iterator it(options.root),end;it!=end;++it) {
                const auto attributes=GetFileAttributesW(WindowsPath(it->path().native()).c_str());
                if(attributes==INVALID_FILE_ATTRIBUTES)throw std::runtime_error("library enumeration failed");
                if(attributes&FILE_ATTRIBUTE_DIRECTORY) {
                    if(SkippedDirectory(it->path())||(attributes&FILE_ATTRIBUTE_REPARSE_POINT))it.disable_recursion_pending();
                    continue;
                }
                if((attributes&FILE_ATTRIBUTE_REPARSE_POINT)||!Audio(it->path()))continue;
                ++result.scanned;RecordingFile file;
                if(!InspectForLayout(it->path(),file))Failed(result,it->path(),bool(options.progress));
                else try {
                    auto item=Describe(it->path(),file,options);
                    auto stem=item.destination;stem.replace_extension();
                    groups[Key(stem)].push_back(std::move(item));
                }catch(const std::exception&){Failed(result,it->path(),bool(options.progress));}
                report(Phase::Scanning,it->path(),{},L"Inspected recording");
                if(result.cancelled)return false;
                if(!options.progress&&result.scanned%100==0)std::wcout<<L"Inspected "<<result.scanned<<L" recordings\n";
            }
            for(const auto& group:groups)total+=group.second.size();
            report(Phase::Processing,{}, {},options.preview?L"Planning layout changes":L"Organizing recordings");
            if(result.cancelled)return false;
            for(auto& group:groups) {
                if(result.cancelled)break;
                auto& items=group.second;
                std::sort(items.begin(),items.end(),[](const auto& a,const auto& b){
                    const bool a_home=Key(a.path)==Key(a.destination),b_home=Key(b.path)==Key(b.destination);
                    return a_home!=b_home?a_home:Key(a.path)<Key(b.path);
                });
                std::vector<std::vector<Item>> identities;
                for(auto& item:items) {
                    auto identity=std::find_if(identities.begin(),identities.end(),[&](const auto& copies){
                        return std::all_of(copies.begin(),copies.end(),[&](const auto& copy){return SameSong(item,copy);});
                    });
                    if(identity==identities.end()){identities.emplace_back();identity=std::prev(identities.end());}
                    identity->push_back(std::move(item));
                }
                for(size_t identity=0;identity<identities.size();++identity) {
                    if(result.cancelled)break;
                    auto& items=identities[identity];
                    // A promotion can temporarily park the old canonical file. Finish
                    // this identity before honoring cancellation, then repair all links.
                    [&] {
                        Item* winner=&items.front();
                        for(auto& item:items)if(HigherQuality(item.quality,winner->quality))winner=&item;
                        if(identity) {
                            const auto relative=winner->destination.lexically_relative(options.root);
                            auto target=options.root/L"Reorganizer Duplicates"/relative;
                            target=target.parent_path()/(target.stem().native()+RecordingSuffix(winner->catalog)+target.extension().native());
                            winner->destination=Available(target);
                            ++result.conflicts;
                        }
                        report(Phase::Processing,winner->path,winner->destination,L"Checking recording identity and quality");
                        if(!options.preview&&(items.size()>1||Key(winner->path)!=Key(winner->destination))) {
                            RecordingFile actual;
                            if(!ReadRecording(winner->path.native(),actual)||!actual.complete||
                               !SameQuality(winner->quality,actual.quality)||!SameSong(*winner,Describe(winner->path,actual,options))) {
                                Failed(result,winner->path,bool(options.progress));return;
                            }
                        }
                        // Park an occupied lower-quality canonical target until its exact
                        // held recording can be merged and retired after promotion.
                        for(auto& item:items) {
                            if(&item==winner||Key(item.path)!=Key(winner->destination))continue;
                            if(options.preview)continue;
                            auto stem=item.path;stem.replace_extension();
                            const auto temporary=fs::path(UniqueSibling(stem.native(),L" [reorganizer recovery]-")+item.path.extension().native());
                            if(!Move(item,temporary,*journal)){Failed(result,item.path,bool(options.progress));winner=nullptr;break;}
                            report(Phase::Processing,item.path,winner->destination,L"Preserved existing recording during quality upgrade");
                        }
                        if(!winner)return;
                        if(Key(winner->path)!=Key(winner->destination)) {
                            const auto source=winner->path;
                            if(!options.preview&&!Move(*winner,winner->destination,*journal)){Failed(result,winner->path,bool(options.progress));return;}
                            ++result.moved;
                            report(Phase::Processing,source,winner->destination,options.preview?L"Would move recording":L"Moved recording");
                        }
                        for(auto& item:items) {
                            if(&item==winner)continue;
                            if(!winner->owned&&item.owned) {
                                ++result.preserved;
                                report(Phase::Processing,item.path,winner->path,L"Preserved metadata beside an external recording");
                            }else if(SameQuality(winner->quality,item.quality)||HigherQuality(winner->quality,item.quality)) {
                                if(!options.preview&&!Consolidate(item,*winner,*journal)){Failed(result,item.path,bool(options.progress));continue;}
                                ++result.consolidated;
                                report(Phase::Processing,item.path,winner->path,options.preview?L"Would consolidate lower-quality copy":L"Consolidated lower-quality copy");
                            } else {
                                const auto suffix=L" [quality "+std::to_wstring(item.quality.rate)+L"Hz "+
                                    std::to_wstring(item.quality.bits)+L"bit "+std::to_wstring(item.quality.bitrate)+L"bps]";
                                auto target=item.destination.parent_path()/(item.destination.stem().native()+suffix+item.destination.extension().native());
                                if(Key(item.path)!=Key(target)) {
                                    target=Available(target);
                                    if(!options.preview&&!Move(item,target,*journal)){Failed(result,item.path,bool(options.progress));continue;}
                                }
                                ++result.preserved;
                                report(Phase::Processing,item.path,target,options.preview?L"Would preserve distinct quality":L"Preserved distinct quality");
                            }
                        }
                    }();
                    completed+=items.size();
                    report(Phase::Processing,{}, {},result.failed?L"Finished recording group; check failed recordings":L"Finished recording group");
                }
            }
            return result.failed==0&&!result.cancelled;
        }();
    }catch(const std::exception& failure){error=Wide(failure.what());}
    // Even a cancelled run must repair playlists/catalogs for its completed moves.
    if(journal) {
        report(Phase::Repairing,{}, {},L"Repairing playlist and catalog paths");
        try {
            std::wstring repair_error;
            if(!journal->Complete(options.root,repair_error)){error=repair_error;success=false;}
        }
        catch(const std::exception& failure){error=Wide(failure.what());success=false;}
    }
    report(Phase::Complete,{}, {},result.cancelled?L"Cancelled":success?L"Complete":L"Finished with errors");
    return success;
}
}
