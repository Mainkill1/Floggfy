// One focused executable: real Windows directory enumeration and file fixtures.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cassert>
#include <cwchar>
#include <atomic>
static std::atomic<unsigned> saved_playlist_updates{0};
static unsigned saved_date_updates=0;
static unsigned listings=0,attribute_checks=0,recording_opens=0,signature_checks=0;
static bool deny_listing=false,interrupt_listing=false,endless_listing=false;
static HANDLE WINAPI CountFindFirst(LPCWSTR path,FINDEX_INFO_LEVELS level,LPVOID data,
    FINDEX_SEARCH_OPS search,LPVOID filter,DWORD flags) {
    ++listings;
    if(deny_listing){SetLastError(ERROR_ACCESS_DENIED);return INVALID_HANDLE_VALUE;}
    return FindFirstFileExW(path,level,data,search,filter,flags);
}
static BOOL WINAPI CountFindNext(HANDLE handle,LPWIN32_FIND_DATAW data) {
    if(interrupt_listing){SetLastError(ERROR_ACCESS_DENIED);return FALSE;}
    if(endless_listing){std::wcscpy(data->cFileName,L"entry");return TRUE;}
    return FindNextFileW(handle,data);
}
static DWORD WINAPI CountAttributes(LPCWSTR path) {
    ++attribute_checks;return GetFileAttributesW(path);
}
static HANDLE WINAPI CountOpen(LPCWSTR path,DWORD access,DWORD sharing,LPSECURITY_ATTRIBUTES security,
    DWORD creation,DWORD attributes,HANDLE template_file) {
    if(creation==OPEN_EXISTING && (access&GENERIC_READ))++recording_opens;
    return CreateFileW(path,access,sharing,security,creation,attributes,template_file);
}
#define FindFirstFileExW CountFindFirst
#define FindNextFileW CountFindNext
#define GetFileAttributesW CountAttributes
#define CreateFileW CountOpen
#include "../native/media/existing_quality.cpp"
#undef CreateFileW
#undef GetFileAttributesW
#undef FindNextFileW
#undef FindFirstFileExW
#define CreateFileW CountOpen
#define QueueMarkedFile QueueMarkedFileForTest
#include "../native/media/audio_history.cpp"
#undef QueueMarkedFile
namespace history {void QueueMarkedFileForTest(const std::wstring&,const std::wstring&,const Catalog* track) {
    if(track)++saved_playlist_updates;
    else ++saved_date_updates;
}}
#undef CreateFileW
#include "../native/tooling/history_settings.cpp"
static BOOL WINAPI CountSignature(LPCWSTR path,GET_FILEEX_INFO_LEVELS level,LPVOID data) {
    ++signature_checks;return GetFileAttributesExW(path,level,data);
}
#define GetFileAttributesExW CountSignature
#include "../native/ui/song_destination.cpp"
#undef GetFileAttributesExW
#include "recording_fixture.h"
#include "spac_fixture.h"
using namespace history;
namespace {
bool enrich_identity=true;
void ResetCounts(){listings=attribute_checks=recording_opens=signature_checks=0;}
void Write(const std::wstring& path,const std::vector<uint8_t>& bytes) {
    assert(EnsureDirectory(path.substr(0,path.find_last_of(L'\\'))));
    HANDLE file=CreateFileW(WindowsPath(path).c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,0,nullptr);
    assert(file!=INVALID_HANDLE_VALUE);DWORD written=0;
    assert(WriteFile(file,bytes.data(),DWORD(bytes.size()),&written,nullptr)&&written==bytes.size());CloseHandle(file);
}
std::vector<uint8_t> FixtureBytes(const std::wstring& path) {
    HANDLE file=CreateFileW(WindowsPath(path).c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr);
    assert(file!=INVALID_HANDLE_VALUE);const auto size=GetFileSize(file,nullptr);assert(size!=INVALID_FILE_SIZE);
    std::vector<uint8_t> bytes(size);DWORD read=0;
    assert(ReadFile(file,bytes.data(),size,&read,nullptr)&&read==size);CloseHandle(file);return bytes;
}
Catalog Song(const wchar_t* title) {
    Catalog c;c.artist=L"Artist";c.album=L"Album";c.title=title;c.track=3;c.disc=2;c.duration=1;
    std::string id(22,'0');if(title&&*title)id.back()=char('0'+(*title%10));
    c.spotify_uri="spotify:track:"+id;return c;
}
std::vector<uint8_t> Audio(const Catalog& c,unsigned bits=16,bool ogg=false) {
    Tags tags;tags.fields={{"TITLE",Utf8(c.title)},{"ARTIST","Artist"},{"ALBUMARTIST","Artist"},
        {"ALBUM","Album"},{"SPOTIFY_URI",c.spotify_uri},{"HISTORY_MEDIA_DURATION",std::to_string(c.duration)},
        {"TRACKNUMBER",std::to_string(c.track)},{"DISCNUMBER",std::to_string(c.disc)},
        {"HISTORY_COMPLETE_LISTEN","1"},{"HISTORY_CAPTURE",ogg?"native compressed Ogg pages":"native compressed FLAC input"}};
    std::vector<uint8_t> bytes;std::string error;
    assert(ogg?TagOgg(recording_fixture::ogg(),tags,bytes,error):TagFlac(recording_fixture::fixture(44100,bits),tags,bytes,error));
    return bytes;
}
std::vector<uint8_t> Mp3Audio(const Catalog& c) {
    Tags tags;tags.fields={{"TITLE",Utf8(c.title)},{"ARTIST","Artist"},{"ALBUM","Album"},
        {"SPOTIFY_URI",c.spotify_uri},{"HISTORY_MEDIA_DURATION",std::to_string(c.duration)},
        {"TRACKNUMBER",std::to_string(c.track)},{"DISCNUMBER",std::to_string(c.disc)},
        {"HISTORY_COMPLETE_LISTEN","1"},{"HISTORY_CAPTURE","native compressed MP3 input"},{"HISTORY_SAMPLES","4608"}};
    std::vector<uint8_t> source(417*4,0),bytes;std::string error;
    for(size_t at=0;at<source.size();at+=417){source[at]=0xff;source[at+1]=0xfb;source[at+2]=0x90;}
    assert(MakeOwnedMp3(source.data(),source.size(),tags,bytes,error));return bytes;
}
void Lookups(const std::wstring& root) {
    const auto c=Song(L"Lookup"),other=Song(L"Other");
    const auto base=OutputPath(root,c,L".flac"),suffix=base.substr(0,base.size()-5)+RecordingSuffix(c)+L".flac";
    Write(base,Audio(other));Write(suffix,Audio(c,24));
    ResetCounts();auto resolved=ResolveRecordingDestination(base,c);
    assert(resolved.state==RecordingDestinationState::Existing&&resolved.path==suffix&&resolved.recording.quality.bits==24&&
           resolved.explicit_uid_conflict);
    assert(listings==1&&attribute_checks==0&&recording_opens==2); // No probes for absent aliases.
    assert(DeleteFileW(WindowsPath(base).c_str()));
    ResetCounts();resolved=ResolveRecordingDestination(base,c);
    assert(resolved.path==suffix&&resolved.recording.quality.bits==24&&!resolved.explicit_uid_conflict&&
           listings==1&&recording_opens==1&&attribute_checks==0);
    HANDLE held=CreateFileW(WindowsPath(suffix).c_str(),GENERIC_READ,0,nullptr,OPEN_EXISTING,0,nullptr);assert(held!=INVALID_HANDLE_VALUE);
    assert(ResolveRecordingDestination(base,c).state==RecordingDestinationState::Blocked);CloseHandle(held);
    assert(DeleteFileW(WindowsPath(suffix).c_str()));
    // Windows case-insensitive filenames remain candidates from the listing.
    auto uppercase=base;uppercase.replace(uppercase.size()-5,5,L".FLAC");Write(uppercase,Audio(c));
    ResetCounts();assert(ResolveRecordingDestination(base,c).path==base&&listings==1&&recording_opens==1&&attribute_checks==0);
    assert(DeleteFileW(WindowsPath(uppercase).c_str()));
    Write(base+L".previous",Audio(c,24));ResetCounts();resolved=ResolveRecordingDestination(base,c);
    assert(resolved.path==base&&resolved.recording.quality.bits==24&&listings==1);
    assert(DeleteFileW(WindowsPath(base).c_str()));
    // A reserved ordinary name must recover under its first writable suffix,
    // even though unused legacy numbered names precede it in lookup order.
    Write(base,Audio(other));Write(base+L".previous",Audio(c,24));
    resolved=ResolveRecordingDestination(base,c);
    assert(resolved.state==RecordingDestinationState::Existing&&resolved.path==suffix&&
           resolved.recording.quality.bits==24&&resolved.explicit_uid_conflict);
    Quality unchanged;
    assert(ExistingRecording(base,other,unchanged));
    assert(DeleteFileW(WindowsPath(base).c_str())&&DeleteFileW(WindowsPath(suffix).c_str()));
    // A directory occupying a candidate is not a safe vacancy.
    assert(CreateDirectoryW(WindowsPath(base).c_str(),nullptr));
    assert(ResolveRecordingDestination(base,c).state==RecordingDestinationState::Blocked);
    assert(RemoveDirectoryW(WindowsPath(base).c_str()));
    const auto missing=root+L"\\Absent\\Nested\\No file.flac";
    ResetCounts();assert(ResolveRecordingDestination(missing,c).state==RecordingDestinationState::Vacant);
    assert(listings==1&&recording_opens==0&&attribute_checks==0);
    deny_listing=true;assert(ResolveRecordingDestination(base,c).state==RecordingDestinationState::Blocked);deny_listing=false;
    Write(base,Audio(c));interrupt_listing=true;
    assert(ResolveRecordingDestination(base,c).state==RecordingDestinationState::Blocked);interrupt_listing=false;
    assert(DeleteFileW(WindowsPath(base).c_str()));

    auto custom=c;custom.music_layout=MusicLayout::Custom;custom.path_template=L"Library/{Title}";
    const auto fixed=OutputPath(root,custom,L".flac");
    Write(fixed,Audio(custom));
    endless_listing=true;ResetCounts();
    RecordingDirectory bounded;
    assert(ListRecordingDirectory(fixed,bounded,&custom));
    resolved=ResolveRecordingDestination(fixed,custom,false,&bounded);
    assert(resolved.state==RecordingDestinationState::Existing&&resolved.path==fixed);
    assert(listings==1&&attribute_checks>0&&recording_opens==1);
    const auto first_probes=attribute_checks;
    assert(ResolveRecordingDestination(fixed,custom,false,&bounded).path==fixed);
    assert(attribute_checks==first_probes&&recording_opens==2);
    assert(DeleteFileW(WindowsPath(fixed).c_str()));
    assert(ResolveRecordingDestination(fixed,custom).state==RecordingDestinationState::Vacant);
    endless_listing=false;
}
void SavedDateReplay(const std::wstring& root) {
    const auto prior=GetSettings();
    const auto catalog=Song(L"Saved date replay");
    const auto path=OutputPath(root,catalog,L".ogg",prior.music_folder,false);
    Tags date;date.fields={{"HISTORY_SAVED_UTC","2026-12-01T12:34:56Z"}};
    std::vector<uint8_t> bytes;std::string error;
    assert(TagOgg(Audio(catalog,16,true),date,bytes,error));
    Write(path,bytes);
    {ExclusiveSrw guard(history::lock);
     history::settings.root=root;history::settings.downloads=true;history::settings.metadata=true;
     history::settings.update_existing_metadata=true;history::settings.marked_when_downloaded=true;
     history::settings.auto_skip_downloaded=true;history::settings.convert_numbered_filenames=false;
     history::settings.track_number_in_filename=false;}
    FilenameCheck check;check.catalog=catalog;check.settings=GetSettings();check.serial=filename_check_serial.load();
    check.media_identity=42;check.playback_instance="saved-date-replay";
    check.quality.identity=check.media_identity;check.quality.format=PlaybackFormat::Ogg;
    check.quality.rate=44100;check.quality.channels=2;check.quality.decoder_bound=true;
    check.quality.SetPlaybackInstance(check.playback_instance);
    const auto skips=ReadAutoSkipRequest().token,updates=saved_date_updates;
    ProcessFilenameCheck(check);
    assert(ReadAutoSkipRequest().token>skips);
    assert(saved_date_updates==updates+1&&"a verified auto-skipped file must refresh a missing Saved index row without requiring a tag change");
    assert(FixtureBytes(path)==bytes&&"index repair must preserve the saved timestamp and all audio bytes");
    {ExclusiveSrw guard(history::lock);history::settings.marked_when_downloaded=false;}
    check.settings=GetSettings();ProcessFilenameCheck(check);assert(saved_date_updates==updates+1);
    assert(DeleteFileW(WindowsPath(path).c_str()));
    {ExclusiveSrw guard(history::lock);history::settings=prior;}
    puts("PASS: auto-skipped recordings refresh Saved evidence without changing audio or dates; disabled marking stays disabled");
}
void Conversion(const std::wstring& root) {
    const auto c=Song(L"Convert");const auto title=OutputPath(root,c,L".ogg");
    const auto slash=title.find_last_of(L'\\');const auto old=title.substr(0,slash+1)+L"03 - "+title.substr(slash+1);
    Write(old,Audio(c,16,true));
    {ExclusiveSrw guard(history::lock);history::settings.root=root;history::settings.convert_numbered_filenames=true;
     history::settings.track_number_in_filename=false;history::settings.generation=7;}
    FilenameCheck check;check.catalog=c;check.settings=GetSettings();check.serial=filename_check_serial.load();
    ResetCounts();ProcessFilenameCheck(check);
    assert(listings==1&&attribute_checks==0); // One list shared by all native formats.
    assert(GetFileAttributesW(WindowsPath(old).c_str())==INVALID_FILE_ATTRIBUTES);
    RecordingFile saved;assert(ReadRecording(title,saved)&&saved.complete&&MatchesRecording(saved,c));
    Write(old,Audio(c,16,true)); // Occupied canonical target is never replaced/deleted.
    ResetCounts();ProcessFilenameCheck(check);assert(listings==1&&attribute_checks==0);
    assert(GetFileAttributesW(WindowsPath(old).c_str())!=INVALID_FILE_ATTRIBUTES);
    assert(DeleteFileW(WindowsPath(old).c_str())&&DeleteFileW(WindowsPath(title).c_str()));
    // A miss checks both the canonical and persistent duplicate namespaces,
    // with one shared enumeration per namespace for every supported format.
    ResetCounts();ProcessFilenameCheck(check);assert(listings==2&&attribute_checks==0&&recording_opens==0);

    // The third supported family uses the same listing after FLAC/Ogg misses.
    const auto m4a=OutputPath(root,c,L".m4a"),m4a_old=m4a.substr(0,slash+1)+L"03 - "+m4a.substr(slash+1);
    Tags tags;tags.fields={{"SPOTIFY_URI",c.spotify_uri},{"HISTORY_MEDIA_DURATION","1"},
        {"HISTORY_COMPLETE_LISTEN","1"},{"HISTORY_CAPTURE","native compressed SpAC AAC packets"}};
    AacInfo info{44100,2,2048,100,2500,{0xeb,0x8a,0x08,0x00}};
    std::vector<uint8_t> bytes;std::string error;
    assert(MakeAacM4a(info,{{0x21,0x10,0x04},{0x21,0x10,0x04}},tags,bytes,error));Write(m4a_old,bytes);
    ResetCounts();ProcessFilenameCheck(check);assert(listings==1&&attribute_checks==0);
    assert(GetFileAttributesW(WindowsPath(m4a_old).c_str())==INVALID_FILE_ATTRIBUTES);
    assert(ReadRecording(m4a,saved)&&saved.complete&&MatchesRecording(saved,c));
    assert(DeleteFileW(WindowsPath(m4a).c_str()));

    // Prefix conversion in the duplicate namespace preserves the complete UID
    // suffix and never moves the file back over the canonical conflict.
    const auto other=Song(L"Other");Write(title,Audio(other,16,true));
    const auto duplicate_paths=DuplicateOutputPaths(root,c,L".ogg");
    assert(duplicate_paths.size()==3);
    const auto& duplicate=duplicate_paths[1];
    const auto duplicate_slash=duplicate.find_last_of(L'\\');
    const auto duplicate_old=duplicate.substr(0,duplicate_slash+1)+L"03 - "+duplicate.substr(duplicate_slash+1);
    Write(duplicate_old,Audio(c,16,true));
    ResetCounts();ProcessFilenameCheck(check);
    assert(GetFileAttributesW(WindowsPath(duplicate_old).c_str())==INVALID_FILE_ATTRIBUTES);
    assert(ReadRecording(duplicate,saved)&&saved.complete&&MatchesRecording(saved,c));
    assert(GetFileAttributesW(WindowsPath(title).c_str())!=INVALID_FILE_ATTRIBUTES);
    assert(DeleteFileW(WindowsPath(duplicate).c_str())&&DeleteFileW(WindowsPath(title).c_str()));
}
void MenuLookup(const std::wstring& root) {
    const auto c=Song(L"Menu");DestinationRequest request;request.catalog=c;request.serial=41;request.generation=7;
    request.root=root;PopulateDestinationPaths(request);
    const auto ogg=OutputPath(root,c,L".ogg");
    const auto slash=ogg.find_last_of(L'\\');const auto old=ogg.substr(0,slash+1)+L"03 - "+ogg.substr(slash+1);
    Write(old,Audio(c,16,true));destination_enabled=true;request_serial=41;
    VerificationCache cache;ResetCounts();assert(ProbeSavedSong(request,cache)==old);
    assert(listings==1&&recording_opens==1&&attribute_checks==0);
    ResetCounts();
    for(unsigned i=0;i<3;++i)assert(ProbeSavedSong(request,cache)==old);
    assert(listings==0&&recording_opens==0&&signature_checks==3);
    // A changed signature requires discovery and complete verification again.
    HANDLE edit=CreateFileW(WindowsPath(old).c_str(),FILE_WRITE_ATTRIBUTES,0,nullptr,OPEN_EXISTING,0,nullptr);
    assert(edit!=INVALID_HANDLE_VALUE);
    const auto previous=cache.entries.front().signature.data.ftLastWriteTime;
    ULARGE_INTEGER changed{};changed.LowPart=previous.dwLowDateTime;changed.HighPart=previous.dwHighDateTime;changed.QuadPart+=10000000;
    FILETIME changed_time{changed.LowPart,changed.HighPart};assert(SetFileTime(edit,nullptr,nullptr,&changed_time));CloseHandle(edit);
    ResetCounts();assert(ProbeSavedSong(request,cache)==old&&listings==1&&recording_opens==1);
    assert(DeleteFileW(WindowsPath(old).c_str()));ResetCounts();
    assert(ProbeSavedSong(request,cache).empty()&&listings==2&&recording_opens==0);
    ResetCounts();
    for(unsigned i=0;i<3;++i)assert(ProbeSavedSong(request,cache).empty());
    assert(listings==0&&recording_opens==0&&signature_checks==0);
    // External creation is discovered after the short miss cooldown expires.
    Write(old,Audio(c,16,true));ResetCounts();assert(ProbeSavedSong(request,cache).empty()&&listings==0);
    cache.unavailable_updated=GetTickCount64()-5000;
    ResetCounts();assert(ProbeSavedSong(request,cache)==old&&listings==1&&recording_opens==1);
    assert(DeleteFileW(WindowsPath(old).c_str()));assert(ProbeSavedSong(request,cache).empty());
    Write(old,Audio(c,16,true));
    // Publication refresh invalidates both positive and unavailable results.
    destination_event=CreateEventW(nullptr,FALSE,FALSE,nullptr);assert(destination_event);
    RefreshSongDestination();request.serial=request_serial.load();request.revision=cache_revision.load();
    ResetCounts();assert(ProbeSavedSong(request,cache)==old&&listings==1&&recording_opens==1);
    RefreshSongDestination();request.serial=request_serial.load();request.revision=cache_revision.load();
    ResetCounts();assert(ProbeSavedSong(request,cache)==old&&listings==1&&recording_opens==1);
    auto next=request;next.catalog=Song(L"New menu song");
    PopulateDestinationPaths(next);
    const auto flac=OutputPath(root,next.catalog,L".flac");
    Write(flac,Audio(next.catalog));ResetCounts();
    assert(ProbeSavedSong(next,cache)==flac&&listings==1&&recording_opens==1);
    assert(DeleteFileW(WindowsPath(flac).c_str())&&DeleteFileW(WindowsPath(old).c_str()));
    ResetCounts();assert(ProbeSavedSong(next,cache).empty()&&listings==2);
    next.generation++;ResetCounts();assert(ProbeSavedSong(next,cache).empty()&&listings==2); // New settings bypass cooldown.
    next.generation++;deny_listing=true;ResetCounts();assert(ProbeSavedSong(next,cache).empty()&&listings==1);
    deny_listing=false;ResetCounts();assert(ProbeSavedSong(next,cache).empty()&&listings==0&&signature_checks==0);
    next.serial--;ResetCounts();assert(ProbeSavedSong(next,cache).empty()&&listings==0&&signature_checks==0);
    CloseHandle(destination_event);destination_event=nullptr;
    destination_enabled=false;
}
void ConvertedMenuLookup(const std::wstring& root) {
    const auto prior=GetSettings();
    const auto primary_root=root+L"\\Missing primary",converted_root=root+L"-Separate MP3";
    auto catalog=Song(L"Separate MP3 menu");catalog.duration=4608.0/44100;
    {ExclusiveSrw guard(history::lock);
     history::settings.root=primary_root;history::settings.generation=71;
     history::settings.mp3_separate_directory=true;history::settings.mp3_directory=converted_root;
     history::settings.mp3_enabled=false;}
    DestinationRequest request;request.root=primary_root;request.catalog=catalog;
    request.generation=71;request.serial=91;request.music_folder=true;
    PopulateDestinationPaths(request);
    const auto converted=OutputPath(converted_root,catalog,L".mp3",false,false);
    assert(request.converted_path==converted);
    auto changed=request;changed.converted_path+=L".different";
    assert(!SameRequest(request,changed));
    destination_enabled=true;request_serial=91;
    Write(converted,Mp3Audio(catalog));
    RecordingFile saved;assert(ReadRecording(converted,saved)&&saved.owned&&saved.complete&&MatchesRecording(saved,catalog));
    assert(GetFileAttributesW(WindowsPath(primary_root).c_str())==INVALID_FILE_ATTRIBUTES);
    VerificationCache cache;ResetCounts();
    assert(ProbeSavedSong(request,cache)==converted&&listings==3&&recording_opens==1&&attribute_checks==0);
    assert(GetFileAttributesW(WindowsPath(primary_root).c_str())==INVALID_FILE_ATTRIBUTES);
    ResetCounts();
    for(unsigned i=0;i<3;++i)assert(ProbeSavedSong(request,cache)==converted);
    assert(listings==0&&recording_opens==0&&signature_checks==3);
    // An identical title in the secondary folder still requires the exact UID.
    assert(DeleteFileW(WindowsPath(converted).c_str()));
    auto other=catalog;other.spotify_uri="spotify:track:ZZZZZZZZZZZZZZZZZZZZZZ";
    Write(converted,Mp3Audio(other));
    VerificationCache wrong_identity;ResetCounts();
    assert(ProbeSavedSong(request,wrong_identity).empty()&&listings==3&&recording_opens==1);
    ResetCounts();
    for(unsigned i=0;i<3;++i)assert(ProbeSavedSong(request,wrong_identity).empty());
    assert(listings==0&&recording_opens==0&&signature_checks==0);
    assert(DeleteFileW(WindowsPath(converted).c_str()));Write(converted,Mp3Audio(catalog));
    // A different save root/generation or disabled separate-folder setting must
    // not add a directory probe, even if a matching secondary file exists.
    for(unsigned mismatch=0;mismatch<3;++mismatch) {
        {ExclusiveSrw guard(history::lock);
         history::settings.root=mismatch==0?root:primary_root;
         history::settings.generation=mismatch==1?72:71;
         history::settings.mp3_separate_directory=mismatch!=2;}
        auto unmatched=request;PopulateDestinationPaths(unmatched);
        assert(unmatched.converted_path.empty());
        VerificationCache missing;ResetCounts();
        assert(ProbeSavedSong(unmatched,missing).empty()&&listings==2&&recording_opens==0);
    }
    {ExclusiveSrw guard(history::lock);
     history::settings.root=primary_root;history::settings.generation=71;history::settings.mp3_separate_directory=true;}
    // Primary recordings retain precedence and do not list the secondary folder.
    const auto primary=OutputPath(primary_root,catalog,L".flac",true,false);
    Write(primary,Audio(catalog));VerificationCache preferred;ResetCounts();
    assert(ProbeSavedSong(request,preferred)==primary&&listings==1&&recording_opens==1);
    assert(DeleteFileW(WindowsPath(primary).c_str()));
    const auto slash=converted.find_last_of(L'\\');
    const auto legacy=converted.substr(0,slash+1)+L"03 - "+converted.substr(slash+1);
    assert(MoveFileW(WindowsPath(converted).c_str(),WindowsPath(legacy).c_str()));
    VerificationCache alias;ResetCounts();
    assert(ProbeSavedSong(request,alias)==legacy&&listings==3&&recording_opens==1);
    assert(DeleteFileW(WindowsPath(legacy).c_str()));ResetCounts();
    assert(ProbeSavedSong(request,alias).empty()&&listings==3&&recording_opens==0);
    ResetCounts();assert(ProbeSavedSong(request,alias).empty()&&listings==0&&signature_checks==0);
    destination_enabled=false;
    {ExclusiveSrw guard(history::lock);history::settings=prior;}
    puts("PASS: Song finds verified separate-folder MP3s and aliases without a primary folder; primary recordings win, wrong IDs fail, and settings/cache guards retain bounded probes");
}
void PreferredPublication(const std::wstring& root) {
    const auto c=Song(L"Preferred publication");
    Media media;media.title=c.title;media.artist=media.album_artist=c.artist;media.album=c.album;
    media.track=c.track;media.duration=c.duration;media.playing=true;
    Heard heard;heard.media=media;heard.start=1;heard.finish=2;
    {ExclusiveSrw guard(history::lock);history::settings.aac=true;history::settings.metadata=false;}
    Capture incoming;incoming.aac=true; // Preferred recording short-circuits before muxing.
    for(const auto* extension:{L".flac",L".ogg"}) {
        const auto path=OutputPath(root,c,extension);
        Write(path,Audio(c,16,std::wstring(extension)==L".ogg"));
        ResetCounts();assert(Publish(incoming,heard,CaptureEpoch())==Publication::AlreadyPresent);
        // One planning read and one held revalidation before acknowledging the
        // completed source; a raced removal must never count as AlreadyPresent.
        assert(listings==1&&attribute_checks==0&&recording_opens==2);
        assert(DeleteFileW(WindowsPath(path).c_str()));
    }
}
std::unique_ptr<Capture> NativeCapture(Codec codec,unsigned vorbis_bitrate=0) {
    auto capture=std::make_unique<Capture>();capture->born=1;capture->finished=2;
    std::vector<uint8_t> source;
    if(codec==Codec::Flac) {
        source=recording_fixture::fixture();capture->lossless=true;capture->metadata=true;
        size_t audio=0;assert(ParseFlacMetadata(source,capture->flac,audio)==FlacParse::Valid);
        capture->flac_audio_offset=audio;capture->coverage.samples=capture->flac.total_samples;
        capture->coverage.frames=1;
    } else if(codec==Codec::Vorbis) {
        auto identification=recording_fixture::identification();
        for(unsigned byte=0;byte<4;++byte)identification[20+byte]=uint8_t(vorbis_bitrate>>(8*byte));
        source=recording_fixture::ogg_headers(identification,recording_fixture::setup());
        for(size_t at=0;at<source.size();) {
            const size_t header=27+source[at+26];size_t length=header;
            for(size_t index=at+27;index<at+header;++index)length+=source[index];
            const auto parsed=capture->stream.Push(source.data()+at,length);
            assert(parsed!=Result::Invalid&&parsed!=Result::Ignore);at+=length;
        }
        assert(capture->stream.complete);
    } else if(codec==Codec::Aac) {
        source=spac_fixture::stream();capture->aac=true;
        assert(capture->spac.Push(source.data(),source.size())==AacParse::Complete&&capture->spac.Complete());
    } else {
        source.assign(417*4,0);capture->mp3=true;
        for(size_t at=0;at<source.size();at+=417){source[at]=0xff;source[at+1]=0xfb;source[at+2]=0x90;}
        std::string error;assert(InspectMp3Source(source.data(),source.size(),capture->mp3_info,error));
    }
    assert(capture->data.Append(source.data(),source.size(),source.size()+65536));
    capture->bytes=source.size();
    if(capture->mp3) {
        assert(ValidateFinalCapture(*capture)==FinalCaptureValidation::Incomplete);
        // This uncounted source fixture represents an observed source end
        // corroborated by its bound episode duration.
        capture->mp3_source_closed=true;capture->mp3_bound_duration=capture->mp3_info.Duration();
        assert(ValidateFinalCapture(*capture)==FinalCaptureValidation::Valid);
    }
    return capture;
}
void NativePodcastPublication(const std::wstring& root) {
    enrich_identity=false;
    {ExclusiveSrw guard(history::lock);history::settings.root=root;history::settings.downloads=true;
     history::settings.ogg=true;history::settings.flac=true;history::settings.aac=true;
     history::settings.podcasts=true;history::settings.metadata=false;history::settings.lyrics=false;
     history::settings.music_folder=false;history::settings.track_number_in_filename=false;
     history::settings.convert_numbered_filenames=false;}
    unsigned index=0;
    for(const auto& format:kRecordingFormats) {
        auto capture=NativeCapture(format.codec);Media episode;episode.source=MediaSource::Spotify;
        episode.spotify_uri="spotify:episode:"+std::string(21,'0')+char('1'+index);
        episode.title=L"Native episode "+std::to_wstring(index);episode.album=L"Native Show";
        episode.artist=L"Publisher";episode.duration=capture->Duration();episode.playing=true;
        Heard heard{episode,1,2,unsigned(index+1)};const auto catalog=CatalogFor(episode);
        const auto path=OutputPath(root,catalog,format.extension,false);
        {ExclusiveSrw guard(history::lock);history::settings.podcasts=false;++history::settings.generation;}
        assert(Publish(*capture,heard,CaptureEpoch())==Publication::Cancelled&&
               GetFileAttributesW(WindowsPath(path).c_str())==INVALID_FILE_ATTRIBUTES);
        {ExclusiveSrw guard(history::lock);history::settings.podcasts=true;++history::settings.generation;
         if(format.codec==Codec::Flac)history::settings.flac=false;
         else if(format.codec==Codec::Vorbis)history::settings.ogg=false;
         else if(format.codec==Codec::Aac)history::settings.aac=false;}
        if(format.codec!=Codec::Mp3) {
            assert(Publish(*capture,heard,CaptureEpoch())==Publication::Cancelled);
            ExclusiveSrw guard(history::lock);
            if(format.codec==Codec::Flac)history::settings.flac=true;
            else if(format.codec==Codec::Vorbis)history::settings.ogg=true;
            else history::settings.aac=true;
            ++history::settings.generation;
        }
        assert(Publish(*capture,heard,CaptureEpoch())==Publication::Saved);
        RecordingFile saved;assert(ReadRecording(path,saved)&&saved.complete&&saved.owned&&
            saved.quality.codec==format.codec&&MatchesRecording(saved,catalog));
        assert(path.find(L"\\Podcasts\\Native Show\\")!=std::wstring::npos);
        assert(DeleteFileW(WindowsPath(path).c_str()));++index;
    }
    enrich_identity=true;
    puts("PASS: MP3/Ogg/FLAC/AAC episodes publish real native files only when media and source policies allow them");
}
void UnresolvedDuplicates(const std::wstring& root) {
    enrich_identity=false;
    {ExclusiveSrw guard(history::lock);history::settings.root=root;history::settings.metadata=false;
     history::settings.downloads=true;history::settings.flac=true;history::settings.music_folder=false;
     history::settings.track_number_in_filename=false;history::settings.convert_numbered_filenames=false;}
    struct Scenario {const wchar_t* title;const char* incoming;const char* existing;};
    for(const auto& scenario:{
        Scenario{L"Legacy occupant","spotify:track:AAAAAAAAAAAAAAAAAAAAAA",""},
        Scenario{L"Missing incoming ID","","spotify:track:BBBBBBBBBBBBBBBBBBBBBB"},
        Scenario{L"Both IDs missing","",""},
        Scenario{L"Malformed incoming ID","spotify:track:short",""},
        Scenario{L"Malformed existing ID","spotify:track:AAAAAAAAAAAAAAAAAAAAAA","spotify:track:short"}}) {
        auto c=Song(scenario.title);c.spotify_uri=scenario.incoming;
        const auto base=OutputPath(root,c,L".flac");
        auto prior=c;prior.spotify_uri=scenario.existing;prior.duration=3; // Same filename, different text identity.
        const auto original=Audio(prior);Write(base,original);
        const auto old_hash=ResolveRecordingDestination(base,c).path;
        assert(old_hash!=base&&!old_hash.empty());
        Media media;media.title=c.title;media.artist=media.album_artist=c.artist;media.album=c.album;
        media.track=c.track;media.duration=c.duration;media.spotify_uri=c.spotify_uri;
        auto publish=[&](unsigned bits=16) {
            const auto source=recording_fixture::fixture(44100,bits);Capture capture;
            capture.lossless=true;capture.metadata=true;capture.bytes=source.size();
            size_t offset=0;assert(ParseFlacMetadata(source,capture.flac,offset)==FlacParse::Valid);
            capture.coverage.samples=16;assert(capture.data.Append(source.data(),source.size(),1024*1024));
            Heard heard;heard.media=media;heard.start=1;heard.finish=2;
            return Publish(capture,heard,CaptureEpoch());
        };
        HANDLE held=CreateFileW(WindowsPath(base).c_str(),GENERIC_READ,0,nullptr,OPEN_EXISTING,0,nullptr);
        assert(held!=INVALID_HANDLE_VALUE&&publish()==Publication::RetryIO);CloseHandle(held);
        assert(publish()==Publication::Saved);
        std::vector<RecentDownload> recent;assert(ReadRecentDownloads(recent)&&!recent.empty());
        const auto saved=recent.front().path;
        assert(saved.rfind(root+L"\\Duplicates\\",0)==0); // RC6 creates old_hash in the album folder.
        assert(saved.find(ValidSpotifyTrackUri(c.spotify_uri)?L" [t-AAAAAAAAAA]":L" [no-id-")!=std::wstring::npos);
        assert(GetFileAttributesW(WindowsPath(old_hash).c_str())==INVALID_FILE_ATTRIBUTES);
        RecordingFile recording;assert(ReadRecording(base,recording)&&MatchesRecording(recording,prior));
        assert(ReadRecording(saved,recording)&&recording.complete&&MatchesRecording(recording,c));
        assert(publish()==Publication::AlreadyPresent&&publish(24)==Publication::Saved);
        assert(ReadRecording(saved,recording)&&recording.quality.bits==24&&MatchesRecording(recording,c));

        DestinationRequest request;request.catalog=c;request.serial=51;request.root=root;
        PopulateDestinationPaths(request);
        destination_enabled=true;request_serial=51;VerificationCache cache;
        assert(ProbeSavedSong(request,cache)==saved);destination_enabled=false;
        // Track-start conversion must find the same unresolved duplicate.
        const auto numbered=saved.substr(0,saved.find_last_of(L'\\')+1)+L"03 - "+saved.substr(saved.find_last_of(L'\\')+1);
        assert(MoveFileW(WindowsPath(saved).c_str(),WindowsPath(numbered).c_str()));
        {ExclusiveSrw guard(history::lock);history::settings.convert_numbered_filenames=true;}
        FilenameCheck check;check.catalog=c;check.settings=GetSettings();check.serial=filename_check_serial.load();
        ProcessFilenameCheck(check);
        assert(GetFileAttributesW(WindowsPath(numbered).c_str())==INVALID_FILE_ATTRIBUTES);
        assert(ReadRecording(saved,recording)&&recording.quality.bits==24);
        assert(FixtureBytes(base)==original); // Colliding audio/tags remain byte-for-byte intact.
        {ExclusiveSrw guard(history::lock);history::settings.convert_numbered_filenames=false;}
        if(c.spotify_uri.empty()) {
            // A later metadata heartbeat must find the old no-ID home rather
            // than publish a second file under the newly available track ID.
            media.spotify_uri="spotify:track:AAAAAAAAAAAAAAAAAAAAAA";
            assert(publish()==Publication::AlreadyPresent);
            assert(ReadRecording(saved,recording)&&recording.quality.bits==24);
            auto enriched=c;enriched.spotify_uri=media.spotify_uri;
            request.catalog=enriched;PopulateDestinationPaths(request);
            destination_enabled=true;cache={};assert(ProbeSavedSong(request,cache)==saved);destination_enabled=false;
            assert(MoveFileW(WindowsPath(saved).c_str(),WindowsPath(numbered).c_str()));
            {ExclusiveSrw guard(history::lock);history::settings.convert_numbered_filenames=true;}
            check.catalog=enriched;check.settings=GetSettings();ProcessFilenameCheck(check);
            assert(GetFileAttributesW(WindowsPath(numbered).c_str())==INVALID_FILE_ATTRIBUTES);
            assert(ReadRecording(saved,recording)&&recording.quality.bits==24);
            {ExclusiveSrw guard(history::lock);history::settings.convert_numbered_filenames=false;}
        }
        assert(DeleteFileW(WindowsPath(base).c_str()));
        assert(publish()==Publication::AlreadyPresent);
        destination_enabled=true;request_serial=51;cache={};
        assert(ProbeSavedSong(request,cache)==saved);destination_enabled=false;
        assert(MoveFileW(WindowsPath(saved).c_str(),WindowsPath(numbered).c_str()));
        {ExclusiveSrw guard(history::lock);history::settings.convert_numbered_filenames=true;}
        check.settings=GetSettings();ProcessFilenameCheck(check);
        assert(GetFileAttributesW(WindowsPath(numbered).c_str())==INVALID_FILE_ATTRIBUTES);
        assert(ReadRecording(saved,recording)&&recording.quality.bits==24);
        {ExclusiveSrw guard(history::lock);history::settings.convert_numbered_filenames=false;}
        assert(DeleteFileW(WindowsPath(saved).c_str()));
        if(ValidSpotifyTrackUri(c.spotify_uri)) {
            // A no-ID lookup alias must never become a new write target when
            // all valid-ID suffixes are occupied by other track identities.
            auto unrelated=c;unrelated.spotify_uri="spotify:track:BBBBBBBBBBBBBBBBBBBBBB";
            Write(base,Audio(unrelated));const auto occupied=DuplicateOutputPaths(root,c,L".flac");
            for(const auto& path:occupied)Write(path,Audio(unrelated));
            assert(publish()==Publication::RetryIO);
            auto unidentified=c;unidentified.spotify_uri.clear();
            assert(GetFileAttributesW(WindowsPath(DuplicateOutputPath(root,unidentified,L".flac")).c_str())==INVALID_FILE_ATTRIBUTES);
            for(const auto& path:occupied)assert(DeleteFileW(WindowsPath(path).c_str()));
            assert(DeleteFileW(WindowsPath(base).c_str()));
        }
    }
    enrich_identity=true;
}
void MusicLayoutFixture(const std::wstring& root,const std::wstring& option,const std::wstring& relative,
    const std::wstring& expected_number,const std::wstring& expected_template={}) {
    const auto settings_path=root.substr(0,root.find_last_of(L'\\'))+L"\\SpotifyHistory.ini";
    assert(settings_file::Write(settings_path,L"[To Disk]\r\nSave Location="+root+L"\r\n"+option,true));
    InitSettings(nullptr);
    assert(FlushSettings(5000));
    const auto settings=GetSettings();
    assert(settings.music_path_template==expected_template);
    const settings_file::Snapshot persisted(settings_path);
    const auto layout=settings_file::Find(persisted.text,L"MusicLayout");
    assert(persisted.readable && !layout.duplicate && layout.raw_value==expected_number);

    Media media;media.title=L"Layout song";media.artist=media.album_artist=L"Artist";
    media.album=L"Album";media.track=3;media.duration=1;media.playing=true;
    const auto catalog=CatalogFor(media,settings.music_layout,settings.music_path_template);
    const auto path=root+L"\\"+relative+L"Layout song.ogg";
    const auto bytes=Audio(catalog,16,true);
    const bool flat=UsesFlatMusicLayout(catalog);
    const auto number_at=path.find_last_of(L'\\')+1;
    assert(OutputPath(root,catalog,L".ogg",false,true)==(HasMusicPathTemplate(catalog)?path:path.substr(0,number_at)+L"03 - "+path.substr(number_at)));
    auto podcast=catalog;podcast.kind=MediaKind::Podcast;podcast.show=L"Show";
    assert(OutputPath(root,podcast,L".ogg")==root+L"\\Podcasts\\Show\\Layout song.ogg");
    if(HasMusicPathTemplate(catalog)&&catalog.path_template.find(L"{Year}")!=std::wstring::npos) {
        auto unknown=catalog;unknown.year=0;
        const auto old_path=OutputPath(root,unknown,L".ogg",false,settings.track_number_in_filename);
        Tags dated;dated.fields={{"HISTORY_SAVED_UTC","2024-03-10T12:00:00Z"}};
        std::vector<uint8_t> preserved;std::string error;
        assert(TagOgg(bytes,dated,preserved,error));
        Write(old_path,preserved);
        Heard prior;prior.media=media;prior.start=1;prior.finish=2;
        const auto replay=NativeCapture(Codec::Vorbis);
        assert(Publish(*replay,prior,CaptureEpoch())==Publication::AlreadyPresent);
        assert(FixtureBytes(old_path)==preserved&&GetFileAttributesW(WindowsPath(path).c_str())==INVALID_FILE_ATTRIBUTES);
        assert(DeleteFileW(WindowsPath(old_path).c_str()));
        const bool has_disc=catalog.path_template.find(L"{DiscNumber}")!=std::wstring::npos;
        if(catalog.path_template.find(L"{TrackNumber}")!=std::wstring::npos) {
            unknown.track=0;
            if(has_disc)unknown.disc=0;
            const auto unnumbered=OutputPath(root,unknown,L".ogg",false,settings.track_number_in_filename);
            Write(unnumbered,preserved);
            const auto enriched_replay=NativeCapture(Codec::Vorbis);
            assert(Publish(*enriched_replay,prior,CaptureEpoch())==Publication::AlreadyPresent);
            assert(FixtureBytes(unnumbered)==preserved&&DeleteFileW(WindowsPath(unnumbered).c_str()));
        }
        auto reuse_duplicate=[&](const Media& duplicate_media) {
            const auto current=CatalogFor(duplicate_media,settings.music_layout,settings.music_path_template);
            auto missing_year=current;missing_year.year=0;
            if(has_disc)missing_year.disc=0;
            auto other=current;other.spotify_uri.back()=other.spotify_uri.back()=='0'?'1':'0';
            const auto unrelated=Audio(other,16,true);
            const auto occupied=OutputPath(root,current,L".ogg",false,settings.track_number_in_filename);
            Write(occupied,unrelated);
            const auto old_duplicate=DuplicateOutputPath(root,missing_year,L".ogg",false,settings.track_number_in_filename);
            std::vector<uint8_t> original;assert(TagOgg(Audio(current,16,true),dated,original,error));
            Write(old_duplicate,original);
            const auto duplicate_replay=NativeCapture(Codec::Vorbis);
            Heard repeated;repeated.media=duplicate_media;repeated.start=1;repeated.finish=2;
            assert(Publish(*duplicate_replay,repeated,CaptureEpoch())==Publication::AlreadyPresent);
            assert(FixtureBytes(old_duplicate)==original&&FixtureBytes(occupied)==unrelated);
            assert(GetFileAttributesW(WindowsPath(DuplicateOutputPath(root,current,L".ogg",false,settings.track_number_in_filename)).c_str())==INVALID_FILE_ATTRIBUTES);
            assert(DeleteFileW(WindowsPath(old_duplicate).c_str())&&DeleteFileW(WindowsPath(occupied).c_str()));
        };
        reuse_duplicate(media);
        auto long_title=media;long_title.title=std::wstring(140,L'W');reuse_duplicate(long_title);
    }
    if(flat) {
        ResetCounts();
        PublicationDestinations destinations;
        const auto miss=NativeCapture(Codec::Vorbis);
        assert(ResolvePublicationDestinations(*miss,settings,catalog,miss->Encoding(),false,destinations)==DestinationFailure::None);
        assert(ResolvePublicationDestinations(*miss,settings,catalog,miss->Encoding(),true,destinations)==DestinationFailure::None);
        assert(listings==2&&attribute_checks==0&&recording_opens==0);
    }
    Write(path,bytes);

    const auto incoming=NativeCapture(Codec::Vorbis);
    Heard heard;heard.media=media;heard.start=1;heard.finish=2;
    ResetCounts();
    assert(Publish(*incoming,heard,CaptureEpoch())==Publication::AlreadyPresent);
    destination_event=CreateEventW(nullptr,FALSE,FALSE,nullptr);assert(destination_event);
    destination_enabled=true;
    PublishCurrentDestination(media,settings);
    assert(latest_request);
    VerificationCache cache;
    assert(ProbeSavedSong(*latest_request,cache)==path);
    destination_enabled=false;
    CloseHandle(destination_event);destination_event=nullptr;
    if(flat)assert(listings==2&&attribute_checks==0);

    assert(DeleteFileW(WindowsPath(path).c_str()));
    if(flat) {
        const auto old_name=path.substr(0,number_at)+L"3. "+path.substr(number_at);
        Tags tags;tags.fields={{"DESCRIPTION","https://open.spotify.com/track/"+catalog.spotify_uri.substr(14)}};
        std::vector<uint8_t> external;std::string error;
        assert(TagOgg(recording_fixture::ogg(),tags,external,error));
        Write(old_name,external);
        const auto existing=NativeCapture(Codec::Vorbis);
        assert(Publish(*existing,heard,CaptureEpoch())==Publication::AlreadyPresent);
        assert(FixtureBytes(old_name)==external);
        assert(GetFileAttributesW(WindowsPath(path).c_str())==INVALID_FILE_ATTRIBUTES);
        auto other=catalog;other.spotify_uri.back()=catalog.spotify_uri.back()=='0'?'1':'0';
        assert(ResolveRecordingDestination(path,other).state==RecordingDestinationState::Vacant);
        assert(DeleteFileW(WindowsPath(old_name).c_str()));
    }
    const auto updates_before=saved_playlist_updates.load();
    const auto low=NativeCapture(Codec::Vorbis,96000);
    assert(Publish(*low,heard,CaptureEpoch())==Publication::Saved);
    assert(saved_playlist_updates==updates_before+1);
    RecordingFile saved;
    assert(ReadRecording(path,saved)&&saved.complete&&saved.owned&&MatchesRecording(saved,catalog));
    assert(saved.quality.codec==Codec::Vorbis && saved.quality.bitrate==96000);

    std::wstring external_path;
    std::vector<uint8_t> external_bytes,owned_low;
    if(flat) {
        owned_low=FixtureBytes(path);
        external_path=path.substr(0,number_at)+L"3. "+path.substr(number_at);
        auto id=recording_fixture::identification();
        constexpr unsigned bitrate=160000;
        for(unsigned i=0;i<4;++i)id[20+i]=uint8_t(bitrate>>(i*8));
        Tags tags;tags.fields={{"DESCRIPTION","https://open.spotify.com/track/"+catalog.spotify_uri.substr(14)}};
        std::string error;
        assert(TagOgg(recording_fixture::ogg_headers(id,recording_fixture::setup()),tags,external_bytes,error));
        Write(external_path,external_bytes);
        RecordingFile legacy;
        assert(ReadRecording(external_path,legacy)&&legacy.complete&&!legacy.owned&&legacy.quality.bitrate==bitrate);
    }
    const auto high=NativeCapture(Codec::Vorbis,320000);
    assert(Publish(*high,heard,CaptureEpoch())==Publication::Saved);
    assert(saved_playlist_updates==updates_before+2);
    assert(ReadRecording(path,saved)&&saved.complete&&saved.owned&&MatchesRecording(saved,catalog));
    assert(saved.quality.codec==Codec::Vorbis && saved.quality.bitrate==320000);
    const auto lower_replay=NativeCapture(Codec::Vorbis,96000);
    assert(Publish(*lower_replay,heard,CaptureEpoch())==Publication::AlreadyPresent);
    assert(saved_playlist_updates==updates_before+2);
    assert(ReadRecording(path,saved)&&saved.quality.bitrate==320000);

    const auto lossless=NativeCapture(Codec::Flac);
    assert(Publish(*lossless,heard,CaptureEpoch())==Publication::Saved);
    assert(saved_playlist_updates==updates_before+3);
    const auto flac_path=path.substr(0,path.size()-4)+L".flac";
    assert(ReadRecording(flac_path,saved)&&saved.complete&&saved.owned&&MatchesRecording(saved,catalog));
    assert(saved.quality.codec==Codec::Flac && GetFileAttributesW(WindowsPath(path).c_str())==INVALID_FILE_ATTRIBUTES);
    if(!external_path.empty()) {
        assert(FixtureBytes(external_path)==external_bytes);
    }
    assert(DeleteFileW(WindowsPath(flac_path).c_str()));
    if(flat) {
        const auto duplicate=DuplicateOutputPath(root,catalog,L".ogg",false,settings.track_number_in_filename);
        Write(duplicate,owned_low);
        const auto upgrade=NativeCapture(Codec::Vorbis,320000);
        assert(Publish(*upgrade,heard,CaptureEpoch())==Publication::Saved);
        assert(ReadRecording(duplicate,saved)&&saved.owned&&saved.quality.bitrate==320000);
        const auto replace=NativeCapture(Codec::Flac);
        assert(Publish(*replace,heard,CaptureEpoch())==Publication::Saved);
        const auto duplicate_flac=DuplicateOutputPath(root,catalog,L".flac",false,settings.track_number_in_filename);
        assert(ReadRecording(duplicate_flac,saved)&&saved.owned&&saved.quality.codec==Codec::Flac);
        assert(GetFileAttributesW(WindowsPath(duplicate).c_str())==INVALID_FILE_ATTRIBUTES);
        assert(GetFileAttributesW(WindowsPath(path).c_str())==INVALID_FILE_ATTRIBUTES);
        assert(GetFileAttributesW(WindowsPath(flac_path).c_str())==INVALID_FILE_ATTRIBUTES);
        assert(FixtureBytes(external_path)==external_bytes);
        assert(DeleteFileW(WindowsPath(external_path).c_str())&&DeleteFileW(WindowsPath(duplicate_flac).c_str()));
    }
    assert(DeleteFileW(settings_path.c_str()));
}
void StableArtistFolder(const std::wstring& root) {
    Media media;media.title=L"Collaborative track";media.artist=media.album_artist=L"Artist";
    media.album=L"Album";media.track=3;media.duration=1;media.playing=true;
    const auto catalog=CatalogFor(media);
    assert(catalog.artist==L"Artist; Guest"&&catalog.folder_artist==L"Artist");
    auto original=catalog;original.artist=L"Artist";original.folder_artist.clear();
    const auto title=OutputPath(root,catalog,L".flac");
    assert(title==OutputPath(root,original,L".flac"));
    auto drifted=catalog;drifted.folder_artist.clear();
    const auto wrong_folder=OutputPath(root,drifted,L".flac");assert(wrong_folder!=title);
    const auto slash=title.find_last_of(L'\\');const auto old=title.substr(0,slash+1)+L"03 - "+title.substr(slash+1);
    Write(old,Audio(original));
    {ExclusiveSrw guard(history::lock);history::settings.root=root;history::settings.convert_numbered_filenames=true;
     history::settings.track_number_in_filename=false;history::settings.metadata=false;history::settings.generation=7;}
    FilenameCheck check;check.catalog=catalog;check.settings=GetSettings();check.serial=filename_check_serial.load();
    ResetCounts();ProcessFilenameCheck(check);assert(listings==2); // Each of the two exact artist folders is listed once.
    assert(GetFileAttributesW(WindowsPath(old).c_str())==INVALID_FILE_ATTRIBUTES);
    RecordingFile saved;assert(ReadRecording(title,saved)&&saved.complete&&MatchesRecording(saved,catalog));
    auto tagged_catalog=catalog;tagged_catalog.spotify_album_uri="spotify:album:0000000000000000000002";
    Tags identity;ApplyCatalogIdentity(identity,tagged_catalog);
    assert(std::find(identity.fields.begin(),identity.fields.end(),std::make_pair(std::string("ALBUMARTIST"),std::string("Artist; Guest")))!=identity.fields.end());
    assert(std::find(identity.fields.begin(),identity.fields.end(),std::make_pair(std::string("SPOTIFY_ALBUM_URI"),tagged_catalog.spotify_album_uri))!=identity.fields.end());
    Capture incoming;incoming.lossless=true;incoming.flac.rate=44100;incoming.flac.channels=2;incoming.flac.bits=16;
    Heard heard;heard.media=media;heard.start=1;heard.finish=2;
    assert(Publish(incoming,heard,CaptureEpoch())==Publication::AlreadyPresent);
    assert(GetFileAttributesW(WindowsPath(wrong_folder).c_str())==INVALID_FILE_ATTRIBUTES);
    // A recording already saved under enriched artist names is still found;
    // existing higher quality wins across both known folders without copying.
    const auto alternate_old=wrong_folder.substr(0,wrong_folder.find_last_of(L'\\')+1)+L"03 - "+wrong_folder.substr(wrong_folder.find_last_of(L'\\')+1);
    Write(alternate_old,Audio(catalog,24));
    ResetCounts();ProcessFilenameCheck(check);assert(listings==2);
    assert(GetFileAttributesW(WindowsPath(alternate_old).c_str())==INVALID_FILE_ATTRIBUTES);
    assert(ReadRecording(wrong_folder,saved)&&saved.quality.bits==24);
    assert(DeleteFileW(WindowsPath(title).c_str()));
    assert(Publish(incoming,heard,CaptureEpoch())==Publication::AlreadyPresent);
    assert(GetFileAttributesW(WindowsPath(title).c_str())==INVALID_FILE_ATTRIBUTES);
    assert(ReadRecording(wrong_folder,saved)&&saved.quality.bits==24);
    assert(DeleteFileW(WindowsPath(wrong_folder).c_str()));
}
}
namespace history {
std::uint64_t MetadataRevision(){return 0;}
void RetainMetadata(Media&) {}
bool ReadCurrentItemMedia(Media&){return false;}
std::string ReadClientPlaybackQuality(const Media&){return {};}
void EnrichCatalog(const Media& media,Catalog& c){
    c.year=2024;
    c.disc=2;std::string id(22,'0');if(!media.title.empty())id.back()=char('0'+(media.title.front()%10));
    if(enrich_identity)c.spotify_uri="spotify:track:"+id;
    if(media.title==L"Collaborative track")c.artist=L"Artist; Guest";
}
void EnrichTags(const Media&,Tags&) {}
}
int wmain(int argc,wchar_t** argv) {
    wchar_t executable[32768];assert(GetModuleFileNameW(nullptr,executable,32768));
    const std::wstring exe=executable,root=exe.substr(0,exe.find_last_of(L'\\'))+L"\\Music-\u97f3\u697d";
    history::log_level_value=0;
    if(argc==2&&std::wstring(argv[1])==L"--saved-date-replay") {SavedDateReplay(root);return 0;}
    if(argc==2&&std::wstring(argv[1]).rfind(L"--layout-",0)==0) {
        const auto mode=std::wstring(argv[1]).substr(9);
        const std::wstring organized=L"Music\\Artists\\Artist\\Album\\";
        if(mode.rfind(L"template",0)==0) {
            const bool flat_template=mode==L"template-flat";
            const bool invalid=mode==L"template-invalid",duplicate=mode==L"template-duplicate";
            const bool disabled=mode==L"template-disabled",empty=mode==L"template-empty",broken=mode==L"template-broken-quotes";
            const bool disc_template=mode==L"template-disc";
            const auto pattern=flat_template?L"{Year} - {Artist} - {Title}":
                disc_template?L"{AlbumArtist}/{Year} - {Album}/Disc {DiscNumber}/{TrackNumber} - {Title}":
                L"{AlbumArtist}/{Year} - {Album}/{TrackNumber} - {Title}";
            const std::wstring selected=invalid?L"../{Title}":empty?L"":pattern;
            std::wstring option=disabled?L"MusicLayout=0\r\n":L"MusicLayout=4\r\n";
            if(mode!=L"template-missing")option+=L"MusicPathTemplate="+
                (mode==L"template-unquoted"?selected:L"\""+selected+(broken?L"":L"\""))+L"\r\n";
            if(duplicate)option+=L"MusicPathTemplate=\"{Title}\"\r\n";
            const bool active=!invalid&&!duplicate&&!disabled&&!empty&&!broken;
            if(active)option+=L"TrackNumberInFilename=1\r\nConvertNumberedFilenames=1\r\n";
            MusicLayoutFixture(root,option,!active?organized:flat_template?L"2024 - Artist - ":
                disc_template?L"Artist\\2024 - Album\\Disc 02\\03 - ":L"Artist\\2024 - Album\\03 - ",
                disabled?L"0":L"4",active?std::wstring(pattern):std::wstring{});
            puts("PASS: INI path template, numbering override, existing reuse, Ogg bitrate and FLAC upgrades");
            return 0;
        }
        const bool flat=mode==L"flat"||mode==L"flat-legacy";
        const std::wstring number=flat?L"2":mode==L"flat-artist"?L"3":mode==L"artist-album"?L"1":L"0";
        const auto option=mode==L"duplicate"?L"MusicLayout=2\r\nMusicLayout=3\r\n":
            mode==L"missing"?L"":L"MusicLayout="+(mode==L"flat-legacy"?L"flat":mode==L"invalid"?L"9":number)+L"\r\n";
        MusicLayoutFixture(root,option,flat?L"":mode==L"flat-artist"?L"Artist - ":
            mode==L"artist-album"?L"Artist\\Album\\":organized,number);
        puts("PASS: INI music layout, existing recording lookup, Ogg bitrate and FLAC upgrades");
        return 0;
    }
    if(argc==2&&std::wstring(argv[1])==L"--duplicate-routing") {
        UnresolvedDuplicates(root);
        puts("PASS: unresolved collisions stay in Duplicates; missing IDs are named; replay, upgrades, Song and conversion reuse the same file");
        return 0;
    }
    if(argc==2&&std::wstring(argv[1])==L"--song-cache") {
        MenuLookup(root);ConvertedMenuLookup(root);StableArtistFolder(root);
        puts("PASS: verified Song cache avoids directory listings; misses back off; refresh bypasses cooldown; enriched artist tags retain stable folder lookup, prefix conversion and equal-quality reuse");
        return 0;
    }
    Lookups(root);Conversion(root);SavedDateReplay(root);MenuLookup(root);ConvertedMenuLookup(root);PreferredPublication(root);NativePodcastPublication(root);StableArtistFolder(root);UnresolvedDuplicates(root);
    puts("PASS: one directory listing per lookup across formats; only listed recordings inspected; collision/best-quality reuse, casefold, recovery, blocked/partial/bounded enumeration, conversion and menu cache");
    return 0;
}
