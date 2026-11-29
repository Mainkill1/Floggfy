// Combined AAC gate: core parser/container tests plus actual hook/Windows
// publication integration. Runtime never invokes Spotify internals.
#include "../native/media/audio_history.cpp"
#include "../native/tooling/history_settings.cpp"
#include "spac_fixture.h"
#include "recording_fixture.h"
#include "artwork_fixture.h"
#include <cassert>
#include <fstream>
int RunSpacStreamTests();
int RunAacContainerTests();
int RunMediaSnapshotTests();
namespace {
bool extra_metadata=false;
std::vector<uint8_t> Read(const std::wstring& path) {
    history::settings_file::Handle file(CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,0,nullptr));
    assert(file.value!=INVALID_HANDLE_VALUE);const auto size=GetFileSize(file.value,nullptr);assert(size!=INVALID_FILE_SIZE);
    std::vector<uint8_t> bytes(size);DWORD count=0;assert(ReadFile(file.value,bytes.data(),size,&count,nullptr)&&count==size);return bytes;
}
void Write(const std::wstring& path,const std::vector<uint8_t>& bytes) {
    history::settings_file::Handle file(CreateFileW(path.c_str(),GENERIC_WRITE,0,nullptr,CREATE_ALWAYS,0,nullptr));
    assert(file.value!=INVALID_HANDLE_VALUE);DWORD count=0;
    assert(WriteFile(file.value,bytes.data(),DWORD(bytes.size()),&count,nullptr)&&count==bytes.size());
}
std::string Field(const Tags& tags,const char* key) {
    for(const auto& field:tags.fields)if(field.first==key)return field.second;
    return {};
}
void* NativeUniversalDecode(void*,void* result,decoded_output::Span*,decoded_output::Span* encoded,bool) {
    encoded->data=static_cast<unsigned char*>(encoded->data)+encoded->size;
    encoded->size=0;SetLastError(7654);return result;
}
std::unique_ptr<Capture> CaptureAac(const std::vector<uint8_t>& source,unsigned worker_epoch) {
    const auto previous=original_decoded_process;
    const auto previous_target=decoded_sink_target;
    original_decoded_process=NativeUniversalDecode;
    decoded_sink_target=reinterpret_cast<void*>(1);
    ResetDecoderInputs();
    CaptureBuffers buffers;PlaybackQualityTracker quality;
    auto* context=reinterpret_cast<void*>(0x1230);
    for(size_t offset=0;offset<source.size();) {
        const auto amount=std::min(size_t(17),source.size()-offset);
        decoded_output::Span decoded{},encoded{const_cast<unsigned char*>(source.data()+offset),amount};
        assert(DecodedSinkHook(context,context,&decoded,&encoded,false)==context&&GetLastError()==7654);
        offset+=amount;Slot observed{};
        while(Pop(observed))ProcessCaptureEvent(observed,buffers,quality,false,true,worker_epoch);
    }
    original_decoded_process=previous;decoded_sink_target=previous_target;
    ResetDecoderInputs();
    assert(buffers.active.empty());
    if(buffers.ready.empty())return {};
    assert(buffers.ready.size()==1&&buffers.ready[0]->spac.Complete());
    assert(buffers.ready[0]->decoder_owner==reinterpret_cast<uintptr_t>(context));
    return std::move(buffers.ready[0]);
}
std::unique_ptr<Capture> Captured(const std::vector<uint8_t>& source) {
    auto capture=CaptureAac(source,CaptureEpoch());assert(capture);return capture;
}
std::vector<uint8_t> UniversalMp3Fixture() {
    std::vector<uint8_t> bytes(10+4*417,0);std::memcpy(bytes.data(),"ID3",3);bytes[3]=4;
    for(size_t at=10;at<bytes.size();at+=417){bytes[at]=0xff;bytes[at+1]=0xfb;bytes[at+2]=0x90;}
    std::memcpy(bytes.data()+46,"Xing",4);bytes[53]=1;bytes[57]=3;return bytes;
}
void TestUniversalCapture() {
    const auto saved=original_decoded_process;original_decoded_process=NativeUniversalDecode;
    decoded_sink_target=reinterpret_cast<void*>(1);
    const std::vector<std::vector<uint8_t>> sources={spac_fixture::stream(29,true),
        recording_fixture::fixture(),recording_fixture::ogg(),UniversalMp3Fixture()};
    const auto context=reinterpret_cast<void*>(0x4560);
    const auto drain=[&](CaptureBuffers& buffers) {
        PlaybackQualityTracker quality;Slot slot{};
        while(Pop(slot))ProcessCaptureEvent(slot,buffers,quality,false,true,CaptureEpoch());
    };
    const auto feed=[&](const std::vector<uint8_t>& source,size_t chunk,CaptureBuffers* buffers) {
        for(size_t offset=0;offset<source.size();) {
            const auto amount=std::min(chunk,source.size()-offset);
            decoded_output::Span decoded{},encoded{const_cast<unsigned char*>(source.data()+offset),amount};
            assert(DecodedSinkHook(context,context,&decoded,&encoded,false)==context&&GetLastError()==7654);
            offset+=amount;if(buffers)drain(*buffers);
        }
    };
    for(const auto chunk:{size_t(1),size_t(17),size_t(65536)})for(const auto& source:sources) {
        CaptureBuffers buffers;ResetDecoderInputs();
        feed(source,chunk,&buffers);
        assert(buffers.ready.size()==1&&buffers.active.empty()&&buffers.ogg_active.empty());
        assert(buffers.ready[0]->decoder_owner==reinterpret_cast<uintptr_t>(context));
        assert(ValidateFinalCapture(*buffers.ready[0])==FinalCaptureValidation::Valid);
    }
    // Native playback changes may precede the worker draining the old bytes.
    // Both complete recordings must survive that ordinary FIFO ordering.
    {
        CaptureBuffers buffers;ResetDecoderInputs();std::array<unsigned char,16> id{};id[0]=1;
        QueuePlaybackBoundary(reinterpret_cast<uintptr_t>(context),CaptureEpoch(),id,Now());
        feed(sources[0],65536,nullptr);id[0]=2;
        QueuePlaybackBoundary(reinterpret_cast<uintptr_t>(context),CaptureEpoch(),id,Now());
        feed(sources[0],65536,nullptr);drain(buffers);
        assert(buffers.ready.size()==2);
    }
    // A prefetched stream already owns its header when Spotify replaces the
    // previous song's playback ID. The same compressed stream must finish.
    const auto continue_after_boundary=[&](const std::vector<uint8_t>& source,size_t split) {
        CaptureBuffers buffers;ResetDecoderInputs();std::array<unsigned char,16> id{};id[0]=1;
        QueuePlaybackBoundary(reinterpret_cast<uintptr_t>(context),CaptureEpoch(),id,Now());
        feed(std::vector<uint8_t>(source.begin(),source.begin()+split),17,&buffers);
        assert(buffers.ready.empty());
        if(split>=4)assert(!buffers.active.empty()||!buffers.ogg_active.empty());
        id[0]=2;
        QueuePlaybackBoundary(reinterpret_cast<uintptr_t>(context),CaptureEpoch(),id,Now());
        feed(std::vector<uint8_t>(source.begin()+split,source.end()),1,&buffers);
        assert(buffers.ready.size()==1&&buffers.active.empty()&&buffers.ogg_active.empty());
        const auto& capture=*buffers.ready[0];
        assert(!capture.ambiguous&&ValidateFinalCapture(capture)==FinalCaptureValidation::Valid);
        assert(capture.data.size()==source.size());
        for(size_t i=0;i<source.size();++i)assert(capture.data[i]==source[i]);
    };
    for(const auto index:{1u,0u,2u})continue_after_boundary(sources[index],sources[index].size()/2);
    continue_after_boundary(sources[0],spac_fixture::page(true,0,{spac_fixture::config(29)}).size());
    // The playback ID may arrive even before the first header is complete.
    continue_after_boundary(sources[1],1);
    // A genuine new header at the same ID boundary still replaces the old
    // incomplete stream. Split the header so the decision waits for it.
    for(const auto split:{size_t(1),sources[1].size()-5}) {
        const auto& source=sources[1];
        CaptureBuffers buffers;ResetDecoderInputs();std::array<unsigned char,16> id{};id[0]=1;
        QueuePlaybackBoundary(reinterpret_cast<uintptr_t>(context),CaptureEpoch(),id,Now());
        feed(std::vector<uint8_t>(source.begin(),source.begin()+split),17,&buffers);
        id[0]=2;
        QueuePlaybackBoundary(reinterpret_cast<uintptr_t>(context),CaptureEpoch(),id,Now());
        feed(source,1,&buffers);
        assert(std::count_if(buffers.ready.begin(),buffers.ready.end(),[](const auto& c){
            return !c->ambiguous&&ValidateFinalCapture(*c)==FinalCaptureValidation::Valid;
        })==1&&buffers.active.empty());
    }
    // A replacement Ogg BOS can arrive while a prior page is unfinished.
    // Also retain support for a replacement MP3 source without an ID3 tag.
    for(const bool ogg:{true,false}) {
        const auto& source=sources[ogg?2:1];
        const auto split=ogg?size_t(60):source.size()-5;
        CaptureBuffers buffers;ResetDecoderInputs();std::array<unsigned char,16> id{};id[0]=1;
        QueuePlaybackBoundary(reinterpret_cast<uintptr_t>(context),CaptureEpoch(),id,Now());
        feed(std::vector<uint8_t>(source.begin(),source.begin()+split),17,&buffers);
        id[0]=2;
        QueuePlaybackBoundary(reinterpret_cast<uintptr_t>(context),CaptureEpoch(),id,Now());
        const auto replacement=ogg?sources[2]:std::vector<uint8_t>(sources[3].begin()+10,sources[3].end());
        feed(replacement,1,&buffers);
        assert(std::count_if(buffers.ready.begin(),buffers.ready.end(),[](const auto& c){
            return !c->ambiguous&&ValidateFinalCapture(*c)==FinalCaptureValidation::Valid;
        })==1&&buffers.active.empty()&&buffers.ogg_active.empty());
    }
    // A freed/reused decoder address can next host any of the supported codecs.
    {
        CaptureBuffers buffers;ResetDecoderInputs();
        for(const auto index:{3u,3u,0u,0u,1u,1u,2u,2u,0u})feed(sources[index],17,&buffers);
        assert(buffers.ready.size()==9);
        for(const auto& capture:buffers.ready)assert(ValidateFinalCapture(*capture)==FinalCaptureValidation::Valid);
    }
    {
        CaptureBuffers buffers;ResetDecoderInputs();auto joined=sources[2];
        joined.insert(joined.end(),sources[2].begin(),sources[2].end());
        feed(joined,sources[2].size()+17,&buffers);assert(buffers.ready.size()==2);
    }
    {
        CaptureBuffers buffers;ResetDecoderInputs();ResetCaptureQueueLosses();
        const auto prior_limit=memory_limit;memory_limit=0;feed(sources[0],17,&buffers);
        memory_limit=prior_limit;feed(sources[0],17,&buffers);
        assert(buffers.ready.empty()&&buffers.active.empty());
        const auto loss=TakeCaptureQueueLosses();assert(loss.count);ApplyCaptureQueueLosses(buffers,loss,Now());
        ResetDecoderInputs();ResetCaptureQueueLosses();
    }
    {
        CaptureBuffers buffers;ResetDecoderInputs();auto joined=sources[3];
        joined.insert(joined.end(),sources[3].begin(),sources[3].end());
        feed(joined,sources[3].size()+900,&buffers);assert(buffers.ready.size()==2&&buffers.active.empty());
    }
    {
        CaptureBuffers buffers;ResetDecoderInputs();std::array<unsigned char,16> id{};id[0]=1;
        QueuePlaybackBoundary(reinterpret_cast<uintptr_t>(context),CaptureEpoch(),id,Now());
        auto partial=sources[3];partial.resize(partial.size()/2);feed(partial,17,&buffers);
        id[0]=2;QueuePlaybackBoundary(reinterpret_cast<uintptr_t>(context),CaptureEpoch(),id,Now());
        feed(sources[0],17,&buffers);
        assert(std::count_if(buffers.ready.begin(),buffers.ready.end(),[](const auto& c){return c->aac&&c->spac.Complete();})==1);
        feed(sources[3],17,&buffers);
        assert(std::count_if(buffers.ready.begin(),buffers.ready.end(),[](const auto& c){return c->mp3&&c->mp3_info.DeclaredComplete();})==1);
    }
    {
        CaptureBuffers buffers;ResetDecoderInputs();std::array<unsigned char,16> id{};id[0]=1;
        QueuePlaybackBoundary(reinterpret_cast<uintptr_t>(context),CaptureEpoch(),id,Now());
        feed(std::vector<uint8_t>(sources[3].begin(),sources[3].begin()+300),17,&buffers);
        id[0]=2;QueuePlaybackBoundary(reinterpret_cast<uintptr_t>(context),CaptureEpoch(),id,Now());
        feed(std::vector<uint8_t>(sources[3].begin()+300,sources[3].end()),17,&buffers);
        feed(sources[3],17,&buffers);
        assert(buffers.ready.size()==2&&buffers.active.empty());
        for(const auto& c:buffers.ready)assert(ValidateFinalCapture(*c)==FinalCaptureValidation::Valid);
    }
    // Quality display must observe a fresh FLAC header even while saving is off
    // and no playback identity is available, including a byte-at-a-time header.
    {
        assert(SetFlac(false));CaptureBuffers buffers;PlaybackQualityTracker quality;
        for(unsigned n=0;n<2;++n) {
            const auto rate=n?48000u:44100u;const double time=100+10*n;
            const auto key=std::to_string(n);quality.Media(key,L"Quality",0,16./rate,time);
            const auto source=recording_fixture::fixture(rate,n?24:16);
            Slot slot{};slot.kind=AudioEventKind::EncodedBytes;slot.context=0x4560;
            slot.epoch=CaptureEpoch();slot.time=time;slot.input_generation=1;slot.length=1;
            for(auto byte:source){slot.bytes[0]=byte;ProcessCaptureEvent(slot,buffers,quality,true,true,CaptureEpoch());}
            quality.Media(key,L"Quality",0,16./rate,time+2);
            assert(quality.Snapshot().rate==rate&&buffers.ready.empty()&&buffers.active.empty());
        }
        assert(SetFlac(true));
    }
    // Midstream attachment, damaged CRC and truncated input never pass validation.
    for(auto source:sources) {
        CaptureBuffers buffers;ResetDecoderInputs();source.resize(source.size()/2);feed(source,17,&buffers);
        assert(buffers.ready.empty());
    }
    {
        CaptureBuffers buffers;ResetDecoderInputs();auto source=sources[0];source.back()^=1;feed(source,17,&buffers);
        assert(buffers.ready.empty());
    }
    // A full queue must quarantine already queued fragments of the same stream.
    {
        CaptureBuffers buffers;ResetDecoderInputs();ResetCaptureQueueLosses();
        feed(sources[0],17,nullptr);
        while(count<capacity)PushEncodedSlotLocked(0x9990,AudioEventKind::Mp3Bytes,nullptr,0,Now(),CaptureEpoch(),1);
        feed(sources[0],17,nullptr);
        const auto loss=TakeCaptureQueueLosses();assert(loss.count);
        ApplyCaptureQueueLosses(buffers,loss,Now());
        drain(buffers);assert(buffers.ready.empty()&&buffers.active.empty());
        head=tail=count=0;ResetCaptureQueueLosses();
    }
    decoded_sink_target=nullptr;original_decoded_process=saved;ResetDecoderInputs();
    puts("PASS: one shared capture hook preserves all four formats, fragmented headers/pages, reused contexts, FIFO generations, MP3 continuations, quality-only observation and loss/budget rejection");
}
void TestPipeline(const std::wstring& root) {
    const auto source=spac_fixture::stream(29,true);
    auto capture=Captured(source);
    assert(ValidateFinalCapture(*capture)==FinalCaptureValidation::Valid);
    auto inconsistent=Captured(source);++inconsistent->spac.info.total_samples;
    assert(ValidateFinalCapture(*inconsistent)==FinalCaptureValidation::Invalid);
    Heard heard;heard.media.title=L"Native AAC";heard.media.artist=L"Artist";heard.media.album=L"Album";
    heard.media.spotify_uri="spotify:track:AAAAAAAAAAAAAAAAAAAAAA";
    heard.media.duration=capture->Duration();heard.start=capture->born;heard.finish=heard.start+heard.media.duration;heard.generation=1;
    const auto catalog=CatalogFor(heard.media);const auto path=OutputPath(root,catalog,L".m4a",false);
    assert(Publish(*capture,heard,CaptureEpoch())==Publication::Saved);
    RecordingFile inspected;assert(ReadRecording(path,inspected)&&inspected.complete&&inspected.owned&&MatchesRecording(inspected,catalog));
    assert(inspected.quality.codec==Codec::Aac&&!inspected.has_artwork&&Field(inspected.tags,"TITLE")=="Native AAC");
    auto before=Read(path);const auto old=capture->Encoding();
    assert(!HigherQuality(old,old));
    capture=Captured(source);assert(Publish(*capture,heard,CaptureEpoch())==Publication::AlreadyPresent&&Read(path)==before);
    std::vector<RecentDownload> recent;assert(ReadRecentDownloads(recent)&&recent.size()==1&&recent[0].path==path);
    extra_metadata=true;assert(SetUpdateExistingMetadata(false));
    assert(Publish(*capture,heard,CaptureEpoch())==Publication::AlreadyPresent&&Read(path)==before);
    assert(SetUpdateExistingMetadata(true));
    assert(Publish(*capture,heard,CaptureEpoch())==Publication::AlreadyPresent);
    assert(ReadRecording(path,inspected)&&inspected.complete&&Field(inspected.tags,"LYRICS")=="[00:01.000]Synthetic words"&&inspected.has_artwork);
    assert(Field(inspected.tags,"GENRE")=="Rock");before=Read(path);
    assert(Publish(*capture,heard,CaptureEpoch())==Publication::AlreadyPresent&&Read(path)==before);
    assert(ReadRecentDownloads(recent)&&recent.size()==1); // Enrichment adds no download row.
    extra_metadata=false;
    // Prefer the same recording already saved as lossless; never create a low
    // quality AAC counterpart or overwrite the existing FLAC.
    assert(DeleteFileW(path.c_str())&&SetUpdateExistingMetadata(false));
    const auto flac=OutputPath(root,catalog,L".flac",false);
    Tags tags;tags.fields={{"TITLE","Native AAC"},{"ARTIST","Artist"},{"ALBUM","Album"},{"SPOTIFY_URI",catalog.spotify_uri},
        {"HISTORY_COMPLETE_LISTEN","1"},{"HISTORY_CAPTURE","native compressed FLAC input"}};
    std::vector<uint8_t> high;std::string error;assert(TagFlac(recording_fixture::fixture(),tags,high,error));Write(flac,high);
    const auto resolved=ResolveRecordingDestination(flac,catalog);
    assert(resolved.state==RecordingDestinationState::Existing && resolved.path==flac &&
        resolved.recording.complete && resolved.recording.quality.codec==Codec::Flac);
    // A sharing violation is unknown, never evidence that the preferred file
    // is absent. Do not create an AAC counterpart while this file is locked.
    HANDLE locked=CreateFileW(flac.c_str(),GENERIC_READ,0,nullptr,OPEN_EXISTING,0,nullptr);
    assert(locked!=INVALID_HANDLE_VALUE);
    assert(ResolveRecordingDestination(flac,catalog).state==RecordingDestinationState::Blocked);
    assert(Publish(*capture,heard,CaptureEpoch())==Publication::RetryIO &&
        GetFileAttributesW(path.c_str())==INVALID_FILE_ATTRIBUTES);
    CloseHandle(locked);
    assert(Publish(*capture,heard,CaptureEpoch())==Publication::AlreadyPresent&&Read(flac)==high&&GetFileAttributesW(path.c_str())==INVALID_FILE_ATTRIBUTES);
    // Interrupted-upgrade backups retain the same uncertainty guarantee. Check
    // both ordinary and deterministic suffixed backup names.
    const auto backup=flac+L".previous";
    assert(MoveFileW(flac.c_str(),backup.c_str()));
    locked=CreateFileW(backup.c_str(),GENERIC_READ,0,nullptr,OPEN_EXISTING,0,nullptr);
    assert(locked!=INVALID_HANDLE_VALUE);
    assert(Publish(*capture,heard,CaptureEpoch())==Publication::RetryIO &&
        GetFileAttributesW(path.c_str())==INVALID_FILE_ATTRIBUTES);
    CloseHandle(locked);
    assert(Publish(*capture,heard,CaptureEpoch())==Publication::AlreadyPresent && Read(flac)==high &&
        GetFileAttributesW(backup.c_str())==INVALID_FILE_ATTRIBUTES);
    assert(DeleteFileW(flac.c_str()));
    auto unrelated_tags=tags;
    for(auto& field:unrelated_tags.fields)if(field.first=="SPOTIFY_URI")field.second="spotify:track:BBBBBBBBBBBBBBBBBBBBBB";
    std::vector<uint8_t> other_flac;assert(TagFlac(recording_fixture::fixture(),unrelated_tags,other_flac,error));
    Write(flac,other_flac);
    const auto flac_suffix=ResolveRecordingDestination(flac,catalog);
    assert(flac_suffix.state==RecordingDestinationState::Vacant && flac_suffix.path!=flac);
    Write(flac_suffix.path,high);assert(DeleteFileW(flac.c_str()));
    locked=CreateFileW(flac_suffix.path.c_str(),GENERIC_READ,0,nullptr,OPEN_EXISTING,0,nullptr);
    assert(locked!=INVALID_HANDLE_VALUE);
    assert(Publish(*capture,heard,CaptureEpoch())==Publication::RetryIO &&
        GetFileAttributesW(path.c_str())==INVALID_FILE_ATTRIBUTES);
    CloseHandle(locked);
    const auto suffix_backup=flac_suffix.path+L".previous";
    assert(MoveFileW(flac_suffix.path.c_str(),suffix_backup.c_str()));
    locked=CreateFileW(suffix_backup.c_str(),GENERIC_READ,0,nullptr,OPEN_EXISTING,0,nullptr);
    assert(locked!=INVALID_HANDLE_VALUE);
    assert(Publish(*capture,heard,CaptureEpoch())==Publication::RetryIO &&
        GetFileAttributesW(path.c_str())==INVALID_FILE_ATTRIBUTES);
    CloseHandle(locked);
    const auto reused=ResolveRecordingDestination(flac,catalog);
    assert(reused.state==RecordingDestinationState::Existing && reused.path==flac_suffix.path && reused.recording.complete);
    assert(Publish(*capture,heard,CaptureEpoch())==Publication::AlreadyPresent && Read(flac_suffix.path)==high &&
        GetFileAttributesW(flac.c_str())==INVALID_FILE_ATTRIBUTES && GetFileAttributesW(path.c_str())==INVALID_FILE_ATTRIBUTES);
    assert(DeleteFileW(flac_suffix.path.c_str()));
    // Apply the same fail-closed rule to a locked Vorbis candidate even when
    // there is no FLAC, and reuse the verified collision suffix after deletion.
    const auto ogg=OutputPath(root,catalog,L".ogg",false);
    tags.fields.back()={"HISTORY_CAPTURE","native compressed Ogg pages"};
    std::vector<uint8_t> vorbis;
    assert(TagOgg(recording_fixture::ogg(),tags,vorbis,error));Write(ogg,vorbis);
    locked=CreateFileW(ogg.c_str(),GENERIC_READ,0,nullptr,OPEN_EXISTING,0,nullptr);
    assert(locked!=INVALID_HANDLE_VALUE);
    assert(Publish(*capture,heard,CaptureEpoch())==Publication::RetryIO &&
        GetFileAttributesW(path.c_str())==INVALID_FILE_ATTRIBUTES);
    CloseHandle(locked);
    assert(Publish(*capture,heard,CaptureEpoch())==Publication::AlreadyPresent && Read(ogg)==vorbis);
    assert(DeleteFileW(ogg.c_str())&&SetUpdateExistingMetadata(true));
    // A different explicit UID in another codec redirects publication only
    // after the ordinary resolver finishes; the canonical files stay intact.
    tags.fields.back()={"HISTORY_CAPTURE","native compressed FLAC input"};
    for(auto& field:tags.fields)if(field.first=="SPOTIFY_URI")field.second="spotify:track:BBBBBBBBBBBBBBBBBBBBBB";
    Write(flac,other_flac);
    const auto duplicate=root+L"\\Duplicates\\Music\\Artists\\Artist\\Album\\Native AAC [t-AAAAAAAAAA].m4a";
    capture=Captured(source);assert(Publish(*capture,heard,CaptureEpoch())==Publication::Saved);
    assert(GetFileAttributesW(path.c_str())==INVALID_FILE_ATTRIBUTES&&Read(duplicate).size()>0&&Read(flac)==other_flac);
    assert(DeleteFileW(flac.c_str()));
    capture=Captured(source);
    assert(Publish(*capture,heard,CaptureEpoch())==Publication::AlreadyPresent&&
           GetFileAttributesW(path.c_str())==INVALID_FILE_ATTRIBUTES&&Read(duplicate).size()>0&&
           "deleting the canonical conflict cannot strand an established exact-URI duplicate");
    Write(flac,other_flac);
    assert(DeleteFileW(duplicate.c_str()));
    // The compact suffix is only a display aid. If it is occupied by another
    // complete full URI, expand to 14 characters, then the full 22 characters.
    Write(duplicate,other_flac);
    const auto duplicate14=root+L"\\Duplicates\\Music\\Artists\\Artist\\Album\\Native AAC [t-AAAAAAAAAAAAAA].m4a";
    capture=Captured(source);assert(Publish(*capture,heard,CaptureEpoch())==Publication::Saved);
    assert(Read(duplicate14).size()>0&&Read(duplicate)==other_flac&&Read(flac)==other_flac);
    assert(DeleteFileW(duplicate14.c_str()));Write(duplicate14,other_flac);
    const auto duplicate22=root+L"\\Duplicates\\Music\\Artists\\Artist\\Album\\Native AAC [t-AAAAAAAAAAAAAAAAAAAAAA].m4a";
    capture=Captured(source);assert(Publish(*capture,heard,CaptureEpoch())==Publication::Saved);
    assert(Read(duplicate22).size()>0&&Read(duplicate)==other_flac&&Read(duplicate14)==other_flac&&Read(flac)==other_flac);
    capture=Captured(source);assert(Publish(*capture,heard,CaptureEpoch())==Publication::AlreadyPresent&&Read(duplicate22).size()>0);
    assert(DeleteFileW(duplicate.c_str())&&DeleteFileW(duplicate14.c_str()));
    capture=Captured(source);assert(Publish(*capture,heard,CaptureEpoch())==Publication::AlreadyPresent&&Read(duplicate22).size()>0);
    assert(DeleteFileW(flac.c_str())&&DeleteFileW(duplicate22.c_str()));
    // The same final-UID fallback applies within one codec and is stable on a
    // repeat: no canonical collision suffix is allocated.
    AacInfo info;std::vector<std::vector<uint8_t>> packets;
    assert(ReadSpac(source,info,packets,error));
    tags.fields.back()={"HISTORY_CAPTURE","native compressed SpAC AAC packets"};
    std::vector<uint8_t> unrelated;assert(MakeAacM4a(info,packets,tags,unrelated,error));Write(path,unrelated);
    const auto canonical_alternate=ResolveRecordingDestination(path,catalog).path;
    assert(!canonical_alternate.empty()&&canonical_alternate!=path);
    capture=Captured(source);assert(Publish(*capture,heard,CaptureEpoch())==Publication::Saved&&Read(path)==unrelated);
    assert(GetFileAttributesW(canonical_alternate.c_str())==INVALID_FILE_ATTRIBUTES);
    assert(ReadRecording(duplicate,inspected)&&MatchesRecording(inspected,catalog));
    capture=Captured(source);assert(Publish(*capture,heard,CaptureEpoch())==Publication::AlreadyPresent&&Read(path)==unrelated);
    assert(DeleteFileW(path.c_str())&&DeleteFileW(duplicate.c_str()));
}
void RealUniversalSample(const std::wstring& input,const std::wstring& output) {
    const auto source=Read(input);CaptureBuffers buffers;PlaybackQualityTracker quality;
    original_decoded_process=NativeUniversalDecode;decoded_sink_target=reinterpret_cast<void*>(1);ResetDecoderInputs();
    const auto context=reinterpret_cast<void*>(0x4560);
    for(size_t at=0;at<source.size();) {
        const auto amount=std::min(size_t(16381),source.size()-at);
        decoded_output::Span decoded{},encoded{const_cast<unsigned char*>(source.data()+at),amount};
        DecodedSinkHook(context,context,&decoded,&encoded,false);at+=amount;Slot slot{};
        while(Pop(slot))ProcessCaptureEvent(slot,buffers,quality,false,true,CaptureEpoch());
    }
    if(buffers.ready.size()!=1)std::fprintf(stderr,"REAL shared input: ready=%zu active=%zu ogg=%zu bytes=%zu\n",
        buffers.ready.size(),buffers.active.size(),buffers.ogg_active.size(),source.size());
    assert(buffers.ready.size()==1);auto& capture=*buffers.ready[0];
    assert(ValidateFinalCapture(capture)==FinalCaptureValidation::Valid);
    assert(capture.decoder_owner==reinterpret_cast<uintptr_t>(context));
    const auto bytes=capture.data.Flatten();std::vector<uint8_t> container;
    if(capture.aac) {
        AacInfo info;std::vector<std::vector<uint8_t>> packets;std::string error;
        assert(ReadSpac(bytes,info,packets,error));assert(MakeAacM4a(info,packets,{},container,error));
    } else container=bytes;
    Write(output,container);
    std::printf("PASS real shared capture: codec=%u input=%zu saved=%zu duration=%.6f\n",
        unsigned(capture.Encoding().codec),source.size(),container.size(),capture.Duration());
}
void RealSample(const std::wstring& input,const std::wstring& output) {
    const auto source=Read(input);AacInfo info;std::vector<std::vector<uint8_t>> packets;std::string error;
    assert(ReadSpac(source,info,packets,error));Tags tags;
    const auto captured=Captured(source);
    assert(ValidateFinalCapture(*captured)==FinalCaptureValidation::Valid);
    assert(captured->spac.info.total_samples==info.total_samples&&captured->spac.info.config==info.config);
    tags.fields={{"TITLE","Native AAC sample"},{"HISTORY_CAPTURE","native compressed SpAC AAC packets"},{"HISTORY_COMPLETE_LISTEN","1"}};
    std::vector<uint8_t> m4a;assert(MakeAacM4a(info,packets,tags,m4a,error));
    AacFile inspected;assert(InspectAacM4a(m4a.data(),m4a.size(),inspected)&&inspected.complete);
    assert(inspected.info.config==info.config&&inspected.info.total_samples==info.total_samples&&inspected.info.priming==info.priming);
    uint64_t audio_bytes=0;for(const auto& p:packets)audio_bytes+=p.size();assert(audio_bytes==inspected.audio_bytes);
    bool matched_media=false;
    for(size_t at=0;at<m4a.size();) {
        assert(m4a.size()-at>=8);
        uint32_t size=0;for(unsigned i=0;i<4;++i)size=(size<<8)|m4a[at+i];
        assert(size>=8 && size<=m4a.size()-at);
        if(!memcmp(m4a.data()+at+4,"mdat",4)) {
            size_t cursor=at+8;
            for(const auto& packet:packets) {
                assert(packet.size()<=at+size-cursor && !memcmp(m4a.data()+cursor,packet.data(),packet.size()));
                cursor+=packet.size();
            }
            assert(cursor==at+size && !matched_media);matched_media=true;
        }
        at+=size;
    }
    assert(matched_media); // Real input AUs survive this exact writer revision.
    Write(output,m4a);
    printf("REAL SAMPLE: rate=%u channels=%u samples=%u priming=%u units=%zu audio_bytes=%llu m4a_bytes=%zu\n",
        info.rate,info.channels,info.total_samples,info.priming,packets.size(),static_cast<unsigned long long>(audio_bytes),m4a.size());
}
}
namespace history {
std::uint64_t MetadataRevision(){return 0;}
void RetainMetadata(Media&) {}
bool ReadCurrentItemMedia(Media&){return false;}
std::string ReadClientPlaybackQuality(const Media&){return {};}
void EnrichCatalog(const Media&,Catalog& catalog){if(catalog.spotify_uri.empty())catalog.spotify_uri="spotify:track:AAAAAAAAAAAAAAAAAAAAAA";}
void EnrichTags(const Media&,Tags& tags) {
    if(!extra_metadata||!GetSettings().metadata)return;
    tags.fields.emplace_back("GENRE","Rock");tags.fields.emplace_back("LYRICS","[00:01.000]Synthetic words");
    tags.fields.emplace_back("FLOGGFY_ARTWORK_SOURCE","spotify-client");tags.cover=artwork_fixture::png();tags.mime="image/png";
}
}
// Run the real worker exit path with an unrelated MinHook target enabled.
void TestWorkerShutdownLeavesOtherHooksEnabled(bool discovered) {
    auto* target=VirtualAlloc(nullptr,4096,MEM_COMMIT|MEM_RESERVE,PAGE_EXECUTE_READWRITE);
    assert(target);
    const unsigned char code[]={0xb8,1,0,0,0,0xc3}; // mov eax,1; ret
    std::memcpy(target,code,sizeof(code));
    assert(FlushInstructionCache(GetCurrentProcess(),target,sizeof(code)));
    unsigned char* replacement=static_cast<unsigned char*>(target)+32;
    std::memcpy(replacement,code,sizeof(code));
    assert(FlushInstructionCache(GetCurrentProcess(),replacement,sizeof(code)));
    assert(MH_Initialize()==MH_OK);
    assert(MH_CreateHook(target,replacement,nullptr)==MH_OK&&MH_EnableHook(target)==MH_OK);
    auto* owned=replacement+32;
    if(discovered) {
        std::memcpy(owned,code,sizeof(code));
        assert(FlushInstructionCache(GetCurrentProcess(),owned,sizeof(code)));
        assert(MH_CreateHook(owned,replacement,nullptr)==MH_OK&&MH_EnableHook(owned)==MH_OK);
        decoded_sink_target=target;
        history::ExclusiveSrw lock(audio_hook_lock);
        installed_audio_hooks[0]=owned;
    }
    assert(!workers_running.load()&&Worker(nullptr)==0);
    decoded_sink_target=nullptr;
    assert(MH_EnableHook(target)==MH_ERROR_ENABLED);
    if(discovered)assert(MH_DisableHook(owned)==MH_ERROR_DISABLED);
    assert(MH_Uninitialize()==MH_OK&&VirtualFree(target,0,MEM_RELEASE));
}
int wmain(int argc,wchar_t** argv) {
    TestWorkerShutdownLeavesOtherHooksEnabled(false);
    TestWorkerShutdownLeavesOtherHooksEnabled(true);
    assert(RunSpacStreamTests()==0&&RunAacContainerTests()==0&&RunMediaSnapshotTests()==0);
    wchar_t executable[32768];assert(GetModuleFileNameW(nullptr,executable,32768));
    const std::wstring exe(executable);const auto directory=exe.substr(0,exe.find_last_of(L'\\'));
    const auto ini=directory+L"\\SpotifyHistory.ini",root=directory+L"\\Music";
    assert(CreateDefaultIni(ini));assert(GetPrivateProfileIntW(L"To Disk",L"AAC",9,ini.c_str())==0);
    assert(WritePrivateProfileStringW(L"To Disk",L"Menu",L"0",ini.c_str()));
    assert(WritePrivateProfileStringW(L"To Disk",L"Log",L"0",ini.c_str()));
    assert(WritePrivateProfileStringW(L"To Disk",L"Save Location",root.c_str(),ini.c_str()));
    InitSettings(nullptr);assert(!GetSettings().aac&&!AACEnabled());
    const auto initial_epoch=CaptureEpoch();
    assert(SetAAC(true)&&GetSettings().aac&&AACEnabled()&&CaptureEpoch()==initial_epoch+1);
    assert(SetDownloads(false)&&!AACEnabled());assert(SetDownloads(true)&&AACEnabled());
    assert(FlushSettings(5000)&&GetPrivateProfileIntW(L"To Disk",L"AAC",9,ini.c_str())==1);
    queue=static_cast<Slot*>(HeapAlloc(GetProcessHeap(),HEAP_ZERO_MEMORY,sizeof(Slot)*capacity));assert(queue);
    event=CreateEventW(nullptr,FALSE,FALSE,nullptr);assert(event);
    if(argc==4&&!std::wcscmp(argv[1],L"--universal")) {
        RealUniversalSample(argv[2],argv[3]);assert(FlushSettings(5000));return 0;
    }
    TestUniversalCapture();
    TestPipeline(root);
    // Disable and re-enable using the real menu setter. No hook replacement or
    // restart occurs; a fresh stream follows the same capture/parser pipeline.
    assert(SetAAC(false)&&!AACEnabled());
    const auto disabled_epoch=CaptureEpoch();
    const auto source=spac_fixture::stream(29,true);
    assert(!CaptureAac(source,disabled_epoch));
    assert(SetAAC(true)&&AACEnabled()&&CaptureEpoch()==disabled_epoch+1);
    assert(!CaptureAac(source,disabled_epoch)); // Ignore events from a different capture epoch.
    const auto resumed=Captured(source);
    assert(ValidateFinalCapture(*resumed)==FinalCaptureValidation::Valid&&count==0);
    if(argc>=3)RealSample(argv[1],argv[2]);else assert(argc==1);
    if(argc==4) {
        // Map the supplied client for static capability discovery only. No
        // Spotify initialization, imports or decoder functions are invoked.
        const auto client=LoadLibraryExW(argv[3],nullptr,DONT_RESOLVE_DLL_REFERENCES);assert(client);
        const auto base=reinterpret_cast<const uint8_t*>(client);
        const auto dos=reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
        const auto nt=reinterpret_cast<const IMAGE_NT_HEADERS64*>(base+dos->e_lfanew);
        spotify::DecodedOutputTarget target{};
        assert(spotify::DiscoverDecodedOutputTarget(base,nt->OptionalHeader.SizeOfImage,target)==spotify::DiscoveryResult::Found);
        assert(target.rva&&target.caller_rva&&target.decoder_offset>0);
        FreeLibrary(client);
    } else assert(argc==1||argc==3);
    CloseHandle(event);event=nullptr;HeapFree(GetProcessHeap(),0,queue);queue=nullptr;
    assert(FlushSettings(5000));
    puts("PASS: AAC defaults off and toggles live without publishing disabled audio; hooks preserve native ABI; complete AAC publishes atomically as M4A; duplicate/preferred-file retention, identity collisions and metadata-only opt-out work");
    return 0;
}
