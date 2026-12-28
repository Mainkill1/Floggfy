// CEF keeps wrapper identity before its public C structure. Exercise the real
// interception code and MinHook without replacing client/handler objects.
#include "../native/tooling/history_settings.h"
#include <cstring>
#include <new>
#include "../native/vendor/minhook/include/MinHook.h"
static bool fail_metadata_settings=false,hide_metadata_factories=false;
static bool fail_metadata_queue_exception=false;
static MH_STATUS WINAPI MetadataTestQueueEnable(LPVOID target){
    if(fail_metadata_queue_exception)throw std::bad_alloc();
    return MH_QueueEnableHook(target);
}
namespace history {
static Settings MetadataTestSettings(){if(fail_metadata_settings)throw std::bad_alloc();return GetSettings();}
}
static FARPROC WINAPI MetadataTestExport(HMODULE module,LPCSTR name){
    if(hide_metadata_factories&&(!std::strcmp(name,"cef_browser_host_create_browser")||
       !std::strcmp(name,"cef_browser_host_create_browser_sync")||!std::strcmp(name,"cef_browser_view_create")))return nullptr;
    return GetProcAddress(module,name);
}
#define GetSettings MetadataTestSettings
#define GetProcAddress MetadataTestExport
#define MH_QueueEnableHook MetadataTestQueueEnable
#include "../native/media/metadata_bridge.cpp"
#undef MH_QueueEnableHook
#undef GetSettings
#undef GetProcAddress
#include <cassert>
#include <cstdio>

template<class T> struct CefStorage {
    unsigned long long type=0x434546434c49454eULL;
    void* object=this;
    void* wrapper=this;
    T api{};
    void* appended=nullptr; // Storage for CEF 158's appended client input getter.
    CefStorage(){api.base.size=sizeof(T);}
};
namespace {
CefStorage<history::Display> display;
CefStorage<history::Load> load;
CefStorage<history::Browser> browser;
history::Client* expected_client=nullptr;
history::Client* received_client=nullptr;
int console_calls=0,loading_calls=0,end_calls=0,browser_releases=0;
int ReleaseBrowser(history::Base* self){assert(self==&browser.api.base);++browser_releases;return 0;}
__attribute__((noinline)) history::Display* OriginalDisplay(history::Client* self){assert(self==expected_client);return &display.api;}
__attribute__((noinline)) history::Load* OriginalLoad(history::Client* self){assert(self==expected_client);return &load.api;}
__attribute__((noinline)) int OriginalConsole(history::Display* self,history::Browser* b,int level,const history::String* text,const history::String* source,int line){
    assert(self==&display.api&&b==&browser.api&&level==2&&text&&source==nullptr&&line==17);
    ++console_calls;b->base.release(&b->base);return 9;
}
__attribute__((noinline)) void OriginalLoading(history::Load* self,history::Browser* b,int loading,int back,int forward){
    assert(self==&load.api&&b==&browser.api&&loading==1&&back==0&&forward==1);
    ++loading_calls;b->base.release(&b->base);
}
__attribute__((noinline)) void OriginalEnd(history::Load* self,history::Browser* b,history::Frame* f,int status){
    assert(self==&load.api&&b==&browser.api&&f==nullptr&&status==200);
    ++end_calls;b->base.release(&b->base);
}
int ReceiveBrowserClient(const void*,history::Client* client,const history::String*,const void*,void*,void*){received_client=client;return 1;}
history::Browser* ReceiveSyncClient(const void*,history::Client* client,const history::String*,const void*,void*,void*){received_client=client;return &browser.api;}
void* ReceiveViewClient(history::Client* client,const history::String*,const void*,void*,void*,void*){received_client=client;return &browser.api;}
}
// Test resource ownership at the real finalization boundary, independent of
// fake hook backend ordering tests. No browser/client is running here.
static HANDLE PrepareWorkerForFinalization() {
    history::message_event=CreateEventW(nullptr,FALSE,FALSE,nullptr);assert(history::message_event);
    history::metadata_running=true;history::metadata_polling=false;
    history::metadata_preparation_thread=CreateThread(nullptr,0,history::MetadataWorker,nullptr,0,nullptr);assert(history::metadata_preparation_thread);
    HANDLE retained=nullptr;
    assert(DuplicateHandle(GetCurrentProcess(),history::metadata_preparation_thread,GetCurrentProcess(),&retained,0,FALSE,DUPLICATE_SAME_ACCESS));
    history::metadata_prepared=true;return retained;
}
// A future CEF identity must not prevent discovery of compatible exports.
extern "C" __declspec(dllexport) int cef_version_info(int) { return 999; }
extern "C" __declspec(dllexport) int cef_post_task(int,history::Task* task) {
    task->base.release(&task->base);return 0;
}
static std::vector<history::Task*> scheduled_polls;
static int QueuePoll(int,history::Task* task) {scheduled_polls.push_back(task);return 1;}
static void FrameAdd(history::Base*) {}
static int FrameDrop(history::Base*) {return 0;}
static int FrameReady(history::Frame*) {return 1;}
static void FrameScript(history::Frame*,const history::String*,const history::String*,int) {}
static history::Frame MakePollingFrame() {
    history::Frame frame{};frame.base.size=sizeof(frame);frame.base.add=FrameAdd;frame.base.release=FrameDrop;
    frame.methods[0]=reinterpret_cast<void*>(FrameReady);frame.methods[15]=reinterpret_cast<void*>(FrameReady);
    frame.methods[14]=reinterpret_cast<void*>(FrameScript);return frame;
}
static void ClearPollingFrame() {
    history::Frame* frame;
    {history::ExclusiveSrw guard(history::frame_lock);frame=history::polling_frame;history::polling_frame=nullptr;}
    history::Release(frame);
}
static history::Frame* allocation_frame=nullptr;
static unsigned allocation_loading_calls=0,allocation_end_calls=0,allocation_frame_drops=0;
static history::Frame* AllocationFrame(history::Browser*){return allocation_frame;}
static int AllocationFrameDrop(history::Base*){++allocation_frame_drops;return 0;}
static void AllocationLoading(history::Load*,history::Browser*,int,int,int){++allocation_loading_calls;}
static void AllocationEnd(history::Load*,history::Browser*,history::Frame*,int){++allocation_end_calls;}
static void CheckAllocationCallbacks(){
    auto frame=MakePollingFrame();frame.base.release=AllocationFrameDrop;allocation_frame=&frame;
    browser.api.methods[14]=reinterpret_cast<void*>(AllocationFrame);
    history::loading_callback.original=reinterpret_cast<void*>(AllocationLoading);
    history::load_end_callback.original=reinterpret_cast<void*>(AllocationEnd);
    fail_metadata_settings=true;
    bool escaped=false;
    try{history::Loading(&load.api,&browser.api,0,0,0);}catch(...){escaped=true;}
    assert(!escaped&&allocation_loading_calls==1&&allocation_frame_drops==1&&
           "loading injection allocation failure must release its acquired frame and call the original");
    try{history::LoadEnd(&load.api,&browser.api,&frame,200);}catch(...){escaped=true;}
    assert(!escaped&&allocation_end_calls==1&&"load-end injection allocation failure must call the original");
    fail_metadata_settings=false;ClearPollingFrame();
    std::puts("PASS: metadata injection allocation failures stay within CEF callbacks and preserve forwarding");
}
static HANDLE poll_posted=nullptr;
static std::atomic<unsigned> startup_posts{0};
static int StartupPoll(int,history::Task* task) {
    {history::SharedSrw guard(history::frame_lock);
     assert(history::polling_frame&&"cef_post_task must not run before a CEF main frame is observed");}
    ++startup_posts;task->base.release(&task->base);SetEvent(poll_posted);return 0;
}
static void CheckPollStartup() {
    const auto previous=history::post_task;history::post_task=StartupPoll;
    poll_posted=CreateEventW(nullptr,TRUE,FALSE,nullptr);assert(poll_posted);
    auto worker=PrepareWorkerForFinalization();
    history::FinalizeMetadataCollector(true);
    history::SchedulePoll(); // Exercise the real entry point as well as its worker heartbeat.
    assert(WaitForSingleObject(poll_posted,650)==WAIT_TIMEOUT&&startup_posts==0);
    auto frame=MakePollingFrame();history::Inject(&frame);
    assert(WaitForSingleObject(poll_posted,5000)==WAIT_OBJECT_0&&startup_posts>0);
    history::metadata_running=false;SetEvent(history::message_event);
    assert(WaitForSingleObject(worker,5000)==WAIT_OBJECT_0);CloseHandle(worker);
    CloseHandle(history::message_event);history::message_event=nullptr;history::metadata_polling=false;
    ClearPollingFrame();history::post_task=previous;CloseHandle(poll_posted);poll_posted=nullptr;
    std::puts("PASS: metadata startup and heartbeat defer CEF tasks until a main frame is observed");
}
static void CheckPollWakeups() {
    const auto previous=history::post_task;
    history::post_task=QueuePoll;
    auto frame=MakePollingFrame();history::Inject(&frame);
    history::SchedulePoll();
    history::SchedulePoll(); // Dates arrived while the previous task was queued.
    assert(scheduled_polls.size()==1);
    auto first=scheduled_polls.front();
    first->execute(first);first->base.release(&first->base);
    assert(scheduled_polls.size()==2); // No wait for the 500ms metadata heartbeat.
    auto second=scheduled_polls.back();
    second->execute(second);second->base.release(&second->base);
    assert(scheduled_polls.size()==2&&!history::poll_pending);
    ClearPollingFrame();
    history::post_task=previous;
}
extern "C" __declspec(dllexport) __attribute__((noinline)) int cef_browser_host_create_browser(
    const void*,history::Client*,const history::String*,const void*,void*,void*) { return 17; }

int main(int argc,char** argv){
    if(argc==2&&!std::strcmp(argv[1],"--prepare-exception")){
        fail_metadata_queue_exception=true;
        assert(!history::PrepareMetadataCollector(GetModuleHandleW(nullptr)));
        assert(history::metadata_init.State()==hooks::InitState::RetryableFailure&&
               !history::metadata_prepared&&!history::message_event&&!history::metadata_running&&
               !history::metadata_preparation_thread&&history::metadata_startup_hooks.Size()==0&&
               "preparation exception after worker creation must roll back ownership and permit retry");
        fail_metadata_queue_exception=false;Sleep(1100);
        assert(history::PrepareMetadataCollector(GetModuleHandleW(nullptr))&&MH_ApplyQueued()==MH_OK);
        history::FinalizeMetadataCollector(true);
        assert(history::metadata_init.State()==hooks::InitState::Active);
        std::puts("PASS: metadata preparation exception cleans worker and owned hooks before retry");return 0;
    }
    if(argc==2&&!std::strcmp(argv[1],"--allocation-callbacks")){CheckAllocationCallbacks();return 0;}
    if(argc==2&&!std::strcmp(argv[1],"--zero-browser-factories")){
        hide_metadata_factories=true;
        assert(!history::PrepareMetadataCollector(GetModuleHandleW(nullptr)));
        assert(history::metadata_init.State()==hooks::InitState::Unsupported&&
               !history::message_event&&!history::metadata_running&&!history::metadata_preparation_thread&&
               "missing browser factories must be classified before starting a retrying worker");
        std::puts("PASS: missing browser factory capabilities allocate no worker and do not retry");return 0;
    }
    if(argc==2&&!std::strcmp(argv[1],"--poll-startup")){CheckPollStartup();return 0;}
    CheckPollWakeups();
    if(argc==2&&!std::strcmp(argv[1],"--unknown-cef")) {
        assert(history::PrepareMetadataCollector(GetModuleHandleW(nullptr))&&
               "unknown CEF versions must reach export-based hook preparation");
        assert(MH_ApplyQueued()==MH_OK);
        history::FinalizeMetadataCollector(true);
        auto address=GetProcAddress(GetModuleHandleW(nullptr),"cef_browser_host_create_browser");
        history::Create create=nullptr;static_assert(sizeof(create)==sizeof(address));
        std::memcpy(&create,&address,sizeof(create));
        assert(create&&create(nullptr,nullptr,nullptr,nullptr,nullptr,nullptr)==17);
        assert(history::metadata_init.State()==hooks::InitState::Active);
        std::puts("PASS: unknown CEF identity attaches discovered factory and preserves its return");
        return 0;
    }
    if(argc==2&&!std::strcmp(argv[1],"--missing-cef-exports")) {
        assert(!history::PrepareMetadataCollector(GetModuleHandleW(L"kernel32.dll")));
        assert(history::metadata_init.State()==hooks::InitState::Unsupported);
        assert(!history::metadata_prepared&&!history::metadata_running);
        std::puts("PASS: missing CEF task export prevents hook startup without allocating worker resources");
        return 0;
    }
    assert(history::metadata_init.TryBegin(GetTickCount64()));
    auto clean_worker=PrepareWorkerForFinalization();
    history::FinishMetadataStartup(false,false);
    assert(history::metadata_init.State()==hooks::InitState::RetryableFailure);
    assert(!history::metadata_running&&!history::message_event&&!history::metadata_preparation_thread);
    assert(WaitForSingleObject(clean_worker,0)==WAIT_OBJECT_0);CloseHandle(clean_worker);

    // Zero callback counters do not prove no thread is entering a detour.
    history::metadata_init.Retry(0);assert(history::metadata_init.TryBegin(GetTickCount64()));
    auto activation_worker=PrepareWorkerForFinalization();
    const auto activation_event=history::message_event;
    history::FinalizeMetadataCollector(false);
    assert(history::metadata_init.State()==hooks::InitState::Unsupported);
    assert(history::metadata_running&&history::message_event==activation_event);
    assert(WaitForSingleObject(activation_worker,0)==WAIT_TIMEOUT);
    history::metadata_running=false;SetEvent(activation_event);
    assert(WaitForSingleObject(activation_worker,5000)==WAIT_OBJECT_0);CloseHandle(activation_worker);
    CloseHandle(activation_event);history::message_event=nullptr;

    std::wstring script_text=L"prefix:";
    assert(win32::AppendUtf8(script_text,u8"Saved … ▼ ▲ 🎵") && script_text==L"prefix:Saved \u2026 \u25bc \u25b2 \U0001f3b5");
    assert(!win32::AppendUtf8(script_text,"\xf0\x80") && script_text==L"prefix:Saved \u2026 \u25bc \u25b2 \U0001f3b5");
    // Collector normalization produces this UTF-8 protocol for either raw or
    // normalized lyric lines; native enrichment preserves it without an open UI.
    history::RichMetadata lyric_record;std::string parse_error;
    assert(history::ParseRichMetadata("v=1&title=Synthetic&artist=Artist&album=Album&duration=200&uri=spotify%3Atrack%3A0000000000000000000099&album_uri=spotify%3Aalbum%3A0000000000000000000002&SPOTIFY_ALBUM_URI=spotify%3Aalbum%3A0000000000000000000002&LYRICS=one%0Atwo%20%C3%A9%20%E9%9F%B3&artwork_url=https%3A%2F%2Fi.scdn.co%2Fimage%2Faaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",lyric_record,parse_error));
    history::cache.Put(lyric_record);
    history::Media lyric_media;lyric_media.title=L"Synthetic";lyric_media.artist=L"Artist";lyric_media.album=L"Album";lyric_media.duration=200;
    history::Tags lyric_tags;history::EnrichTags(lyric_media,lyric_tags);
    const auto lyric=std::find_if(lyric_tags.fields.begin(),lyric_tags.fields.end(),[](const auto& p){return p.first=="LYRICS";});
    assert(lyric!=lyric_tags.fields.end()&&lyric->second=="one\ntwo é 音");
    history::Catalog lyric_catalog;history::EnrichCatalog(lyric_media,lyric_catalog);
    assert(lyric_catalog.spotify_album_uri=="spotify:album:0000000000000000000002");
    assert(lyric_record.artwork_url=="https://i.scdn.co/image/aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
    // Feed the collector's episode enrichment contract through native parsing,
    // the live cache and final tag enrichment.
    history::RichMetadata episode_record;
    const std::string episode_payload="v=1&title=Episode&artist=Show&album=Show&uri=spotify%3Aepisode%3A0000000000000000000005&duration=4030&SPOTIFY_URI=spotify%3Aepisode%3A0000000000000000000005&PUBLISHER=Show";
    assert(history::ParseRichMetadata(episode_payload,episode_record,parse_error));
    history::cache.Put(episode_record);
    history::Media enriched_episode;
    enriched_episode.title=L"Episode";enriched_episode.artist=L"Show";enriched_episode.album=L"Show";
    enriched_episode.duration=4030;enriched_episode.spotify_uri="spotify:episode:0000000000000000000005";
    history::Tags episode_tags;history::EnrichTags(enriched_episode,episode_tags);
    const auto publisher=std::find_if(episode_tags.fields.begin(),episode_tags.fields.end(),[](const auto& p){return p.first=="PUBLISHER";});
    assert(publisher!=episode_tags.fields.end()&&publisher->second=="Show");
    wchar_t active_without_uri[]=L"FLOGGFY_TIMELINE_V1:v=1&unavailable=track-unavailable&active=1";
    history::String unidentified{active_without_uri,wcslen(active_without_uri),nullptr};
    assert(history::CurrentTimeline(&unidentified));
    history::Media unidentified_media;double unidentified_observed=0;uint64_t unidentified_sequence=0;
    history::MediaDiagnostic unidentified_diagnostic;
    assert(history::TryReadClientMedia(unidentified_media,unidentified_observed,
        unidentified_sequence,unidentified_diagnostic)==history::ClientMediaRead::Blocked&&
        std::string(unidentified_diagnostic.reason)=="client-active-interstitial"&&
        "active URI-less playback must be a marked uncertain stage, never a Ready track");
    wchar_t advertisement[]=L"FLOGGFY_TIMELINE_V1:v=1&unavailable=track-unavailable&active=1&kind=advertisement";
    unidentified={advertisement,wcslen(advertisement),nullptr};
    assert(history::CurrentTimeline(&unidentified));
    assert(history::TryReadClientMedia(unidentified_media,unidentified_observed,
        unidentified_sequence,unidentified_diagnostic)==history::ClientMediaRead::Blocked&&
        std::string(unidentified_diagnostic.reason)=="client-active-advertisement"&&
        "an explicit Spotify advertisement must remain non-recordable and be named accurately");
    wchar_t malformed_unidentified[]=L"FLOGGFY_TIMELINE_V1:v=1&unavailable=track-unavailable&active=2";
    unidentified={malformed_unidentified,wcslen(malformed_unidentified),nullptr};
    assert(history::CurrentTimeline(&unidentified));
    assert(history::TryReadClientMedia(unidentified_media,unidentified_observed,
        unidentified_sequence,unidentified_diagnostic)==history::ClientMediaRead::Unavailable&&
        "malformed unidentified markers must fail closed");
    const auto options=history::CollectorOptions();
    assert(options==L"window.__floggfyConfig={metadata:true,lyrics:true,"
                    L"fetchMissingMetadata:true,fetchMissingArtwork:true,fetchMissingLyrics:true,"
                    L"neverPause:false,autoSkip:false,debug:false,connect:false,networking:false};");
    auto disabled_fallbacks=history::GetSettings();
    disabled_fallbacks.read_spotify_disk_cache=disabled_fallbacks.fetch_missing_metadata=false;
    disabled_fallbacks.fetch_missing_artwork=disabled_fallbacks.fetch_missing_lyrics=false;
    assert(history::BuildCollectorOptions(disabled_fallbacks)==
        L"window.__floggfyConfig={metadata:true,lyrics:true,fetchMissingMetadata:false,"
        L"fetchMissingArtwork:false,fetchMissingLyrics:false,neverPause:false,autoSkip:false,"
        L"debug:false,connect:false,networking:false};");
    FILETIME utc;GetSystemTimeAsFileTime(&utc);
    const auto sampled=((uint64_t(utc.dwHighDateTime)<<32)|utc.dwLowDateTime)-116444736000000000ULL;
    auto timeline_payload=L"FLOGGFY_TIMELINE_V1:v=1&title=App&artist=Artist&album=Album&uri=spotify:track:0000000000000000000001&duration=180&position=0&paused=0&buffering=0&local=1&sampled_ms="+std::to_wstring(sampled/10000);
    history::String timeline{timeline_payload.data(),timeline_payload.size(),nullptr};
    assert(history::CurrentTimeline(&timeline));
    history::Media client_media;double observed=0;uint64_t client_sequence=0;history::MediaDiagnostic diagnostic;
    assert(history::TryReadClientMedia(client_media,observed,client_sequence,diagnostic)==history::ClientMediaRead::Ready);
    assert(client_media.source==history::MediaSource::Spotify&&client_media.spotify_uri=="spotify:track:0000000000000000000001"&&client_media.title==L"App");
    auto controlled_payload=timeline_payload+L"&controlled=1";
    timeline={controlled_payload.data(),controlled_payload.size(),nullptr};assert(history::CurrentTimeline(&timeline));
    assert(history::TryReadClientMedia(client_media,observed,client_sequence,diagnostic)==history::ClientMediaRead::Ready&&
           client_media.explicit_control);
    auto blocked_payload=timeline_payload;
    blocked_payload.replace(blocked_payload.find(L"buffering=0"),11,L"buffering=1");
    blocked_payload.replace(blocked_payload.find(L"local=1"),7,L"local=unknown");
    timeline={blocked_payload.data(),blocked_payload.size(),nullptr};assert(history::CurrentTimeline(&timeline));
    assert(history::TryReadClientMedia(client_media,observed,client_sequence,diagnostic)==history::ClientMediaRead::Blocked);
    const auto sampled_ms=std::to_wstring(sampled/10000);
    auto pending_payload=L"FLOGGFY_TIMELINE_V1:v=1&blocked=buffering&uri=spotify%3Atrack%3A0000000000000000000002&instance=&sampled_ms="+
        sampled_ms+L"&transition_ms="+sampled_ms+L"&position_ms=0&monitoring=1&pending=1";
    timeline={pending_payload.data(),pending_payload.size(),nullptr};assert(history::CurrentTimeline(&timeline));
    assert(history::TryReadClientMedia(client_media,observed,client_sequence,diagnostic)==history::ClientMediaRead::Transition&&
           client_media.transition_pending&&!client_media.natural_transition&&client_media.playback_instance.empty());
    wchar_t invalid_timeline[]=L"FLOGGFY_TIMELINE_V1:v=1&unavailable=timeline-fields";
    timeline={invalid_timeline,wcslen(invalid_timeline),nullptr};assert(history::CurrentTimeline(&timeline));
    assert(history::TryReadClientMedia(client_media,observed,client_sequence,diagnostic)==history::ClientMediaRead::Unavailable);
    // Isolate this cache-miss case from the preceding pinned timeline snapshot.
    history::cache=history::MetadataCache{};
    // App URI is authoritative even when cached recordings share every label.
    history::RichMetadata wrong_uri;wrong_uri.title="Identity";wrong_uri.artist="Artist";wrong_uri.album="Album";wrong_uri.duration=180;
    wrong_uri.uri="spotify:track:0000000000000000000002";wrong_uri.fields["TITLE"]="Wrong recording";
    history::cache.Put(wrong_uri);
    history::Media authoritative;authoritative.source=history::MediaSource::Spotify;
    authoritative.title=L"Identity";authoritative.artist=L"Artist";authoritative.album=L"Album";authoritative.duration=180;
    authoritative.spotify_uri="spotify:track:0000000000000000000001";
    history::Catalog identity_catalog;identity_catalog.title=authoritative.title;identity_catalog.spotify_uri=authoritative.spotify_uri;
    history::EnrichCatalog(authoritative,identity_catalog);
    assert(identity_catalog.title==L"Identity"&&identity_catalog.spotify_uri==authoritative.spotify_uri);
    history::Tags selected;history::EnrichTags(authoritative,selected);assert(selected.fields.empty());
    wrong_uri.uri=authoritative.spotify_uri;wrong_uri.fields["TITLE"]="Correct recording";history::cache.Put(wrong_uri);
    history::EnrichCatalog(authoritative,identity_catalog);
    assert(identity_catalog.title==L"Correct recording"&&identity_catalog.spotify_uri==authoritative.spotify_uri);
    history::EnrichTags(authoritative,selected);
    assert(selected.fields.size()==1&&selected.fields.front()==std::make_pair(std::string("TITLE"),std::string("Correct recording")));
    // Current playback bypasses slow metadata enrichment and SMTC entirely.
    wchar_t current_message[]=L"FLOGGFY_PLAYBACK_V1:v=1&title=Next&artist=Artist&album=Album&uri=spotify:track:0000000000000000000001&duration=200&playback_quality=lossless";
    history::String current{current_message,wcslen(current_message),nullptr};
    assert(history::CurrentPlayback(&current));
    auto playing=history::ReadPlaybackQuality();
    assert(playing.title[0]==L'N' && playing.level==history::PlaybackLevel::Lossless);
    assert(playing.identity==history::PlaybackIdentity("spotify:track:0000000000000000000001"));
    // A descriptive item stays usable for folder lookup even when buffering
    // makes the capture timeline unavailable (including after a restart).
    history::Media destination;
    assert(history::ReadCurrentItemMedia(destination));
    assert(destination.title==L"Next" && destination.artist==L"Artist" && destination.album==L"Album");
    assert(destination.spotify_uri=="spotify:track:0000000000000000000001" && destination.duration==200);
    wchar_t buffering_message[]=L"FLOGGFY_TIMELINE_V1:v=1&blocked=buffering";
    history::String buffering{buffering_message,wcslen(buffering_message),nullptr};
    assert(history::CurrentTimeline(&buffering));
    assert(history::ReadCurrentItemMedia(destination));
    assert(history::PlaybackIdentity(destination.PlaybackKey())==playing.identity);
    const auto fresh_item_time=history::current_item_updated;
    history::current_item_updated=GetTickCount64()-4000;
    assert(!history::ReadCurrentItemMedia(destination));
    history::current_item_updated=fresh_item_time;
    wchar_t episode_message[]=L"FLOGGFY_PLAYBACK_V1:v=1&title=Episode&uri=spotify:episode:0000000000000000000001&duration=4030&playback_quality=high";
    current={episode_message,wcslen(episode_message),nullptr};
    assert(history::CurrentPlayback(&current));
    playing=history::ReadPlaybackQuality();
    assert(playing.title[0]==L'E' && playing.level==history::PlaybackLevel::High);
    assert(playing.identity==history::PlaybackIdentity("spotify:episode:0000000000000000000001"));
    assert(playing.format==history::PlaybackFormat::Unknown);
    // A same-title prior episode must not lend its decoder to a different URI.
    auto previous=playing;previous.format=history::PlaybackFormat::Ogg;previous.rate=44100;
    history::PublishPlaybackQuality(previous);
    wchar_t next_episode[]=L"FLOGGFY_PLAYBACK_V1:v=1&title=Episode&uri=spotify:episode:0000000000000000000002&duration=4030";
    current={next_episode,wcslen(next_episode),nullptr};
    assert(history::CurrentPlayback(&current));
    playing=history::ReadPlaybackQuality();
    assert(playing.identity!=previous.identity && playing.title[0]==L'E');
    assert(history::ReadCurrentItemMedia(destination));
    assert(destination.spotify_uri=="spotify:episode:0000000000000000000002");
    assert(playing.format==history::PlaybackFormat::Unknown && playing.level==history::PlaybackLevel::Unknown);
    wchar_t clear_message[]=L"FLOGGFY_PLAYBACK_V1:v=1";
    current={clear_message,wcslen(clear_message),nullptr};
    assert(history::CurrentPlayback(&current));
    assert(history::ReadPlaybackQuality().title[0]==0);
    assert(!history::ReadCurrentItemMedia(destination));

    // Current quality is a fresh exact cached identity, not a historical setting.
    history::Media media; media.title=L"Song";media.artist=L"Artist";media.album=L"Album";media.duration=200;
    history::RichMetadata record;record.title="Song";record.artist="Artist";record.album="Album";
    record.uri="spotify:track:0000000000000000000001";record.duration=200;
    record.playback_quality="very_high";record.quality_time=GetTickCount64();
    history::cache.Put(record);
    assert(history::ReadClientPlaybackQuality(media)=="very_high");
    media.artist=L"Other";assert(history::ReadClientPlaybackQuality(media).empty());media.artist=L"Artist";
    record.quality_time=GetTickCount64()-30000;history::cache.Put(record);
    assert(history::ReadClientPlaybackQuality(media).empty());
    record.quality_time=GetTickCount64()+30000;history::cache.Put(record);
    assert(history::ReadClientPlaybackQuality(media).empty());
    record.quality_time=GetTickCount64();history::cache.Put(record);
    record.uri="spotify:track:0000000000000000000002";history::cache.Put(record);
    assert(history::ReadClientPlaybackQuality(media).empty());
    assert(MH_Initialize()==MH_OK);
    CefStorage<history::Client> storage;
    if(argc==2&&!std::strcmp(argv[1],"--cef158"))storage.api.base.size+=sizeof(void*);
    expected_client=&storage.api;
    storage.api.methods[4]=reinterpret_cast<void*>(OriginalDisplay);
    storage.api.methods[14]=reinterpret_cast<void*>(OriginalLoad);
    display.api.methods[6]=reinterpret_cast<void*>(OriginalConsole);
    load.api.methods[0]=reinterpret_cast<void*>(OriginalLoading);
    load.api.methods[2]=reinterpret_cast<void*>(OriginalEnd);
    browser.api.base.release=ReleaseBrowser;
    auto short_client=storage.api;short_client.base.size=sizeof(history::Client)-sizeof(void*);
    assert(history::ObserveClient(&short_client)==&short_client);
    assert(!history::display_getter.target.load()&&!history::load_getter.target.load());
    const auto original_client=storage.api;
    const auto original_display=display.api;
    const auto original_load=load.api;
    history::original_create=ReceiveBrowserClient;
    history::original_sync=ReceiveSyncClient;
    history::original_view=ReceiveViewClient;
    assert(history::CreateHook(nullptr,&storage.api,nullptr,nullptr,nullptr,nullptr)==1);
    assert(received_client==&storage.api&&"metadata interception replaced Spotify's CEF client identity");
    assert(hooks::compatibility::Read()[size_t(hooks::compatibility::Hook::DisplayGetter)]==hooks::compatibility::Status::Active);
    assert(hooks::compatibility::Read()[size_t(hooks::compatibility::Hook::LoadGetter)]==hooks::compatibility::Status::Active);
    assert(history::SyncHook(nullptr,&storage.api,nullptr,nullptr,nullptr,nullptr)==&browser.api);
    assert(received_client==&storage.api);
    assert(history::ViewHook(&storage.api,nullptr,nullptr,nullptr,nullptr,nullptr)==&browser.api);
    assert(received_client==&storage.api);
    // Observed incompatible handlers are failures, rather than callbacks that
    // have merely not arrived yet; a later compatible handler recovers.
    display.api.base.size-=sizeof(void*);load.api.base.size-=sizeof(void*);
    assert(history::GetDisplay(&storage.api)==&display.api&&history::GetLoad(&storage.api)==&load.api);
    using namespace hooks::compatibility;
    assert(Read()[size_t(Hook::ConsoleBridge)]==Status::Unsupported);
    assert(Read()[size_t(Hook::Loading)]==Status::Unsupported&&Read()[size_t(Hook::LoadEnd)]==Status::Unsupported);
    display.api.base.size=sizeof(history::Display);load.api.base.size=sizeof(history::Load);
    auto d=reinterpret_cast<history::Display*(*)(history::Client*)>(storage.api.methods[4])(&storage.api);
    auto l=reinterpret_cast<history::Load*(*)(history::Client*)>(storage.api.methods[14])(&storage.api);
    assert(d==&display.api&&l==&load.api);
    assert(Read()[size_t(Hook::ConsoleBridge)]==Status::Active&&Read()[size_t(Hook::Loading)]==Status::Active&&Read()[size_t(Hook::LoadEnd)]==Status::Active);
    wchar_t ordinary[]=L"ordinary console message";history::String text{ordinary,wcslen(ordinary),nullptr};
    const auto console=reinterpret_cast<int(*)(history::Display*,history::Browser*,int,const history::String*,const history::String*,int)>(d->methods[6]);
    assert(console(d,&browser.api,2,&text,nullptr,17)==9);
    reinterpret_cast<void(*)(history::Load*,history::Browser*,int,int,int)>(l->methods[0])(l,&browser.api,1,0,1);
    reinterpret_cast<void(*)(history::Load*,history::Browser*,history::Frame*,int)>(l->methods[2])(l,&browser.api,nullptr,200);
    assert(console_calls==1&&loading_calls==1&&end_calls==1&&browser_releases==3);
    for(const auto* message:{L"FLOGGFY_MARKED_V1:invalid",L"FLOGGFY_PRIVACY_V1:invalid",
        L"FLOGGFY_PRIVACY_V2:invalid",L"FLOGGFY_PRIVACY_COUNT_V1:invalid",L"FLOGGFY_PRIVACY_DUMP_V1:invalid"}) {
        history::String reserved{const_cast<wchar_t*>(message),wcslen(message),nullptr};
        assert(console(d,&browser.api,2,&reserved,nullptr,17)==1);
    }
    assert(console_calls==1&&browser_releases==8);
    assert(memcmp(&original_client,&storage.api,sizeof(original_client))==0);
    assert(memcmp(&original_display,&display.api,sizeof(original_display))==0);
    assert(memcmp(&original_load,&load.api,sizeof(original_load))==0);
    assert(storage.type==0x434546434c49454eULL&&storage.object==&storage&&storage.wrapper==&storage);
    assert(history::ObserveClient(nullptr)==nullptr);
    // Persistent display/load hooks installed above must keep the worker/event
    // alive on a failed root activation, even when root rollback is clean.
    history::metadata_init.Retry(0); // Start a separate simulated failure case.
    assert(history::metadata_init.TryBegin(GetTickCount64()+1000));
    auto preserved_worker=PrepareWorkerForFinalization();const auto preserved_event=history::message_event;
    history::FinalizeMetadataCollector(false);
    assert(history::metadata_init.State()==hooks::InitState::Unsupported);
    assert(history::metadata_running&&history::message_event==preserved_event&&!history::metadata_preparation_thread);
    assert(WaitForSingleObject(preserved_worker,0)==WAIT_TIMEOUT);
    assert(MH_Uninitialize()==MH_OK);
    // All test callbacks are now removed; explicitly drain the retained worker.
    history::metadata_running=false;SetEvent(history::message_event);
    assert(WaitForSingleObject(preserved_worker,5000)==WAIT_OBJECT_0);CloseHandle(preserved_worker);
    CloseHandle(history::message_event);history::message_event=nullptr;
    CheckPollStartup();
    std::puts("PASS: metadata preparation can retry; failed activation preserves trampoline and worker resources");
    std::puts("metadata client/handler identity and original callback ownership preserved");
}
