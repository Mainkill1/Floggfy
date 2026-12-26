#define WIN32_LEAN_AND_MEAN
#include "audio_history.h"
#include "ogg_history_core.h"
#include "ogg_tags.h"
#include "flac_history_core.h"
#include "../tooling/history_settings.h"
#include "../tooling/runtime_paths.h"
#include "download_policy.h"
#include "../tooling/hook_init_state.h"
#include "../tooling/hook_rollback.h"
#include "metadata_bridge.h"
#include "playback_quality.h"
#include "auto_skip.h"
#include "../tooling/async_log.h"
#include "stream_dump.h"
#include "../tooling/hook_diagnostics.h"
#include <array>
#include "../tooling/bounded_queue.h"
#include "../tooling/binary.h"
#include "../tooling/srw_guard.h"
#include "../tooling/connectivity_diagnostics.h"
#include <optional>
#include <atomic>
#include "library_layout.h"
#include "existing_quality.h"
#include "file_publication.h"
#include "../tooling/fnv1a.h"
#include "publication_job.h"
#include "tag_memory_plan.h"
#include "../ui/recent_downloads.h"
#include "../ui/marked_catalog.h"
#include "../ui/song_destination.h"
#include "metadata_update_windows.h"
#include "metadata_update_core.h"
#include "media_session.h"
#include "recording_metadata.h"
#include "recording_provenance.h"
#include "retired_match_evidence.h"
#include "../tooling/retry_schedule.h"
#include "../tooling/windows_handle.h"
#include "matcher_diagnostics.h"
#include "image_info.h"
#include "aac_stream.h"
#include "mp3_header.h"
#include "mp3_stream.h"
#include "mp3_encoder.h"
#include "media_transcode.h"
#include "mp3_output.h"
#include "../tooling/spotify_hook_discovery.h"
#include "decoded_output_speed.h"
#include "decoder_ownership.h"
#include "playback_identity_bridge.h"
#include "recording_formats.h"
#include "recording_file.h"
#include "../vendor/minhook/include/MinHook.h"
#include <objbase.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <limits>
#include <memory>
#include <type_traits>
#include <utility>
#include <vector>

namespace {
using namespace history;
using DecodedProcess=void*(*)(void*,void*,decoded_output::Span*,decoded_output::Span*,bool);
DecodedProcess original_decoded_process=nullptr;
void* decoded_sink_target=nullptr;
using PlaybackPump=int(*)(void*,void*,void*);
PlaybackPump original_playback_pump=nullptr;
std::atomic<bool> playback_identity_available{false};
std::int32_t playback_pump_decoder_offset=0;
playback_identity::DiagnosticBridge playback_identity_bridge;
SRWLOCK playback_identity_lock=SRWLOCK_INIT;
std::uint64_t playback_identity_sequence=0; // Protected by playback_identity_lock.
std::atomic<double> playback_identity_refresh_floor{0};
std::uint64_t playback_identity_metadata_generation=0;
// Absolute player-state field offset, learned from a unique full metadata ID.
// Published separately so decoder boundaries never depend on the worker lock.
std::atomic<int> playback_id_state_offset{-1};
decoded_output::Accelerator decoded_accelerator;
std::atomic<bool> decoded_fallback_requested{false};
enum class DecodedFallbackReason : unsigned {
    None,MissingSpan,DecodedSpan,EncodedSpan,MissingOwner,OddSamples,UnsupportedSpeed
};
std::atomic<unsigned> decoded_fallback_reason{0};
hooks::CallbackCounter audio_callbacks;
SRWLOCK audio_hook_lock=SRWLOCK_INIT;
std::array<void*,2> installed_audio_hooks{}; // Protected by audio_hook_lock.
enum class AudioEventKind : unsigned { OggPage=0,FlacBegin=1,FlacBytes=2,
#ifndef NDEBUG
    // Retained for archived callback replay; installed hooks emit encoded bytes.
    FlacFrame=3,FlacError=4,FlacEnd=5,
#endif
    AacBegin=6,AacBytes=7,Mp3Begin=8,Mp3Bytes=9,Mp3Boundary=10,EncodedBytes=11,DecodedPcm=12 };
enum class FlacErrorSource : unsigned { None,ReadCallback,FrameCallback,DecoderCallback };
struct Slot { uintptr_t context; unsigned length; double time; AudioEventKind kind;unsigned epoch; uint64_t input_length;
    uint64_t sequence,input_generation;
    uint32_t format; bool capture;
    FlacErrorSource error_source;
    uint64_t requested,returned; unsigned char bytes[65307]; };
static_assert(std::is_standard_layout<Slot>::value&&std::is_trivially_copyable<Slot>::value,
              "capture queue copies the event header and occupied payload bytes");
constexpr size_t max_decoded_callback_bytes=1024*1024;
constexpr size_t max_decoded_callback_floats=1024*1024;
// A 10x decoder can deliver more than 128 maximum-sized compressed callbacks
// while the worker performs final cache reconciliation. Keep that bounded burst
// in RAM instead of invalidating an otherwise complete next capture.
constexpr unsigned capacity=256;
Slot* queue;
unsigned head=0,tail=0,count=0;
// PCM has its own fixed admission budget. These BSS pages are touched only
// when conversion is enabled; encoder pressure cannot occupy native slots.
constexpr unsigned pcm_capacity=128;
std::array<Slot,pcm_capacity> pcm_queue;
unsigned pcm_head=0,pcm_tail=0,pcm_count=0;
SRWLOCK queue_lock=SRWLOCK_INIT;
HANDLE event;
volatile LONG dropped=0;
struct CaptureQueueLossEntry {uintptr_t context=0;unsigned epoch=0;uint64_t input_generation=0;};
struct CaptureQueueLossBatch {
    std::array<CaptureQueueLossEntry,32> entries{};
    unsigned count=0;
    uint64_t reports=0;
    bool global=false;
};
CaptureQueueLossBatch capture_queue_losses;
struct DecodedActivitySlot {
    uintptr_t context=0;
    uint64_t calls=0;
    uint64_t produced_floats=0;
    uint64_t consumed_bytes=0;
    uint64_t kept_floats=0;
    double first=0;
    double last=0;
    unsigned epoch=0;
    uint64_t first_sequence=0;
    uint64_t last_sequence=0;
};
constexpr unsigned decoded_activity_capacity=256;
std::array<DecodedActivitySlot,decoded_activity_capacity> decoded_activity_queue{};
unsigned decoded_activity_head=0,decoded_activity_tail=0,decoded_activity_count=0;
volatile LONG decoded_activity_dropped=0;
LONG decoded_activity_loss_seen=0;
uint64_t producer_sequence=0;
enum class DecoderInputState : unsigned char { Empty,Probing,Capturing,Rejected };
struct DecoderInputSlot {
    uintptr_t context=0;unsigned epoch=0;DecoderInputState state=DecoderInputState::Empty;
    uint64_t generation=0,clean_previous_pcm_generation=0;
    std::array<unsigned char,16> playback_id{};bool identity_known=false;
    unsigned callbacks=0;bool prior_inflight=false;
    bool pcm_rejected=false;
};
std::array<DecoderInputSlot,32> decoder_inputs{};
unsigned decoder_input_next=0;uint64_t decoder_input_generation=0;
std::array<uint64_t,16> ownership_output_logged{};
unsigned ownership_output_logged_count=0,ownership_output_logged_next=0;
std::atomic<bool> quality_enabled{false};
static std::atomic<bool> workers_running{false};
std::wstring output;
size_t memory_limit=size_t{kDefaultBufferedMiB}*1024*1024;
static double Now() { return double(GetTickCount64())/1000.0; }
static void Log(LogKind kind,const char* message) noexcept {
    try {
    LogEvent(kind,kind==LogKind::Diagnostic?"audio":kind==LogKind::Warning?"warning":
        kind==LogKind::Failure?"failed":"activity",message);
    } catch(...) { /* Logging is optional even when memory is exhausted. */ }
}
static void DecisionLog(const char* message) noexcept {
    Log(LogKind::Diagnostic,message);
    stream_dump::Decision(message);
}
// Hooks only record numeric counters/POD events. Formatting and disk queuing
// belong to the worker. Independent exchanges make interval metrics approximate
// under concurrency; maxima are latency evidence, not a tracing profiler.
struct TimingSample {
    std::atomic<uint64_t> count{0},maximum{0};
    void Add(uint64_t ticks) noexcept {
        count.fetch_add(1,std::memory_order_relaxed);
        auto prior=maximum.load(std::memory_order_relaxed);
        for(unsigned attempt=0;attempt<4 && prior<ticks;++attempt)
            if(maximum.compare_exchange_weak(prior,ticks,std::memory_order_relaxed))break;
    }
};
static TimingSample decoder_timing;
static TimingSample producer_wait_timing,producer_hold_timing,consumer_hold_timing;
static uint64_t DiagnosticTick() noexcept {
    LARGE_INTEGER value{};
    return QueryPerformanceCounter(&value)?uint64_t(value.QuadPart):0;
}
struct NativeTimer {
    TimingSample& sample;
    uint64_t began;
    explicit NativeTimer(TimingSample& target):sample(target),began(HookDiagnosticsEnabled()?DiagnosticTick():0) {}
    void Finish() noexcept {
        if(began) {const auto end=DiagnosticTick();if(end>=began)sample.Add(end-began);began=0;}
    }
};
struct QueueGuard {
    uint64_t began,acquired;
    bool producer;
    explicit QueueGuard(bool writing=true):began(HookDiagnosticsEnabled()?DiagnosticTick():0),acquired(0),producer(writing) {
        AcquireSRWLockExclusive(&queue_lock);
        if(began)acquired=DiagnosticTick();
    }
    ~QueueGuard() {
        const auto end=acquired?DiagnosticTick():0;
        ReleaseSRWLockExclusive(&queue_lock);
        // Count after releasing: metric updates never extend the critical section.
        if(acquired>=began && began && end>=acquired) {
            if(producer) {producer_wait_timing.Add(acquired-began);producer_hold_timing.Add(end-acquired);}
            else consumer_hold_timing.Add(end-acquired);
        }
    }
    QueueGuard(const QueueGuard&)=delete;
    QueueGuard& operator=(const QueueGuard&)=delete;
};
static void RecordCaptureQueueLossLocked(uintptr_t context,unsigned epoch,uint64_t generation=0) noexcept {
    auto& batch=capture_queue_losses;
    InterlockedIncrement(&dropped);++batch.reports;
    if(batch.global)return;
    if(context) {
        for(unsigned i=0;i<batch.count;++i) {
            const auto& prior=batch.entries[i];
            if(prior.context==context&&prior.epoch==epoch&&prior.input_generation==generation)return;
        }
        if(batch.count<batch.entries.size()) {
            batch.entries[batch.count++]={context,epoch,generation};
            return;
        }
    }
    batch.global=true;batch.count=0;
}
static CaptureQueueLossBatch TakeCaptureQueueLosses() noexcept {
    QueueGuard guard(false);
    if(!capture_queue_losses.count&&!capture_queue_losses.global)return {};
    return std::exchange(capture_queue_losses,{});
}
static void ResetCaptureQueueLosses() noexcept {
    QueueGuard guard(false);capture_queue_losses={};
    InterlockedExchange(&dropped,0);
}
static unsigned SlotsFor(size_t bytes) noexcept {
    return bytes?1+unsigned((bytes-1)/sizeof(Slot::bytes)):0;
}
// Caller holds the queue lock and has reserved space for the entire event.
static void FillAudioSlotLocked(Slot& slot,uintptr_t context,AudioEventKind kind,const unsigned char* bytes,
                                size_t length,double time,unsigned epoch,uint64_t generation) noexcept {
    slot.context=context;slot.kind=kind;slot.length=unsigned(length);
    slot.time=time;slot.epoch=epoch;slot.capture=true;slot.sequence=++producer_sequence;
    slot.input_generation=generation;slot.format=0;
    if(length)memcpy(slot.bytes,bytes,length);
}
static Slot& PushEncodedSlotLocked(uintptr_t context,AudioEventKind kind,const unsigned char* bytes,
                                  size_t length,double time,unsigned epoch,uint64_t generation) noexcept {
    auto& slot=queue[tail];FillAudioSlotLocked(slot,context,kind,bytes,length,time,epoch,generation);
    tail=(tail+1)%capacity;++count;
    return slot;
}
static Slot& PushPcmSlotLocked(uintptr_t context,const unsigned char* bytes,size_t length,
                              double time,unsigned epoch,uint64_t generation) noexcept {
    auto& slot=pcm_queue[pcm_tail];
    FillAudioSlotLocked(slot,context,AudioEventKind::DecodedPcm,bytes,length,time,epoch,generation);
    pcm_tail=(pcm_tail+1)%pcm_capacity;++pcm_count;return slot;
}
static DecoderInputSlot* DecoderInput(uintptr_t context,unsigned epoch) noexcept {
    for(auto& probe:decoder_inputs)if(probe.context==context&&probe.epoch==epoch)return &probe;
    for(auto& probe:decoder_inputs)if(probe.state==DecoderInputState::Empty) {
        probe={};probe.context=context;probe.epoch=epoch;probe.state=DecoderInputState::Probing;probe.generation=++decoder_input_generation;return &probe;
    }
    auto& probe=decoder_inputs[decoder_input_next++%decoder_inputs.size()];
    if(probe.state==DecoderInputState::Capturing)RecordCaptureQueueLossLocked(probe.context,probe.epoch,0);
    probe={};probe.context=context;probe.epoch=epoch;probe.state=DecoderInputState::Probing;probe.generation=++decoder_input_generation;return &probe;
}
static uint64_t DecoderInputGeneration(uintptr_t context,unsigned epoch,bool entering=false) noexcept {
    if(!queue||!context)return 0;
    QueueGuard guard;auto* probe=DecoderInput(context,epoch);if(entering)++probe->callbacks;return probe->generation;
}
static void FinishInputCallback(uintptr_t context,unsigned epoch,uint64_t generation) noexcept {
    if(!generation)return;
    QueueGuard guard;
    for(auto& probe:decoder_inputs)if(probe.context==context&&probe.epoch==epoch&&probe.generation==generation) {
        if(probe.callbacks)--probe.callbacks;
        return;
    }
}
static void QueuePlaybackBoundary(uintptr_t context,unsigned epoch,
                              const std::array<unsigned char,16>& instance,double time) noexcept {
    if(!queue||!context)return;
    QueueGuard guard;auto* probe=DecoderInput(context,epoch);
    if(probe->identity_known&&probe->playback_id==instance)return;
    if(!probe->identity_known){
        probe->playback_id=instance;probe->identity_known=true;
        if(probe->state==DecoderInputState::Capturing&&count<capacity) {
            auto& boundary=PushEncodedSlotLocked(context,AudioEventKind::Mp3Boundary,nullptr,0,time,epoch,probe->generation);
            boundary.format=2;boundary.input_length=probe->generation;
            if(event)SetEvent(event);
        }
        return;
    }
    // A native instance change is an ordered stream boundary even when the
    // decoder address is reused. The codec reader validates the source boundary.
    const auto prior_generation=probe->generation;
    const bool clean_pcm=probe->state!=DecoderInputState::Rejected&&!probe->pcm_rejected&&
        !probe->prior_inflight&&!probe->callbacks&&!probe->clean_previous_pcm_generation;
    // All callbacks in the old generation have already queued their whole
    // PCM spans. Keep one alias until its ordered boundary is consumed.
    probe->clean_previous_pcm_generation=clean_pcm?prior_generation:0;
    probe->prior_inflight=probe->prior_inflight||probe->callbacks!=0;probe->callbacks=0;
    probe->generation=++decoder_input_generation;
    probe->pcm_rejected=false;
    probe->playback_id=instance;if(probe->state!=DecoderInputState::Capturing)probe->state=DecoderInputState::Probing;
    if(count==capacity){RecordCaptureQueueLossLocked(context,epoch,0);probe->state=DecoderInputState::Rejected;return;}
    auto& boundary=PushEncodedSlotLocked(context,AudioEventKind::Mp3Boundary,instance.data(),instance.size(),time,epoch,probe->generation);
    boundary.format=probe->prior_inflight?1:0;boundary.input_length=prior_generation;
    boundary.requested=clean_pcm?prior_generation:0;
    if(event)SetEvent(event);
}
// All audio formats enter through the same audited dispatcher. Copy only the
// consumed span; parsing and allocation remain on the worker thread.
static void QueueEncoded(uintptr_t context,const unsigned char* bytes,size_t length,
                         double time,unsigned epoch,uint64_t generation,
                         const float* pcm=nullptr,size_t floats=0,bool observe_pcm=false) noexcept {
    if(!queue||!context||(!length&&!observe_pcm)||(length&&!bytes))return;
    QueueGuard guard;auto* probe=DecoderInput(context,epoch);
    if(probe->generation!=generation||probe->state==DecoderInputState::Rejected)return;
    if(length>max_decoded_callback_bytes||SlotsFor(length)>capacity-count) {
        RecordCaptureQueueLossLocked(context,epoch);probe->state=DecoderInputState::Rejected;
        if(event)SetEvent(event);
        return;
    }
    probe->state=DecoderInputState::Capturing;
    const auto callback_begin=producer_sequence+1;
    while(length) {
        const auto amount=std::min(length,sizeof(Slot::bytes));
        PushEncodedSlotLocked(context,AudioEventKind::EncodedBytes,bytes,amount,time,epoch,generation);
        bytes+=amount;length-=amount;
    }
    if(observe_pcm&&!probe->pcm_rejected) {
        if(floats>max_decoded_callback_floats) {
            probe->pcm_rejected=true;if(event)SetEvent(event);return;
        }
        constexpr size_t pcm_slot_bytes=sizeof(Slot::bytes)/sizeof(float)/2*2*sizeof(float);
        const auto pcm_bytes=floats*sizeof(float);
        const auto needed=pcm_bytes?1+unsigned((pcm_bytes-1)/pcm_slot_bytes):1;
        if((floats%2)||(floats&&!pcm)||needed>pcm_capacity-pcm_count)probe->pcm_rejected=true;
        else {
            size_t remaining=pcm_bytes;const auto* input=reinterpret_cast<const unsigned char*>(pcm);
            do {
                const auto amount=std::min(remaining,pcm_slot_bytes);
                auto& slot=PushPcmSlotLocked(context,input,amount,time,epoch,generation);
                slot.requested=callback_begin;slot.input_length=floats;
                slot.returned=pcm_bytes-remaining;slot.format=remaining==amount?1:0;
                if(amount)input+=amount;
                remaining-=amount;
            } while(remaining);
        }
    }
    if(event)SetEvent(event);
}
static void ResetDecoderInputs() noexcept {
    AcquireSRWLockExclusive(&queue_lock);decoder_inputs={};decoder_input_next=0;
    pcm_head=pcm_tail=pcm_count=0;
    ReleaseSRWLockExclusive(&queue_lock);
}
static void LogTiming() {
    if(!HookDiagnosticsEnabled())return;
    LARGE_INTEGER frequency{};
    if(!QueryPerformanceFrequency(&frequency)||frequency.QuadPart<=0)return;
    const double milliseconds=1000.0/double(frequency.QuadPart);
    struct Metric {
        const char* name;
        TimingSample* sample;
        uint64_t count=0;
        double maximum_ms=0;
    };
    std::array<Metric,4> metrics{{
        {"decoder",&decoder_timing},{"queue-producer-wait",&producer_wait_timing},
        {"queue-producer-hold",&producer_hold_timing},{"queue-consumer-hold",&consumer_hold_timing}
    }};
    size_t worst=0;
    for(size_t i=0;i<metrics.size();++i) {
        auto& metric=metrics[i];
        metric.count=metric.sample->count.exchange(0,std::memory_order_relaxed);
        metric.maximum_ms=double(metric.sample->maximum.exchange(0,std::memory_order_relaxed))*milliseconds;
        if(metric.maximum_ms>metrics[worst].maximum_ms)worst=i;
    }
    // Log slow samples without a periodic heartbeat.
    if(metrics[worst].maximum_ms<10)return;
    char line[300];snprintf(line,sizeof(line),
        "hook timing reason=slow worst=%s count=%llu max_ms=%.3f threshold_ms=10 decoder_ms=%.3f queue_wait_ms=%.3f producer_hold_ms=%.3f consumer_hold_ms=%.3f callbacks_now=%u",
        metrics[worst].name,static_cast<unsigned long long>(metrics[worst].count),metrics[worst].maximum_ms,
        metrics[0].maximum_ms,metrics[1].maximum_ms,metrics[2].maximum_ms,metrics[3].maximum_ms,
        audio_callbacks.Active());
    Log(LogKind::Diagnostic,line);
}
static void LogConnectivity() {
    if(!DebugLoggingEnabled())return;
    const auto value=LastConnectivity();
    if(!value.known)return;
    static ConnectivityObservation previous;
    if(previous.known&&previous.flags_valid==value.flags_valid&&previous.result==value.result&&
       previous.original==value.original&&previous.effective==value.effective)return;
    previous=value;
    const auto now=GetTickCount64();
    char line[240];snprintf(line,sizeof(line),
        "network observation=last-NLM age_ms=%llu hr=0x%08lX flags_known=%d original=0x%lX effective=0x%lX; stream reachability unknown",
        static_cast<unsigned long long>(now>=value.observed_ms?now-value.observed_ms:0),
        static_cast<unsigned long>(uint32_t(value.result)),value.flags_valid,
        static_cast<unsigned long>(value.original),static_cast<unsigned long>(value.effective));Log(LogKind::Diagnostic,line);
}
static const char* PlaybackStatus(int value) {
    switch(value) {
        case 0:return "closed";case 1:return "opened";case 2:return "changing";
        case 3:return "stopped";case 4:return "playing";case 5:return "paused";
        default:return "unknown";
    }
}
struct PlaybackDiagnostics {
    bool known=false,playing=false;
    int status=-1;
    std::string key;
    double position=0,observed=0;
    void Observe(const Media& media,double at,uint64_t sequence,const char* snapshot="ready") {
        if(!DebugLoggingEnabled()){known=false;return;}
        const auto next_key=media.Key();
        const bool changed=known && next_key!=key;
        const double elapsed=known?at-observed:0;
        const double movement=known?media.position-position:0;
        const bool jump=known&&!changed&&(movement<-.75 || movement>std::max(0.0,elapsed)+.75);
        if(!known||changed||media.playing!=playing||media.playback_status!=status||jump) {
            char line[380];snprintf(line,sizeof(line),
                "playback observation=%s state=%s raw=%d playing=%d pos=%.3f/%.3f movement=%.3f elapsed=%.3f mono=%.3f seq=%llu track_changed=%d snapshot=%s movement_ms=%.3f elapsed_ms=%.3f; initiator=unknown",
                !known?"baseline":jump?"timeline-jump":"transition",PlaybackStatus(media.playback_status),media.playback_status,
                media.playing,media.position,media.duration,movement,elapsed,at,
                static_cast<unsigned long long>(sequence),changed,snapshot,movement*1000,elapsed*1000);Log(LogKind::Diagnostic,line);
            LogConnectivity();
        }
        known=true;playing=media.playing;status=media.playback_status;
        key=next_key;position=media.position;observed=at;
    }
};
// Profiling is independent of playback state: paused/idle periods still drain
// interval counters, but basic diagnostics never query callback timers.
static void DrainTiming(double now,double& deadline) {
    if(!HookDiagnosticsEnabled()||now<deadline)return;
    LogTiming();deadline=now+10;
}
static const char* DiscoveryFailure(spotify::DiscoveryResult result) {
    switch(result) {
        case spotify::DiscoveryResult::InvalidImage:return "invalid PE image";
        case spotify::DiscoveryResult::MissingTarget:return "required instruction anchor missing";
        case spotify::DiscoveryResult::AmbiguousTarget:return "instruction anchor is ambiguous";
        case spotify::DiscoveryResult::InconsistentLayout:return "target layout failed structural checks";
        case spotify::DiscoveryResult::Found:return "none";
    }
    return "unknown discovery failure";
}

static bool Pop(Slot& s) {
    bool ready=false;
    {
        QueueGuard guard(false);
        while(count&&queue[head].kind==AudioEventKind::EncodedBytes) {
            const auto& queued=queue[head];bool accepted=false;
            for(const auto& probe:decoder_inputs)if(probe.context==queued.context&&probe.epoch==queued.epoch&&
                (probe.generation!=queued.input_generation||probe.state!=DecoderInputState::Rejected)){accepted=true;break;}
            if(accepted)break;
            head=(head+1)%capacity;--count;
        }
        ready=count!=0||pcm_count!=0;
        if(ready) {
            const bool pcm=pcm_count&&(!count||pcm_queue[pcm_head].sequence<queue[head].sequence);
            const auto& queued=pcm?pcm_queue[pcm_head]:queue[head];
            std::memcpy(&s,&queued,offsetof(Slot,bytes)+queued.length);
            if(pcm){pcm_head=(pcm_head+1)%pcm_capacity;--pcm_count;}
            else {head=(head+1)%capacity;--count;}
        }
    }
    return ready;
}
static uint64_t SaturatingAdd(uint64_t left,uint64_t right) noexcept {
    return left>std::numeric_limits<uint64_t>::max()-right?
        std::numeric_limits<uint64_t>::max():left+right;
}
static void QueueDecodedActivity(uintptr_t context,size_t produced,size_t consumed,size_t kept,
                                 double time,unsigned epoch,uint64_t expected_generation=0) noexcept {
    AcquireSRWLockExclusive(&queue_lock);
    if(expected_generation) {
        bool current=false;for(const auto& probe:decoder_inputs)
            if(probe.context==context&&probe.epoch==epoch&&probe.generation==expected_generation){current=true;break;}
        if(!current){RecordCaptureQueueLossLocked(context,epoch,expected_generation);ReleaseSRWLockExclusive(&queue_lock);return;}
    }
    const auto sequence=++producer_sequence;
    if(decoded_activity_count) {
        const auto previous=(decoded_activity_tail+decoded_activity_capacity-1)%decoded_activity_capacity;
        auto& slot=decoded_activity_queue[previous];
        if(slot.context==context&&slot.epoch==epoch&&slot.last_sequence+1==sequence) {
            slot.calls=SaturatingAdd(slot.calls,1);
            slot.produced_floats=SaturatingAdd(slot.produced_floats,produced);
            slot.consumed_bytes=SaturatingAdd(slot.consumed_bytes,consumed);
            slot.kept_floats=SaturatingAdd(slot.kept_floats,kept);
            slot.last=time;slot.last_sequence=sequence;
            ReleaseSRWLockExclusive(&queue_lock);
            if(event)SetEvent(event);
            return;
        }
    }
    if(decoded_activity_count==decoded_activity_capacity) {
        InterlockedIncrement(&decoded_activity_dropped);
    } else {
        auto& slot=decoded_activity_queue[decoded_activity_tail];
        slot={context,1,produced,consumed,kept,time,time,epoch,sequence,sequence};
        decoded_activity_tail=(decoded_activity_tail+1)%decoded_activity_capacity;
        ++decoded_activity_count;
    }
    ReleaseSRWLockExclusive(&queue_lock);
    if(event)SetEvent(event);
}
static bool PopDecodedActivity(DecodedActivitySlot& slot) noexcept {
    AcquireSRWLockExclusive(&queue_lock);
    const bool available=decoded_activity_count!=0;
    if(available) {
        slot=decoded_activity_queue[decoded_activity_head];
        decoded_activity_queue[decoded_activity_head]={};
        decoded_activity_head=(decoded_activity_head+1)%decoded_activity_capacity;
        --decoded_activity_count;
    }
    ReleaseSRWLockExclusive(&queue_lock);
    return available;
}
static void ResetDecodedActivityQueue() noexcept {
    AcquireSRWLockExclusive(&queue_lock);
    decoded_activity_queue={};decoded_activity_head=decoded_activity_tail=decoded_activity_count=0;
    InterlockedExchange(&decoded_activity_dropped,0);decoded_activity_loss_seen=0;
    ReleaseSRWLockExclusive(&queue_lock);
    ResetDecoderInputs();
}
static bool FirstOwnershipOutput(uint64_t owner) noexcept {
    if(!owner)return false;
    for(unsigned index=0;index<ownership_output_logged_count;++index)
        if(ownership_output_logged[index]==owner)return false;
    if(ownership_output_logged_count<ownership_output_logged.size()) {
        ownership_output_logged[ownership_output_logged_count++]=owner;return true;
    }
    ownership_output_logged[ownership_output_logged_next]=owner;
    ownership_output_logged_next=(ownership_output_logged_next+1)%ownership_output_logged.size();
    return true;
}
static void DrainDecodedActivity(ownership::DecoderOwnershipTracker& tracker,unsigned epoch) {
    const auto losses=InterlockedCompareExchange(&decoded_activity_dropped,0,0);
    if(losses!=decoded_activity_loss_seen) {
        decoded_activity_loss_seen=losses;
        tracker.ObservationLost(ownership::ObservationLoss::DecodedQueue,Now());
        if(DebugLoggingEnabled()||stream_dump::Enabled())DecisionLog("ownership event=loss source=decoded-queue");
    }
    DecodedActivitySlot slot{};
    while(PopDecodedActivity(slot)) {
        if(slot.epoch!=epoch) {
            if(DebugLoggingEnabled()||stream_dump::Enabled())DecisionLog("ownership event=loss source=decoded-epoch-mismatch");
            tracker.ObservationLost(ownership::ObservationLoss::Epoch,slot.last);continue;
        }
        uintptr_t owner=0;
        if(!ownership::NormalizeDecoderOwner(slot.context,0,owner)) {
            if(DebugLoggingEnabled()||stream_dump::Enabled())DecisionLog("ownership event=loss source=invalid-decoder-owner");
            tracker.ObservationLost(ownership::ObservationLoss::DecodedQueue,slot.last);continue;
        }
        ownership::DecodedActivity activity{};activity.owner=owner;activity.calls=slot.calls;
        activity.produced_floats=slot.produced_floats;activity.consumed_bytes=slot.consumed_bytes;
        activity.kept_floats=slot.kept_floats;activity.first=slot.first;activity.last=slot.last;
        activity.epoch=slot.epoch;activity.sequence=slot.first_sequence;
        activity.last_sequence=slot.last_sequence;tracker.ObserveDecoded(activity);
        const auto token=tracker.OwnerToken(owner);
        if(slot.produced_floats&&(DebugLoggingEnabled()||stream_dump::Enabled())&&FirstOwnershipOutput(token)) {
            char line[260];snprintf(line,sizeof(line),
                "ownership event=output-first owner=%llu calls=%llu produced=%llu consumed=%llu kept=%llu mono=%.3f",
                static_cast<unsigned long long>(token),static_cast<unsigned long long>(slot.calls),
                static_cast<unsigned long long>(slot.produced_floats),
                static_cast<unsigned long long>(slot.consumed_bytes),
                static_cast<unsigned long long>(slot.kept_floats),slot.first);
            DecisionLog(line);
        }
    }
}
static bool AdvancedSpan(const decoded_output::Span& before,const decoded_output::Span& after,
                         size_t element,size_t& consumed) noexcept {
    consumed=0;
    if(after.size>before.size||(!before.data&&before.size)||(!after.data&&after.size))return false;
    consumed=before.size-after.size;
    if(consumed>std::numeric_limits<size_t>::max()/element)return false;
    const auto address=reinterpret_cast<uintptr_t>(before.data);
    const auto bytes=consumed*element;
    return address<=std::numeric_limits<uintptr_t>::max()-bytes &&
           reinterpret_cast<uintptr_t>(after.data)==address+bytes;
}
static void RequestDecodedFallback(DecodedFallbackReason reason) noexcept {
    unsigned empty=unsigned(DecodedFallbackReason::None);
    decoded_fallback_reason.compare_exchange_strong(
        empty,unsigned(reason),std::memory_order_release,std::memory_order_relaxed);
    decoded_fallback_requested.store(true,std::memory_order_release);
}
static void* DecodedSinkHook(void* context,void* result,decoded_output::Span* decoded,
                             decoded_output::Span* encoded,bool mode) {
    auto callback=audio_callbacks.Enter();
    const auto decoded_before=decoded?*decoded:decoded_output::Span{};
    const auto encoded_before=encoded?*encoded:decoded_output::Span{};
    const bool dumping=stream_dump::Enabled();const auto dump_epoch=dumping?CaptureEpoch():0;
    const auto dump_started=dumping?Now():0;
    const auto input_epoch=CaptureEpoch();
    const auto input_generation=(DownloadsEnabled()||quality_enabled.load(std::memory_order_relaxed))?DecoderInputGeneration(reinterpret_cast<uintptr_t>(context),input_epoch,true):0;
    NativeTimer timing(decoder_timing);
    auto* native_result=original_decoded_process(context,result,decoded,encoded,mode);
    const auto native_error=GetLastError();
    timing.Finish();
    const bool was_enabled=decoded_accelerator.Enabled();
    const auto speed=CaptureSpeed();size_t produced=0,consumed=0,kept=0;
    DecodedFallbackReason failure=DecodedFallbackReason::None;
    bool decoded_valid=false,encoded_valid=false;
    if(!decoded||!encoded)failure=DecodedFallbackReason::MissingSpan;
    else {
        decoded_valid=AdvancedSpan(decoded_before,*decoded,sizeof(float),produced);
        encoded_valid=AdvancedSpan(encoded_before,*encoded,1,consumed);
        if(!decoded_valid||produced>max_decoded_callback_floats)failure=DecodedFallbackReason::DecodedSpan;
        else if(!encoded_valid||consumed>max_decoded_callback_bytes)failure=DecodedFallbackReason::EncodedSpan;
    }
    const bool valid=failure==DecodedFallbackReason::None;
    if(dumping&&encoded_valid&&consumed)
        stream_dump::Input(reinterpret_cast<uintptr_t>(context),dump_epoch,static_cast<const unsigned char*>(encoded_before.data),consumed,dump_started,Now(),valid);
    if(!valid) {
        {QueueGuard guard;RecordCaptureQueueLossLocked(reinterpret_cast<uintptr_t>(context),input_epoch);
         if(context){auto* probe=DecoderInput(reinterpret_cast<uintptr_t>(context),input_epoch);probe->state=DecoderInputState::Rejected;}}
        decoded_accelerator.Disable();InterlockedIncrement(&decoded_activity_dropped);
        if(event)SetEvent(event);
    } else {
        kept=produced;
        if(speed>1&&produced) {
            const auto keep=decoded_accelerator.Keep(context,produced,speed);
            decoded->data=reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(decoded_before.data)+keep*sizeof(float));
            decoded->size=decoded_before.size-keep;
            kept=keep;
        }
        if(was_enabled&&!decoded_accelerator.Enabled()) {
            failure=!context?DecodedFallbackReason::MissingOwner:
                !capture_speed::Supported(speed)?DecodedFallbackReason::UnsupportedSpeed:
                DecodedFallbackReason::OddSamples;
        }
        const auto time=Now();const auto epoch=CaptureEpoch();
        const bool pcm=DownloadsEnabled()&&Mp3RealtimeEnabled();
        if((DownloadsEnabled()||quality_enabled.load(std::memory_order_relaxed))&&(consumed||pcm)&&epoch==input_epoch)
            QueueEncoded(reinterpret_cast<uintptr_t>(context),static_cast<const unsigned char*>(encoded_before.data),consumed,time,epoch,input_generation,
                pcm?static_cast<const float*>(decoded_before.data):nullptr,pcm?produced:0,pcm);
        if(epoch==input_epoch)QueueDecodedActivity(reinterpret_cast<uintptr_t>(context),produced,consumed,kept,time,epoch,input_generation);
    }
    FinishInputCallback(reinterpret_cast<uintptr_t>(context),input_epoch,input_generation);
    if(was_enabled&&!decoded_accelerator.Enabled())RequestDecodedFallback(failure);
    SetLastError(native_error);return native_result;
}
static int PlaybackPumpHook(void* owner,void* second,void* third) {
    const auto incoming_error=GetLastError();
    auto callback=audio_callbacks.Enter();
    const auto call_original=[&] {
        SetLastError(incoming_error);return original_playback_pump(owner,second,third);
    };
    if(owner&&playback_pump_decoder_offset>0) {
        uintptr_t decoder=0;
        std::memcpy(&decoder,static_cast<const unsigned char*>(owner)+playback_pump_decoder_offset,sizeof(decoder));
        if(!decoder)return call_original();
        playback_identity::PlayerPath path{0x78,0x1e8,0};
        const auto read=[](const void* source,void* destination,size_t size) noexcept {
            SIZE_T copied=0;
            return ReadProcessMemory(GetCurrentProcess(),source,destination,size,&copied)&&copied==size;
        };
        const auto epoch=CaptureEpoch();const auto observed_at=Now();
        const auto owner_address=reinterpret_cast<uintptr_t>(owner);
        auto offset=playback_id_state_offset.load(std::memory_order_acquire);
        if(offset<0&&TryAcquireSRWLockExclusive(&playback_identity_lock)) {
            if(playback_identity_bridge.NeedsPlayerState(owner_address,decoder,epoch,observed_at)) {
                std::array<unsigned char,playback_identity::kPlayerStateSearchBytes> state{};
                const auto readable=playback_identity::ReadPlayerState(owner,path,read,state);
                if(readable) {
                    const auto sequence=++playback_identity_sequence;
                    playback_identity_bridge.ObservePlayerState(owner_address,decoder,epoch,sequence,state,observed_at,readable);
                } else playback_identity_bridge.PlayerStateUnreadable();
                if(event)SetEvent(event);
            }
            const auto location=playback_identity_bridge.Location();
            if(location.status==playback_identity::LocationStatus::Verified) {
                offset=int(location.offset);playback_id_state_offset.store(offset,std::memory_order_release);
            }
            ReleaseSRWLockExclusive(&playback_identity_lock);
        }
        playback_identity::Instance instance{};
        std::array<unsigned char,playback_identity::kPlayerFieldBytes> field{};
        path.playback_id_offset=offset<0?0:size_t(offset);
        if(offset>=0&&playback_identity::ReadPlaybackInstance(owner,path,read,instance,&field)) {
            // Decoder boundaries must be queued before native processing even
            // when the metadata worker currently owns the diagnostic lock.
            stream_dump::Playback(decoder,epoch,instance.bytes,observed_at,&field);
            if(DownloadsEnabled()||quality_enabled.load(std::memory_order_relaxed))QueuePlaybackBoundary(decoder,epoch,instance.bytes,observed_at);
            if(!TryAcquireSRWLockExclusive(&playback_identity_lock))return call_original();
            const auto refresh_floor=playback_identity_refresh_floor.load(std::memory_order_acquire);
            const auto next_sequence=playback_identity_sequence==UINT64_MAX?1:playback_identity_sequence+1;
            if(playback_identity_bridge.Observe(owner_address,decoder,epoch,next_sequence,
                    field.data(),field.size(),playback_identity::SnapshotRole::PlayerPlaybackId,observed_at,refresh_floor)) {
                playback_identity_sequence=next_sequence;
                if(event)SetEvent(event);
            }
            ReleaseSRWLockExclusive(&playback_identity_lock);
        }
    }
    return call_original();
}
static void LogPlaybackIdentityMatch() {
    if(!playback_identity_available.load(std::memory_order_acquire)||!DebugLoggingEnabled())return;
    std::optional<playback_identity::ObservationInfo> observation;
    playback_identity::PlayerLocation location;
    bool lost=false;std::uint64_t calibration_retirements=0;
    AcquireSRWLockExclusive(&playback_identity_lock);
    observation=playback_identity_bridge.TakeObservation();
    lost=playback_identity_bridge.ObservationLost();
    calibration_retirements=playback_identity_bridge.CalibrationRetirements();
    location=playback_identity_bridge.Location();
    ReleaseSRWLockExclusive(&playback_identity_lock);
    static std::uint64_t reported_calibration_retirements=0;
    if(calibration_retirements!=reported_calibration_retirements) {
        reported_calibration_retirements=calibration_retirements;
        char line[200];snprintf(line,sizeof(line),
            "identity-bridge event=calibration-retired count=%llu; unverified snapshots only; native ID observation history unchanged",
            static_cast<unsigned long long>(calibration_retirements));
        Log(LogKind::Diagnostic,line);
    }
    static int reported_location=-1;
    static size_t reported_offset=0,reported_matches=0;
    if(reported_location!=int(location.status)||reported_offset!=location.offset||reported_matches!=location.matches) {
        reported_location=int(location.status);reported_offset=location.offset;reported_matches=location.matches;
        const char* status=location.status==playback_identity::LocationStatus::Verified?"verified":
            location.status==playback_identity::LocationStatus::WaitingMetadata?"waiting-metadata":
            location.status==playback_identity::LocationStatus::WaitingState?"waiting-player-state":
            location.status==playback_identity::LocationStatus::Unreadable?"unreadable-player-state":
            location.status==playback_identity::LocationStatus::Ambiguous?"multiple-id-locations":"id-not-found-in-player-state";
        char line[240];snprintf(line,sizeof(line),
            "identity-bridge event=location status=%s state_offset=0x%zx search_limit=%zu readable_bytes=%zu matches=%zu",
            status,location.offset,playback_identity::kPlayerStateSearchBytes,location.readable_bytes,location.matches);
        Log(LogKind::Diagnostic,line);
    }
    if(observation) {
        const char* role=observation->role==playback_identity::SnapshotRole::Owner?"owner":
            observation->role==playback_identity::SnapshotRole::Decoder?"decoder":"player-id";
        char line[200];snprintf(line,sizeof(line),
            "identity-bridge event=snapshot role=%s owner_generation=%llu epoch=%u sequence=%llu",
            role,
            static_cast<unsigned long long>(observation->owner_generation),observation->epoch,
            static_cast<unsigned long long>(observation->sequence));
        Log(LogKind::Diagnostic,line);
    }
    static bool loss_reported=false;
    if(lost&&!loss_reported) {
        loss_reported=true;
        Log(LogKind::Diagnostic,"identity-bridge event=loss; direct identity disabled for affected evidence");
    }
}
static void SetExpectedPlaybackIdentity(const Media& media,std::uint64_t generation) {
    if(!playback_identity_available.load(std::memory_order_acquire)||media.playback_instance.empty()||!generation)return;
    static std::array<playback_identity::Match,playback_identity::kObservationCapacity> reported{};
    static size_t reported_count=0;
    const bool diagnostics=DebugLoggingEnabled()||stream_dump::Enabled();
    const bool changed=playback_identity_metadata_generation!=generation;
    // The playback callback publishes offsets it verifies after calibration.
    // An unchanged generation needs the lock only for diagnostic snapshots.
    if(!changed&&!diagnostics){reported_count=0;return;}
    std::array<playback_identity::Match,playback_identity::kObservationCapacity> matches{};
    AcquireSRWLockExclusive(&playback_identity_lock);
    const bool accepted=!changed||playback_identity_bridge.SetExpected(media.playback_instance,generation);
    const auto count=accepted&&diagnostics?playback_identity_bridge.QueryMatches(
        media.playback_instance,generation,CaptureEpoch(),matches.data(),matches.size()):0;
    const auto location=playback_identity_bridge.Location();
    if(location.status==playback_identity::LocationStatus::Verified)
        playback_id_state_offset.store(int(location.offset),std::memory_order_release);
    ReleaseSRWLockExclusive(&playback_identity_lock);
    if(!accepted)return;
    if(changed) {
        playback_identity_metadata_generation=generation;
        if(DebugLoggingEnabled()) {
            char line[160];snprintf(line,sizeof(line),
                "identity-bridge event=metadata metadata_generation=%llu normalized=1",
                static_cast<unsigned long long>(generation));
            Log(LogKind::Diagnostic,line);
        }
    }
    for(size_t index=0;diagnostics&&index<count;++index) {
        const auto& match=matches[index];
        bool unchanged=false;
        for(size_t prior=0;prior<reported_count;++prior) {
            const auto& old=reported[prior];
            if(old.metadata_generation==match.metadata_generation&&old.decoder==match.decoder&&
               old.owner_generation==match.owner_generation&&old.epoch==match.epoch&&
               old.role==match.role&&old.representation==match.representation&&old.offset==match.offset)
                {unchanged=true;break;}
        }
        if(unchanged)continue;
        const char* role=match.role==playback_identity::SnapshotRole::Owner?"owner":
            match.role==playback_identity::SnapshotRole::Decoder?"decoder":"player-id";
        char line[340];snprintf(line,sizeof(line),
            "identity-bridge event=match role=%s metadata_generation=%llu owner_generation=%llu epoch=%u sequence=%llu representation=%s offset=0x%zx observed_ms=%.3f",
            role,static_cast<unsigned long long>(match.metadata_generation),
            static_cast<unsigned long long>(match.owner_generation),match.epoch,
            static_cast<unsigned long long>(match.sequence),
            match.representation==playback_identity::Representation::RawBytes?"raw":"ascii-hex",
            match.offset,match.observed_at*1000);
        DecisionLog(line);
    }
    if(diagnostics){reported=matches;reported_count=count;}
    else reported_count=0;
}
static void ResetPlaybackIdentityBridge(bool reset_sequence=false) noexcept {
    AcquireSRWLockExclusive(&playback_identity_lock);
    playback_identity_bridge.Reset();
    if(reset_sequence)playback_identity_sequence=0;
    playback_id_state_offset.store(-1,std::memory_order_release);
    playback_identity_metadata_generation=0;
    ReleaseSRWLockExclusive(&playback_identity_lock);
}
constexpr double mp3_duration_tolerance=.25;
constexpr double rewind_start_position=1.0;
// Each output retains its own validation, prepared bytes and commit receipts.
// The compressed capture and its readers remain owned once by Capture.
struct PublicationState {
    bool lossless=false,aac=false,mp3=false,transcoded=false;
    mutable int final_validation=-1;
    mutable const char* validation_reason="not-evaluated";
    Mp3Info mp3_info;
    bool mp3_source_closed=false;
    double mp3_bound_duration=0;
    std::vector<uint8_t> publication_source;
    PreparedArtifact publication_artifact;
    FormatUpgradeReceipt format_receipt;
    std::wstring committed_destination;
    Quality committed_quality;
    size_t committed_bytes=0;
    bool publication_committed=false,publication_acknowledged=false,publication_source_validated=false;
    std::string publication_error;
    std::optional<ConstructionMemoryDenial> construction_memory_denial;
    std::optional<Publication> publication_result;
    unsigned memory_retry_attempt=0;
    bool Committed() const noexcept {return publication_committed||format_receipt.committed;}
    bool UncommittedConstructionMemoryDenial() const {
        return construction_memory_denial&&!Committed();
    }
    size_t Capacity() const {
        return publication_source.capacity()+publication_artifact.Capacity()+format_receipt.Capacity()+
            committed_destination.capacity()*sizeof(wchar_t)+publication_error.capacity();
    }
};
static_assert(std::is_nothrow_move_constructible<PublicationState>::value&&
              std::is_nothrow_move_assignable<PublicationState>::value,
              "publication output scopes must restore state during exception recovery");
struct Capture : PublicationState {
    RecordCounter stream_counter;
    Stream stream;
    bool metadata=false,ambiguous=false;
    // Experimental PCM conversion is independent of compressed completeness.
    // Keep the native bytes until publication, including after encoder failure.
    Mp3Conversion pcm_mode=Mp3Conversion::Off;
    Mp3EncodingSettings pcm_settings;
    unsigned mp3_timing=0;
    Quality pcm_source_quality;
    std::unique_ptr<Mp3Encoder> pcm_encoder;
    bool pcm_rejected=false,pcm_callback_complete=false,pcm_native_flac=false;
    uint64_t pcm_begin_sequence=0,pcm_end_sequence=0,pcm_generation=0,pcm_confirmed_generation=0;
    uint64_t pcm_source_samples=0;
    double pcm_last=0,pcm_source_duration=0;
    size_t publication_reserved=0;
    // This capture's share of the last capture-store accounting snapshot.
    // Transfers to a publication/audit lease remove exactly this prior charge.
    size_t retained_reserved=0;
    SpacStream spac;
    Mp3Info mp3_scan;
    uint64_t mp3_pending_generation=0,mp3_rewind_predecessor=0;
    size_t mp3_end_checked_bytes=0;
    size_t mp3_marker=std::numeric_limits<size_t>::max(),mp3_cut=std::numeric_limits<size_t>::max();
    bool mp3_source_staged=false,mp3_prior_uncertain=false;
    double mp3_ready_boundary_at=0;
    std::array<unsigned char,playback_identity::kInstanceBytes> mp3_ready_playback_id{};
    FlacInfo flac;
    FlacCoverage coverage;
    FlacCaptureReader flac_source;
#ifndef NDEBUG
    const char* reported_flac_coverage_reason=nullptr;
#endif
    const char* reported_flac_source_reason=nullptr;
    uint64_t flac_input_bytes=0;
    size_t flac_audio_offset=0;
    double born=0,finished=0,identity_closed_at=0;
    uint64_t bytes=0,listen_generation=0;
    double last_input=0;
    unsigned capture_epoch=0;uint64_t mp3_generation=0;
    uintptr_t capture_context=0;
    uintptr_t decoder_owner=0;
    uint64_t capture_token=0;
    uint64_t reported_playback_token=0;
    uint64_t reported_generation=0;
    unsigned reported_ownership_state=~0u;
    unsigned reported_ownership_reason=~0u;
    std::string bound_identity;
    std::optional<RecordingMetadata> association;
    bool exact_identity=false;
    std::vector<uint64_t> inherited_native_generations;
    bool fallback_ambiguous=false;
    uint64_t retention_start=0;
    SYSTEMTIME started_utc{};
    std::optional<PublicationState> original_publication;
    bool failed_output_native=false,original_publication_required=false;
    std::wstring unmatched_name;
    std::vector<UnmatchedAttempt> unmatched_attempts;
    std::string retention_reason;
    std::map<uint64_t,unsigned> matcher_reports;
    std::map<uint64_t,const char*> native_decisions;
    struct NativeNotice {
        uint64_t generation=0;
        double duration=0;
        const char* reason="unknown";
        std::array<char,sizeof("spotify:episode:0000000000000000000000")> uri{};
    } native_notice;
    MatcherSnapshot matcher_snapshot;
    MatcherSnapshotEmissionState matcher_emission;
    uint64_t matcher_signature=0,matcher_diagnostic_id=0;
    bool queue_wait_reported=false,pending_notice_reported=false;
    CompressedBuffer data;
    PublicationState& FailedPublication() noexcept {
        return failed_output_native&&original_publication?*original_publication:*this;
    }
    size_t Capacity() const {
        size_t size=sizeof(Capture)+data.capacity()+flac_source.MemoryUsage()+(aac?spac.MemoryUsage():0)+
            (pcm_encoder?pcm_encoder->Capacity():0)+
            PublicationState::Capacity()+(original_publication?original_publication->Capacity():0)+
            bound_identity.capacity()+retention_reason.capacity()+
            unmatched_name.capacity()*sizeof(wchar_t)+unmatched_attempts.capacity()*sizeof(UnmatchedAttempt)+(matcher_reports.size()+native_decisions.size())*64+
            inherited_native_generations.capacity()*sizeof(uint64_t);
        for(const auto& attempt:unmatched_attempts)size+=(attempt.root.capacity()+attempt.base.capacity())*sizeof(wchar_t);
        if(association) {
            const auto& media=association->media;
            size+=(media.title.capacity()+media.artist.capacity()+media.album.capacity()+
                media.album_artist.capacity()+media.genre.capacity()+media.app.capacity())*sizeof(wchar_t)+
                media.spotify_uri.capacity()+media.playback_instance.capacity();
        }
        return size;
    }
    double Duration() const {
        if(transcoded)return pcm_source_duration;
        if(mp3)return mp3_info.Duration();
        if(aac)return spac.Duration();
        return lossless&&flac.rate?double(flac_source.frames?flac_source.samples:coverage.samples)/flac.rate:stream.Duration();
    }
    bool CompleteCoverage() const {
        if(mp3)return mp3_info.DeclaredComplete()||(mp3_source_closed&&mp3_info.complete);
        if(aac)return spac.Complete();
        return lossless?flac_source.complete:stream.complete;
    }
    Quality Encoding() const {
        if(mp3) {
            const auto& info=mp3_info.rate?mp3_info:mp3_scan;
            return {Codec::Mp3,info.rate,info.channels,0,
                info.Duration()>0?unsigned((info.audio_size*8)/info.Duration()):0};
        }
        if(aac)return {Codec::Aac,spac.info.rate,spac.info.channels,0,0};
        if(lossless)return {Codec::Flac,flac.rate,flac.channels,flac.bits,0};
        return {Codec::Vorbis,stream.rate,stream.channels,0,stream.bitrate};
    }
    uint64_t Samples() const {
        if(mp3)return mp3_info.samples;
        if(aac)return spac.info.total_samples;
        return lossless?(flac_source.frames?flac_source.samples:coverage.samples):uint64_t(stream.samples);
    }
    uint64_t SourceUnits() const {
        if(mp3)return mp3_info.frames;
        if(aac) {
            const auto samples=uint64_t(spac.info.total_samples)+spac.info.priming;
            return spac.info.samples_per_packet?(samples+spac.info.samples_per_packet-1)/spac.info.samples_per_packet:0;
        }
        return lossless?(flac_source.frames?flac_source.frames:coverage.frames):stream.pages;
    }
    const wchar_t* Extension() const {return mp3?L".mp3":aac?L".m4a":lossless?L".flac":L".ogg";}
    const char* Source() const {
        if(transcoded)return "LAME encoded PCM";
        if(mp3)return "native compressed MP3 input";
        if(aac)return "native compressed SpAC AAC packets";
        return lossless?"native compressed FLAC input":"native compressed Ogg pages";
    }
};
class PublicationOutputScope {
    PublicationState& active_;
    PublicationState& stored_;
public:
    PublicationOutputScope(Capture& capture,PublicationState& stored) noexcept:active_(capture),stored_(stored) {
        std::swap(active_,stored_);
    }
    ~PublicationOutputScope() {std::swap(active_,stored_);}
    PublicationOutputScope(const PublicationOutputScope&)=delete;
    PublicationOutputScope& operator=(const PublicationOutputScope&)=delete;
};
static void RejectPcmConversion(Capture& capture,const char* reason) noexcept {
    if(capture.pcm_mode==Mp3Conversion::Off||capture.pcm_rejected)return;
    capture.pcm_rejected=true;capture.pcm_encoder.reset();
    if(capture.transcoded) {
        if(capture.original_publication) {
            static_cast<PublicationState&>(capture)=std::move(*capture.original_publication);
            capture.original_publication.reset();
        } else {
            static_cast<PublicationState&>(capture)=PublicationState{};
            capture.lossless=capture.pcm_native_flac;
        }
    }
    char line[240];snprintf(line,sizeof(line),
        "experimental MP3 conversion fallback capture=%llu reason=%s; native format save rules apply",
        static_cast<unsigned long long>(capture.capture_token),reason);
    Log(LogKind::Warning,line);
}
static const char* PcmInputLossReason(const Capture& capture) noexcept {
    if(!capture.pcm_generation)return "PCM-input-generation-loss";
    QueueGuard guard(false);
    for(const auto& probe:decoder_inputs)
        if(probe.context==capture.capture_context&&probe.epoch==capture.capture_epoch) {
            if(probe.pcm_rejected)return "PCM-queue-loss";
            if(probe.state==DecoderInputState::Rejected)return "PCM-native-input-rejected";
            if(probe.prior_inflight)return "PCM-callback-overlap";
            if(probe.generation!=capture.pcm_generation&&
               probe.clean_previous_pcm_generation!=capture.pcm_generation)return "PCM-input-generation-loss";
            return nullptr;
        }
    return "PCM-input-unavailable";
}
static bool PcmInputLost(const Capture& capture) noexcept {
    return PcmInputLossReason(capture)!=nullptr;
}
enum class FinalCaptureValidation { Valid,Incomplete,Invalid };
static FinalCaptureValidation ValidationResult(const Capture& capture,FinalCaptureValidation result,const char* reason) {
    capture.validation_reason=reason;return result;
}
static FinalCaptureValidation ValidateOggCapture(const Capture& capture) {
    Stream rebuilt;size_t at=0;std::vector<uint8_t> joined;
    while(at<capture.data.size()) {
        const auto remaining=capture.data.size()-at;
        if(remaining<27)return ValidationResult(capture,FinalCaptureValidation::Invalid,"ogg-short-page-header");
        const size_t header=27+capture.data[at+26];
        if(header>remaining)return ValidationResult(capture,FinalCaptureValidation::Invalid,"ogg-short-segment-table");
        size_t body=0;
        for(size_t i=at+27;i<at+header;++i)body+=capture.data[i];
        if(body>remaining-header)return ValidationResult(capture,FinalCaptureValidation::Invalid,"ogg-short-page-body");
        const size_t length=header+body;
        const auto* page=capture.data.ReadContiguous(at,length,joined);
        const auto result=rebuilt.Push(page,length);at+=length;
        if(result==Result::Invalid||result==Result::Ignore)return ValidationResult(capture,FinalCaptureValidation::Invalid,"ogg-page-rejected");
        if(result==Result::Complete&&at!=capture.data.size())return ValidationResult(capture,FinalCaptureValidation::Invalid,"ogg-bytes-after-eos");
    }
    if(!rebuilt.complete)return ValidationResult(capture,FinalCaptureValidation::Incomplete,"ogg-missing-complete-stream");
    if(!capture.stream.complete||rebuilt.serial!=capture.stream.serial||rebuilt.rate!=capture.stream.rate||
       rebuilt.channels!=capture.stream.channels||rebuilt.pages!=capture.stream.pages||
       rebuilt.samples!=capture.stream.samples)return ValidationResult(capture,FinalCaptureValidation::Invalid,"ogg-reader-reparse-disagreement");
    return ValidationResult(capture,FinalCaptureValidation::Valid,"ogg-complete");
}
static AacParse ScanAacBlocks(const CompressedBuffer& data,SpacStream& stream) {
    auto result=AacParse::NeedMore;
    for(size_t at=0;at<data.size();) {
        const auto block=data.BlockAt(at);
        result=stream.Push(block.data,block.size);
        if(result==AacParse::Invalid||result==AacParse::Unsupported)break;
        at+=block.size;
    }
    return result;
}
static FinalCaptureValidation ValidateAacCapture(const Capture& capture) {
    SpacStream rebuilt;
    const auto result=ScanAacBlocks(capture.data,rebuilt);
    if(result==AacParse::Invalid||result==AacParse::Unsupported)return ValidationResult(capture,FinalCaptureValidation::Invalid,
        result==AacParse::Invalid?"aac-packet-invalid":"aac-configuration-unsupported");
    if(result!=AacParse::Complete)return ValidationResult(capture,FinalCaptureValidation::Incomplete,"aac-incomplete-coverage");
    const auto& expected=capture.spac.info;const auto& actual=rebuilt.info;
    if(!capture.spac.Complete()||actual.rate!=expected.rate||actual.channels!=expected.channels||
       actual.samples_per_packet!=expected.samples_per_packet||actual.priming!=expected.priming||
       actual.total_samples!=expected.total_samples||actual.config!=expected.config)
        return ValidationResult(capture,FinalCaptureValidation::Invalid,"aac-reader-reparse-disagreement");
    return ValidationResult(capture,FinalCaptureValidation::Valid,"aac-complete");
}
static FinalCaptureValidation ValidateFinalCapture(const Capture& capture) {
    const bool retained_native=capture.transcoded&&capture.original_publication&&
        capture.original_publication->final_validation==int(FinalCaptureValidation::Valid)&&
        capture.original_publication->publication_source_validated&&
        capture.original_publication->publication_source.size()==capture.bytes;
    if(capture.bytes!=capture.data.size()&&!retained_native)
        return ValidationResult(capture,FinalCaptureValidation::Invalid,"buffer-byte-count-mismatch");
    if(capture.mp3) {
        Mp3Info parsed;std::string error;
        const bool inspected=capture.transcoded?
            InspectMp3Source(capture.publication_source.data(),capture.publication_source.size(),parsed,error):
            InspectMp3Source(capture.data,parsed,error);
        if(!inspected)return ValidationResult(capture,FinalCaptureValidation::Invalid,"mp3-source-inspection-failed");
        // A source boundary can close a frame-aligned truncated prefix.
        if(!parsed.DeclaredComplete()&&(!capture.mp3_source_closed||capture.mp3_bound_duration<=0||
            std::fabs(parsed.Duration()-capture.mp3_bound_duration)>mp3_duration_tolerance))
            return ValidationResult(capture,FinalCaptureValidation::Incomplete,"mp3-no-declared-completion-or-corroborated-end");
        const bool valid=parsed.rate==capture.mp3_info.rate&&parsed.channels==capture.mp3_info.channels&&
            parsed.frames==capture.mp3_info.frames&&parsed.samples==capture.mp3_info.samples&&
            parsed.audio_offset==capture.mp3_info.audio_offset&&parsed.audio_size==capture.mp3_info.audio_size;
        return ValidationResult(capture,valid?FinalCaptureValidation::Valid:FinalCaptureValidation::Invalid,
            valid?"mp3-complete":"mp3-reader-reparse-disagreement");
    }
    if(capture.lossless) {
        FlacInfo parsed;size_t audio=0;
        if(ParseFlacMetadata(capture.data,parsed,audio)!=FlacParse::Valid || audio>=capture.data.size())
            return ValidationResult(capture,FinalCaptureValidation::Invalid,"flac-streaminfo-or-audio-missing");
        if(parsed.rate!=capture.flac.rate||parsed.channels!=capture.flac.channels||
           parsed.bits!=capture.flac.bits||parsed.min_block!=capture.flac.min_block||
           parsed.max_block!=capture.flac.max_block||parsed.total_samples!=capture.flac.total_samples)
            return ValidationResult(capture,FinalCaptureValidation::Invalid,"flac-streaminfo-disagreement");
        FlacBufferCoverage source;source.Scan(capture.data,parsed,audio);
        const bool complete=source.complete;
        return ValidationResult(capture,complete?FinalCaptureValidation::Valid:FinalCaptureValidation::Incomplete,
            complete?"flac-compressed-coverage-complete":"flac-compressed-coverage-incomplete-or-invalid");
    }
    if(capture.aac)return ValidateAacCapture(capture);
    return ValidateOggCapture(capture);
}
static FinalCaptureValidation CachedFinalValidation(const Capture& capture) {
    if(capture.final_validation<0)
        capture.final_validation=int(ValidateFinalCapture(capture));
    return FinalCaptureValidation(capture.final_validation);
}
static std::atomic<size_t> publishing_reserved{0},capture_reserved{0};
static void ResizePublicationCharge(size_t previous,size_t current) {
    if(current>previous)publishing_reserved.fetch_add(current-previous);
    else if(previous>current)publishing_reserved.fetch_sub(previous-current);
}
static SRWLOCK memory_budget_lock=SRWLOCK_INIT;
static thread_local unsigned memory_budget_depth=0;
struct MemoryBudgetLock {
    MemoryBudgetLock(){if(memory_budget_depth++==0)AcquireSRWLockExclusive(&memory_budget_lock);}
    ~MemoryBudgetLock(){if(--memory_budget_depth==0)ReleaseSRWLockExclusive(&memory_budget_lock);}
};
static bool ReserveConstruction(Capture&,size_t incremental_peak);
static bool InspectCaptureRecording(Capture& capture,const std::vector<uint8_t>& source,RecordingFile& recording,
                                    size_t external_copy=0) {
    RecordingReadMemoryScope memory([](void* context,size_t bytes) {
        return ReserveConstruction(*static_cast<Capture*>(context),bytes);
    },&capture);
    memory.SetRetainedBytes(external_copy);
    return InspectRecording(source.data(),source.size(),recording);
}
struct ReleaseAuditLease {
    Capture& capture;
    size_t retained=0;
    bool temporary=false;
    explicit ReleaseAuditLease(Capture& value):capture(value) {
        MemoryBudgetLock guard;
        if(capture.publication_reserved)return; // The queued job already owns its lease.
        temporary=true;retained=capture.retained_reserved;
        capture_reserved.fetch_sub(retained);capture.retained_reserved=0;
        capture.publication_reserved=capture.Capacity();
        publishing_reserved.fetch_add(capture.publication_reserved);
    }
    ~ReleaseAuditLease() {
        if(!temporary)return;
        MemoryBudgetLock guard;
        publishing_reserved.fetch_sub(capture.publication_reserved);capture.publication_reserved=0;
        // The caller still owns the capture until it erases it or refreshes its
        // store snapshot. Restore that charge even when validation throws.
        capture.retained_reserved=retained;capture_reserved.fetch_add(retained);
    }
};
static void EmitMatcherSnapshot(Capture&,MatcherReason) noexcept;
static void TraceCaptureDisposition(const Capture&,const char*,const char*,const char* queue="not-queued",
                                    const char* release_reason=nullptr) noexcept;
static bool UnboundOggSequenceGap(const Capture& capture) noexcept {
    return !capture.mp3&&!capture.aac&&!capture.lossless&&
        capture.bound_identity.empty()&&capture.stream.rejection==OggRejection::Sequence;
}
// Called after ownership reconciliation, just before releasing cached audio.
static void CheckBeforeRelease(Capture& capture,const char* reason,
                               const ownership::DecoderOwnershipTracker* tracker=nullptr,
                               const ownership::OwnershipBinding* binding_override=nullptr) {
    const char* result="validation unavailable";
    try {
        ReleaseAuditLease lease(capture);
        // SpAC needs room for pending page growth and a temporary setup packet.
        const auto workspace=capture.mp3?0:capture.aac?256u*1024:capture.data.size();
        if(!ReserveConstruction(capture,workspace))throw std::bad_alloc();
#ifdef FLOGGFY_RELEASE_AUDIT_TEST
        ReleaseAuditTestPhase();
#endif
        const bool guarded_complete=capture.mp3?capture.mp3_info.frames!=0:capture.CompleteCoverage();
        const bool verified=guarded_complete&&CachedFinalValidation(capture)==FinalCaptureValidation::Valid;
        // Inspect the bytes independently: a failed decoder/coverage flag does
        // not establish that the complete compressed source was lost.
        bool complete=false;
        if(capture.aac) {
            SpacStream rebuilt;complete=verified||ScanAacBlocks(capture.data,rebuilt)==AacParse::Complete;
        }else if(capture.mp3) {
            Mp3Info info;std::string error;complete=verified||InspectMp3Source(capture.data,info,error);
        }else {
            const auto source=capture.data.Flatten();
            RecordingFile recording;
            complete=InspectCaptureRecording(capture,source,recording,source.capacity())&&recording.complete;
            if(recording.inspection_resource_failure)throw std::bad_alloc();
        }
        result=complete?
            (capture.ambiguous?"complete valid audio; ownership ambiguous":!verified?
                "complete valid audio; capture/listen verification failed":
                "complete valid audio; no verified metadata/listen match"):
            guarded_complete?"invalid cached audio":"incomplete or invalid cached audio";
    } catch(...) { /* Release under the existing memory bound, with an honest outcome. */ }
    const auto binding=binding_override?*binding_override:tracker&&capture.capture_token?tracker->Binding(capture.capture_token):
        ownership::OwnershipBinding{capture.capture_token,0,0,0,ownership::OwnershipState::Invalidated,
                                    ownership::OwnershipReason::MissingCapture};
    char line[420];snprintf(line,sizeof(line),
        "final cache check: %s; release reason=%s; bytes=%llu; ownership_state=%u ownership_reason=%s capture=%llu",
        result,reason,static_cast<unsigned long long>(capture.bytes),unsigned(binding.state),
        ownership::OwnershipReasonName(binding.reason),
        static_cast<unsigned long long>(capture.capture_token));
    DecisionLog(line);
    TraceCaptureDisposition(capture,"released",result,"not-queued",reason);
}
using Heard=RecordingMetadata;
static double DeclaredCaptureDuration(const Capture& capture) {
    if(capture.transcoded)return capture.pcm_source_duration;
    if(capture.mp3&&capture.mp3_info.rate)return capture.mp3_info.Duration();
    if(capture.lossless&&capture.metadata&&capture.flac.rate&&capture.flac.total_samples)
        return double(capture.flac.total_samples)/capture.flac.rate;
    if(capture.aac&&capture.spac.info.rate&&capture.spac.info.total_samples)
        return double(capture.spac.info.total_samples)/capture.spac.info.rate;
    if(capture.stream.complete)return capture.Duration();
    return 0;
}
static bool DurationMismatch(double duration,double expected,unsigned tolerance_ms) {
    return std::fabs(duration-expected)>tolerance_ms/1000.0+1e-6;
}
static bool NoticeSourceComplete(const Capture& capture) noexcept {
    return capture.final_validation==int(FinalCaptureValidation::Valid)||
        (capture.mp3?capture.mp3_info.DeclaredComplete():capture.CompleteCoverage());
}
static void LogRecordingStatus(const Capture& capture,const char* state,const char* reason,const char* queue) noexcept {
    if(!LoggingEnabled())return;
    const auto& candidate=capture.native_notice;
    const auto* associated=capture.association?&*capture.association:nullptr;
    const auto* uri=associated&&ValidSpotifyMediaUri(associated->media.spotify_uri)?associated->media.spotify_uri.c_str():"unknown";
    const auto expected=associated?associated->media.duration:candidate.duration;
    const auto declared=DeclaredCaptureDuration(capture);
    const auto duration=capture.mp3&&!declared?capture.mp3_scan.Duration():declared;
    char source_ms[32]="unknown",expected_ms[32]="unknown";
    if(duration>0)snprintf(source_ms,sizeof(source_ms),"%.3f",duration*1000);
    if(expected>0)snprintf(expected_ms,sizeof(expected_ms),"%.3f",expected*1000);
    const char* validation=capture.final_validation<0?"unevaluated":
        capture.final_validation==int(FinalCaptureValidation::Valid)?"valid":
        capture.final_validation==int(FinalCaptureValidation::Incomplete)?"incomplete":"invalid";
    char line[700];
    snprintf(line,sizeof(line),
        "state=%s capture=%llu epoch=%u codec=%s bytes=%llu reader_complete=%d validation=%s validation_reason=%s source_ms=%s expected_ms=%s metadata=%llu association=%s uri=%s candidate_metadata=%llu candidate_uri=%s native_reason=%s queue=%s committed=%d reason=%s",
        state,static_cast<unsigned long long>(capture.capture_token),capture.capture_epoch,
        capture.mp3?"mp3":capture.lossless?"flac":capture.aac?"aac":"vorbis",
        static_cast<unsigned long long>(capture.bytes),NoticeSourceComplete(capture),validation,
        capture.final_validation<0?"unevaluated":capture.validation_reason,source_ms,expected_ms,
        static_cast<unsigned long long>(associated?associated->generation:0),
        associated?(capture.exact_identity?"native":"weak"):"none",uri,
        static_cast<unsigned long long>(candidate.generation),candidate.uri[0]?candidate.uri.data():"unknown",
        candidate.reason,queue,capture.publication_committed||capture.format_receipt.committed,reason);
    try {LogEvent(LogKind::Notice,"recording",line);}catch(...) { /* Logging cannot change publication or release. */ }
}
static void ReportPendingRecording(Capture& capture,const char* reason) noexcept {
    if(!LoggingEnabled()||capture.pending_notice_reported||capture.queue_wait_reported)return;
    capture.pending_notice_reported=true;
    LogRecordingStatus(capture,"pending",reason,"not-queued");
}
static const char* FlacReaderDetail(const char* reason) noexcept {
    if(!reason)return "reader reason unavailable";
    if(!std::strcmp(reason,"resync_limit"))return "no verified continuation within recovery window";
    if(!std::strcmp(reason,"waiting_interrupted_frame"))return "interrupted frame has no verified replacement";
    if(!std::strcmp(reason,"waiting_frame"))return "complete frame or declared samples not verified";
    if(!std::strcmp(reason,"waiting_or_invalid_frame_header"))return "next frame header incomplete or invalid";
    if(!std::strcmp(reason,"sample_gap"))return "next frame starts beyond expected sample";
    if(!std::strcmp(reason,"sample_gap_or_invalid_block"))return "frame sample position or block size does not continue verified audio";
    if(!std::strcmp(reason,"conflicting_duplicate"))return "repeated frame differs from verified frame";
    if(!std::strcmp(reason,"conflicting_interrupted_frame"))return "interrupted bytes do not match replacement frame";
    if(!std::strcmp(reason,"index_memory_limit"))return "recovery index memory budget exhausted";
    if(!std::strcmp(reason,"index_allocation_failed"))return "recovery index allocation failed";
    if(!std::strcmp(reason,"fragment_index_limit"))return "interrupted fragment index limit reached";
    if(!std::strcmp(reason,"invalid_validated_prefix"))return "previously validated prefix could not be reparsed";
    if(!std::strcmp(reason,"complete")||!std::strcmp(reason,"complete_recovered"))return "all declared source samples verified";
    return "source verification incomplete";
}
static void TraceCaptureDisposition(const Capture& capture,const char* event,const char* reason,
                                    const char* queue,const char* release_reason) noexcept {
    if(!std::strcmp(event,"released")&&capture.bytes&&
       (capture.association||capture.native_notice.generation||NoticeSourceComplete(capture)))
        LogRecordingStatus(capture,capture.publication_committed||capture.format_receipt.committed?"released":"discarded",
            release_reason?release_reason:reason,queue);
    if(capture.lossless&&!capture.flac_source.complete&&!capture.bound_identity.empty()&&
       !std::strcmp(event,"released")) {
        char detail[640];snprintf(detail,sizeof(detail),
            "capture=%llu reason=%s reader_reason=%s (%s) verified_prefix_ms=%.3f expected_ms=%.3f",
            static_cast<unsigned long long>(capture.capture_token),reason,capture.flac_source.reason,
            FlacReaderDetail(capture.flac_source.reason),
            capture.flac.rate?1000.0*capture.flac_source.samples/capture.flac.rate:0,
            capture.flac.rate?1000.0*capture.flac.total_samples/capture.flac.rate:0);
        try {LogEvent(LogKind::Activity,"not saved",std::string(detail)+" | "+capture.bound_identity);}
        catch(...) { /* Logging must not interrupt capture release. */ }
    }
    if(!DebugLoggingEnabled()&&!stream_dump::Enabled())return;
    char line[1600];snprintf(line,sizeof(line),
        "capture_disposition capture=%llu epoch=%u event=%s reason=%s bytes=%llu buffer_bytes=%zu frames_or_pages=%llu source_samples=%llu declared_flac_samples=%llu source_duration_ms=%.6f source_covered_duration_ms=%.6f capture_seconds=%.3f final_validation=%d validation_reason=%s metadata=%llu exact_identity=%d reader_ambiguous=%d fallback_ambiguous=%d retention_start=%llu decoded_flac_samples=%llu decoded_flac_frames=%u compressed_flac_complete=%d reader_reason=%s flac_reader_reason=%s flac_reader_offset=%zu flac_duplicate_frames=%llu flac_interrupted_bytes=%llu reader_detail=\"%s\"",
        static_cast<unsigned long long>(capture.capture_token),capture.capture_epoch,event,reason,
        static_cast<unsigned long long>(capture.bytes),capture.data.size(),
        static_cast<unsigned long long>(capture.SourceUnits()),static_cast<unsigned long long>(capture.Samples()),
        static_cast<unsigned long long>(capture.lossless?capture.flac.total_samples:0),
        DeclaredCaptureDuration(capture)*1000,capture.Duration()*1000,std::max(0.0,capture.finished-capture.born),capture.final_validation,
        capture.final_validation<0?"not-evaluated":capture.validation_reason,
        static_cast<unsigned long long>(capture.association?capture.association->generation:0),
        capture.exact_identity,capture.ambiguous,capture.fallback_ambiguous,
        static_cast<unsigned long long>(capture.retention_start),static_cast<unsigned long long>(capture.coverage.samples),
        capture.coverage.frames,capture.flac_source.complete,capture.retention_reason.c_str(),
        capture.lossless?capture.flac_source.reason:"not-flac",capture.flac_source.next_offset,
        static_cast<unsigned long long>(capture.flac_source.duplicate_frames),
        static_cast<unsigned long long>(capture.flac_source.interrupted_bytes),
        capture.lossless?FlacReaderDetail(capture.flac_source.reason):"not-flac");
    DecisionLog(line);
}
static Catalog CatalogFor(const Media& media,MusicLayout music_layout=MusicLayout::Organized,const std::wstring& path_template={}) {
    Catalog c; c.spotify_uri=media.spotify_uri; c.title=media.title; c.album=media.album; c.track=media.track;c.duration=media.duration;
    c.music_layout=music_layout;
    c.path_template=path_template;c.track_artist=media.artist;
    c.artist=media.album_artist.empty() ? media.artist : media.album_artist;
    c.folder_artist=media.album_artist;
    if(media.spotify_uri.rfind("spotify:episode:",0)==0) {
        c.kind=MediaKind::Podcast;c.show=media.album;
    } else if(_wcsicmp(c.artist.c_str(),L"Various Artists")==0) c.kind=MediaKind::VariousArtists;
    EnrichCatalog(media,c);return c;
}
static void QueueFilenameCheck(const Media&,const Settings&);
static void CancelFilenameChecks();
static void PublishCurrentDestination(const Media& media,const Settings& settings) {
    PublishSongDestination(media.title.empty() ? 0 : PlaybackIdentity(media.PlaybackKey()),
                           settings.root,CatalogFor(media,settings.music_layout,settings.music_path_template),settings.music_folder,settings.generation,settings.track_number_in_filename);
}
static void UpdateCurrentDestination(const Media* ready,const Media& last_ready,bool unavailable,const Settings& settings) {
    Media item;
    if(ready)PublishCurrentDestination(*ready,settings);
    else if(ReadCurrentItemMedia(item)) {
        // Reuse richer fields from the existing observation, never another item.
        // Windows fallback has no URI; use its full descriptive identity and
        // the same one-second duration bound as the metadata collector.
        const bool same=!last_ready.spotify_uri.empty()
            ? last_ready.spotify_uri==item.spotify_uri
            : last_ready.source==MediaSource::Windows && last_ready.title==item.title &&
              last_ready.artist==item.artist && last_ready.album==item.album &&
              std::fabs(last_ready.duration-item.duration)<=1.0;
        if(same) {
            item.album_artist=last_ready.album_artist;item.track=last_ready.track;
            item.metadata=last_ready.metadata;
        }
        PublishCurrentDestination(item,settings);
    }
    else if(unavailable)PublishSongDestination(0,L"",{},false,0);
}
static std::string Grouped(unsigned value) {
    auto text=std::to_string(value);
    for(int p=int(text.size())-3;p>0;p-=3)text.insert(size_t(p),",");
    return text;
}
static std::string SavedAudioDetails(const Quality& quality,size_t bytes) {
    std::string text=quality.codec==Codec::Flac ? "FLAC" : quality.codec==Codec::Aac?"AAC (M4A)":quality.codec==Codec::Mp3?"MP3":"Ogg Vorbis";
    if(quality.codec==Codec::Flac && quality.bits)text+=" "+std::to_string(quality.bits)+"-bit";
    if(quality.codec==Codec::Vorbis && quality.bitrate) {
        text+=quality.bitrate%1000 ? " "+std::to_string(quality.bitrate)+" bps nominal" : " "+std::to_string(quality.bitrate/1000)+" kbps nominal";
    }
    if(quality.rate)text+=", "+Grouped(quality.rate)+" Hz";
    char size[96];snprintf(size,sizeof(size),"%.2f MiB (%llu bytes)",double(bytes)/(1024*1024),static_cast<unsigned long long>(bytes));
    return text+" | "+size;
}
static std::string ExistingSkipReason(const RecordingFile& inspected,const Quality& incoming,const Catalog& catalog) {
    if(!inspected.complete)return "existing file quality could not be verified; retained";
    if(!MatchesExistingRecording(inspected,catalog))return "different recording found at destination; retained";
    if(!inspected.owned)return "existing file is not a Floggfy recording; retained";
    const auto& existing=inspected.quality;
    const bool same=existing.codec==incoming.codec && existing.rate && existing.rate==incoming.rate &&
        existing.channels && existing.channels==incoming.channels &&
        (existing.codec==Codec::Flac ? existing.bits && existing.bits==incoming.bits : existing.bitrate && existing.bitrate==incoming.bitrate);
    if(same)return "same quality already exists on disk";
    if(HigherQuality(existing,incoming))return "better quality already exists on disk";
    return "existing file retained; incoming audio is not a verified quality upgrade";
}
static void SetIdentityTag(Tags& tags,const char* name,const std::string& value) {
    tags.fields.erase(std::remove_if(tags.fields.begin(),tags.fields.end(),[&](const auto& field){return field.first==name;}),tags.fields.end());
    if(!value.empty()) tags.fields.emplace_back(name,value);
}
static void ApplyCatalogIdentity(Tags& tags,const Catalog& catalog) {
    SetIdentityTag(tags,"TITLE",Utf8(catalog.title));SetIdentityTag(tags,"ALBUM",Utf8(catalog.album));
    SetIdentityTag(tags,"ALBUMARTIST",Utf8(catalog.artist));
    SetIdentityTag(tags,"TRACKNUMBER",catalog.track ? std::to_string(catalog.track) : std::string{});
    SetIdentityTag(tags,"DISCNUMBER",catalog.disc ? std::to_string(catalog.disc) : std::string{});
    SetIdentityTag(tags,"SPOTIFY_URI",catalog.spotify_uri);
    SetIdentityTag(tags,"SPOTIFY_ALBUM_URI",catalog.spotify_album_uri);
}
static std::atomic<uint64_t> filename_check_serial{0};
struct FilenamePermit {unsigned generation=0;uint64_t serial=0;};
static bool FilenameStillCurrent(void* argument) {
    const auto& permit=*static_cast<FilenamePermit*>(argument);
    const auto current=GetSettings();
    return current.generation==permit.generation && current.downloads &&
        current.convert_numbered_filenames && !current.track_number_in_filename &&
        (!permit.serial || permit.serial==filename_check_serial.load(std::memory_order_acquire));
}
// Shared by track-start checking and the completed-listen fallback. Only the
// publication worker invokes this helper; menu/capture code never renames files.
static FilenameConversion ConvertResolvedFilename(RecordingDestination& resolved,const Catalog& catalog,
    const Settings& settings,const wchar_t* extension,uint64_t serial=0,bool duplicates=false) {
    if(HasMusicPathTemplate(catalog) || !settings.convert_numbered_filenames || settings.track_number_in_filename ||
       resolved.state!=RecordingDestinationState::Existing || !resolved.recording.complete || !resolved.recording.owned)
        return FilenameConversion::Unchanged;
    const auto latest=GetSettings();
    if(latest.generation!=settings.generation || !latest.downloads || !latest.convert_numbered_filenames || latest.track_number_in_filename)
        return FilenameConversion::Unchanged;
    auto expected=OutputPath(settings.root,catalog,extension,settings.music_folder,false);
    if(duplicates) {
        const auto candidates=DuplicateLookupPaths(settings.root,catalog,extension,settings.music_folder,false);
        expected.clear();
        for(const auto& candidate:candidates) {
            auto marker_begin=candidate.rfind(L" [t-");
            if(marker_begin==std::wstring::npos)marker_begin=candidate.rfind(L" [no-id-");
            const auto marker_end=marker_begin==std::wstring::npos?std::wstring::npos:candidate.find(L']',marker_begin);
            if(expected.empty())expected=candidate;
            if(marker_end!=std::wstring::npos&&resolved.path.find(candidate.substr(marker_begin,marker_end-marker_begin+1))!=std::wstring::npos) {
                expected=candidate;break;
            }
        }
    }
    if(expected.empty())return FilenameConversion::Unchanged;
    // Reused recordings keep their existing folder, including the recognized
    // Spotify-artist alias. Conversion removes only the filename prefix.
    const auto title_path=resolved.path.substr(0,resolved.path.find_last_of(L"\\/")+1)+
        expected.substr(expected.find_last_of(L"\\/")+1);
    std::wstring renamed;
    FilenamePermit permit{settings.generation,serial};
    const auto result=ConvertRecordingFilename(resolved.path,title_path,catalog,renamed,FilenameStillCurrent,&permit);
    if(result==FilenameConversion::Renamed) {
        resolved.path.swap(renamed); // renamed now holds the previous path.
        RelocateRecentDownload(renamed,resolved.path);
        if(settings.marked_when_downloaded)QueueMarkedFile(GetSettings().root,resolved.path);
        RefreshSongDestination();
        LogEvent(LogKind::Activity,"renamed","removed filename number prefix; existing audio and metadata retained | "+Utf8(catalog.title));
    }
    return result;
}
// A permit linearizes the chosen artifact and destination immediately before promotion.
struct DestinationPermit {
    Settings settings;
    PublicationPreferences preferences;
    unsigned epoch=0;
    Codec codec=Codec::Vorbis;
    MediaKind kind=MediaKind::Music;
    uint64_t metadata_revision=0;
    Publication rejected=Publication::Replan;
    Mp3Conversion conversion=Mp3Conversion::Off;
    Mp3EncodingSettings conversion_settings;
    bool native_output=false;
    std::wstring output_root;
};
static bool ConversionStillEnabled(Mp3Conversion mode,const Settings& settings,const Mp3EncodingSettings& encoding) noexcept {
    return mode==Mp3Conversion::Off||(Mp3EncoderAvailable()&&settings.mp3_enabled&&
        settings.mp3_conversion==mode&&Mp3SettingsFor(mode,settings.mp3_encoder)==encoding);
}
static bool PublicationOutputEnabled(Codec codec,MediaKind kind,const Settings& settings,bool native_copy) noexcept {
    return settings.downloads&&MediaTypeEnabled(kind,settings)&&(native_copy||SourceFormatEnabled(codec,settings));
}
static bool PublicationStillCurrent(void* context) {
    auto& permit=*static_cast<DestinationPermit*>(context);const auto latest=GetSettings();
    if(latest.capture_epoch!=permit.epoch||!PublicationOutputEnabled(permit.codec,permit.kind,latest,permit.native_output)||
       !ConversionStillEnabled(permit.conversion,latest,permit.conversion_settings)||
       (permit.native_output&&!latest.mp3_keep_original)) {
        permit.rejected=Publication::Cancelled;return false;
    }
    if(permit.conversion!=Mp3Conversion::Off&&!permit.native_output&&
       (latest.mp3_separate_directory!=permit.settings.mp3_separate_directory||
        latest.mp3_directory!=permit.settings.mp3_directory||
        ResolveMp3OutputRoot(latest)!=permit.output_root))return false;
    return latest.destination_revision==permit.settings.destination_revision&&
        latest.root==permit.settings.root&&latest.music_folder==permit.settings.music_folder&&
        latest.music_layout==permit.settings.music_layout&&
        latest.music_path_template==permit.settings.music_path_template&&
        latest.track_number_in_filename==permit.settings.track_number_in_filename&&
        latest.convert_numbered_filenames==permit.settings.convert_numbered_filenames&&
        permit.preferences.Matches(latest)&&MetadataRevision()==permit.metadata_revision;
}
static std::string PublicationArtifactKey(const Catalog& catalog,const Tags& tags) {
    std::string key;
    auto length=[&](size_t size){key+=std::to_string(size);key.push_back(':');};
    auto text=[&](const std::string& value){length(value.size());key+=value;};
    for(const auto* value:{&catalog.artist,&catalog.album,&catalog.title,&catalog.author,&catalog.series,&catalog.book,
                          &catalog.show,&catalog.folder_artist,&catalog.legacy_artist})text(Utf8(*value));
    text(catalog.spotify_uri);text(catalog.spotify_album_uri);
    text(std::to_string(unsigned(catalog.kind)));text(std::to_string(catalog.track));text(std::to_string(catalog.disc));
    text(std::to_string(catalog.episode_year));text(std::to_string(catalog.duration));
    for(const auto& field:tags.fields)if(field.first!="HISTORY_SAVED_UTC"){text(field.first);text(field.second);}
    text(tags.mime);
    // Exact content identity prevents stable-URI artwork changes reusing stale bytes.
    length(tags.cover.size());
    if(!tags.cover.empty())key.append(reinterpret_cast<const char*>(tags.cover.data()),tags.cover.size());
    return key;
}
enum class DestinationFailure { None, Directory, Ogg, Preferred, Capture };
struct PublicationDestinations {
    RecordingDestination resolved;
    RecordingDestination superseded_vorbis;
    const RecordingFormat* preferred=nullptr;
    bool explicit_uid_conflict=false;
    bool filename_conflict=false;
    bool duplicate_namespace=false;
    bool FormatUpgrade() const {return superseded_vorbis.state==RecordingDestinationState::Existing;}
    bool HasExisting() const {return FormatUpgrade()||resolved.state==RecordingDestinationState::Existing;}
    bool HasOwned() const {
        return FormatUpgrade()||(resolved.state==RecordingDestinationState::Existing&&resolved.recording.owned);
    }
};
static DestinationFailure ResolvePublicationDestinations(const Capture& capture,const Settings& settings,
    const Catalog& catalog,const Quality& quality,bool duplicates,PublicationDestinations& out) {
    out={};out.duplicate_namespace=duplicates;
    auto paths=[&](const wchar_t* extension) {
        if(duplicates)return DuplicateLookupPaths(settings.root,catalog,extension,settings.music_folder,settings.track_number_in_filename);
        return std::vector<std::wstring>{OutputPath(settings.root,catalog,extension,settings.music_folder,settings.track_number_in_filename)};
    };
    const auto capture_paths=paths(capture.Extension());
    if(capture_paths.empty()||capture_paths.front().empty())return DestinationFailure::Capture;
    RecordingDirectory directory;
    if(!ListRecordingDirectory(capture_paths.front(),directory,&catalog))return DestinationFailure::Directory;
    auto resolve=[&](const wchar_t* extension) {
        RecordingDestination selected;bool writable=false;
        const auto candidates=paths(extension);
        const auto write_paths=duplicates?DuplicateOutputPaths(settings.root,catalog,extension,
            settings.music_folder,settings.track_number_in_filename):candidates;
        for(const auto& base:candidates) {
            auto current=ResolveRecordingDestination(base,catalog,settings.track_number_in_filename,&directory);
            if(!duplicates&&current.state==RecordingDestinationState::Vacant&&current.path!=base)
                out.filename_conflict=true;
            if(current.state==RecordingDestinationState::Blocked||current.state==RecordingDestinationState::Existing)return current;
            if(!duplicates)return current;
            // Keep scanning for an exact historical home even when an earlier
            // visible suffix has become vacant. The first non-conflicting
            // vacancy remains the write target if no exact match exists.
            if(!writable&&!current.explicit_uid_conflict&&std::find(write_paths.begin(),write_paths.end(),base)!=write_paths.end())
                {selected=std::move(current);writable=true;}
        }
        return selected;
    };
    if(capture.lossless&&!capture.mp3) {
        auto ogg=resolve(L".ogg");
        out.explicit_uid_conflict=out.explicit_uid_conflict||ogg.explicit_uid_conflict;
        if(ogg.state==RecordingDestinationState::Blocked)return DestinationFailure::Ogg;
        if(ogg.state==RecordingDestinationState::Existing&&ogg.recording.complete&&ogg.recording.owned&&
           ogg.recording.quality.codec==Codec::Vorbis&&HigherQuality(quality,ogg.recording.quality))
            out.superseded_vorbis=std::move(ogg);
    }
    // A music recording can reuse a complete file in a preferred format.
    for(const auto& format:kRecordingFormats) {
        if(capture.mp3||format.codec==quality.codec)break;
        auto candidate=resolve(format.extension);
        out.explicit_uid_conflict=out.explicit_uid_conflict||candidate.explicit_uid_conflict;
        if(candidate.state==RecordingDestinationState::Blocked)return DestinationFailure::Preferred;
        if(candidate.state==RecordingDestinationState::Existing&&candidate.recording.complete&&
           candidate.recording.quality.codec==format.codec) {
            out.preferred=&format;out.resolved=std::move(candidate);
            return DestinationFailure::None;
        }
    }
    out.resolved=resolve(capture.Extension());
    out.explicit_uid_conflict=out.explicit_uid_conflict||out.resolved.explicit_uid_conflict;
    if(out.resolved.state==RecordingDestinationState::Blocked)return DestinationFailure::Capture;
    return DestinationFailure::None;
}
static LogKind PublicationLogKind(Publication status,bool newly_saved) {
    if(status==Publication::RetryIO||status==Publication::Blocked||status==Publication::Rejected)return LogKind::Failure;
    if(status==Publication::Saved&&newly_saved)return LogKind::Finished;
    return LogKind::Activity;
}
static bool ReserveConstruction(Capture& capture,size_t incremental_peak) {
    const size_t limit=size_t(GetSettings().max_buffered_mib)*1024*1024;
    MemoryBudgetLock guard;
    const auto owned=capture.Capacity();
    const auto pending=publishing_reserved.load();
    const auto accounted=capture.publication_reserved;
    const auto other=pending>=accounted?pending-accounted:0;
    const auto active=capture_reserved.load();
    if(const auto denial=CheckConstructionMemory(owned,incremental_peak,other,active,limit)) {
        capture.construction_memory_denial=denial;
        return false;
    }
    // Direct nonqueued publication probes have no global job lease. Normal
    // worker jobs keep their construction charge until ownership reconciles.
    if(accounted) {
        const auto required=owned+incremental_peak;
        ResizePublicationCharge(accounted,required);
        capture.publication_reserved=required;
    }
    return true;
}
struct PublicationPreparationError {Publication status;std::string detail;};
static constexpr char aac_extraction_limit[]="AAC extraction exceeds the 512 MiB codec construction limit; no file published";
static std::optional<PublicationPreparationError> PreparePublicationSource(Capture& capture) {
    if(capture.publication_source_validated)return {};
    auto& source=capture.publication_source;
    if(source.empty()) {
        if(CachedFinalValidation(capture)!=FinalCaptureValidation::Valid)
            return PublicationPreparationError{Publication::Rejected,"final cached capture validation failed; no file published"};
        const auto source_size=capture.data.size();
        size_t extraction;
        if(capture.aac&&!PlanAacExtraction(capture.spac.info,source_size,source_size,extraction))
            return PublicationPreparationError{Publication::Rejected,aac_extraction_limit};
        if(!ReserveConstruction(capture,source_size))
            return PublicationPreparationError{Publication::Blocked,"flatten construction memory unavailable; source retained"};
        source=capture.data.Flatten();
    }
    if(!capture.aac&&!capture.mp3) {
        RecordingFile recording;
        const auto expected=capture.Encoding();
        if(!InspectCaptureRecording(capture,source,recording)||!recording.complete||
           recording.quality.codec!=expected.codec||recording.quality.rate!=expected.rate||
           recording.quality.channels!=expected.channels||recording.quality.bits!=expected.bits) {
            if(recording.inspection_resource_failure)
                return PublicationPreparationError{Publication::Blocked,"capture inspection resources unavailable; source retained"};
            return PublicationPreparationError{Publication::Rejected,"flattened capture integrity validation failed; no file published"};
        }
    }
    capture.publication_source_validated=true;
    return {};
}
static std::optional<PublicationPreparationError> PreparePublicationAac(Capture& capture,const Tags& tags,
                                                                         std::vector<uint8_t>& output) {
    const auto& source=capture.publication_source;
    size_t extraction;
    if(!PlanAacExtraction(capture.spac.info,source.capacity(),source.size(),extraction))
        return PublicationPreparationError{Publication::Rejected,aac_extraction_limit};
    if(!ReserveConstruction(capture,extraction))
        return PublicationPreparationError{Publication::Blocked,"AAC extraction memory unavailable; source retained"};
    AacInfo info;
    std::vector<std::vector<uint8_t>> packets;
    std::string error;
    if(!ReadSpac(source,info,packets,error))
        return PublicationPreparationError{Publication::Rejected,"AAC extraction failed: "+error};
    AacMemoryPlan plan;
    AacWriteFailure failure;
    const auto external=source.capacity()+capture.publication_artifact.bytes.capacity();
    if(!PlanAacM4a(info,packets,tags,plan,external,&failure)) {
        const auto detail=failure==AacWriteFailure::ResourceLimit
            ?"AAC mux exceeds the 512 MiB codec construction limit; no file published"
            :"AAC mux inputs are unsupported; no file published";
        return PublicationPreparationError{Publication::Rejected,detail};
    }
    if(!ReserveConstruction(capture,size_t(plan.peak_bytes-external)))
        return PublicationPreparationError{Publication::Blocked,"AAC mux construction memory unavailable; source retained"};
    if(!MakeAacM4a(info,packets,tags,output,error,&failure,external)) {
        const auto status=failure==AacWriteFailure::InvalidOrUnsupported?Publication::Rejected:Publication::RetryIO;
        return PublicationPreparationError{status,"AAC mux failed: "+error};
    }
    return {};
}
static bool VerifiedExistingPublication(const std::wstring& path,const Catalog& catalog,RecordingFile* inspected=nullptr,
    bool allow_external=false) {
    const win32::Handle file{CreateFileW(WindowsPath(path).c_str(),GENERIC_READ,FILE_SHARE_READ,
        nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr)};
    RecordingFile recording;
    if(!ReadLockedRecording(file.value,recording)||!recording.complete)return false;
    if(!(allow_external?MatchesExistingRecording(recording,catalog):MatchesRecording(recording,catalog)))return false;
    if(inspected)*inspected=std::move(recording);
    return true;
}
static FileMetadataUpdate FillExistingRecording(const RecordingDestination& destination,
    const Tags& tags,const Catalog& catalog,const Settings& settings) {
    const auto& file=destination.recording;
    if(!settings.metadata||!settings.update_existing_metadata||!file.owned||!file.complete||
       !NeedsRecordingMetadata(file,tags,settings.marked_when_downloaded))return FileMetadataUpdate::Skipped;
    const auto result=UpdateRecordingMetadata(destination.path,tags,catalog,settings.generation);
    if(result==FileMetadataUpdate::Updated) {
        if(settings.marked_when_downloaded)QueueMarkedFile(settings.root,destination.path);
        RefreshSongDestination();
    }
    return result;
}
struct PublicationMemoryBudget {
    Capture& capture;
    size_t peak=0;
    explicit PublicationMemoryBudget(Capture& value):capture(value){}
    static bool Admit(void* context,size_t bytes) {
        auto& budget=*static_cast<PublicationMemoryBudget*>(context);
        budget.peak=std::max(budget.peak,bytes);
        return ReserveConstruction(budget.capture,budget.peak);
    }
    bool Reset() {peak=0;return ReserveConstruction(capture,0);}
};
static Publication Publish(Capture& c,const Heard& heard,unsigned expected_epoch,bool native_output=false) {
    c.construction_memory_denial.reset();
    PublicationMemoryBudget inspection_budget(c);
    RecordingReadMemoryScope inspection_memory(PublicationMemoryBudget::Admit,&inspection_budget);
    const std::string identity=Utf8(heard.media.artist)+" - "+Utf8(heard.media.title);
    auto finish=[&](Publication status,const char* event,const std::string& detail,bool newly_saved=false) {
        if(inspection_memory.Denied()&&(status==Publication::AlreadyPresent||status==Publication::Replan||status==Publication::RetryIO))
            status=Publication::Blocked;
        if(status==Publication::Blocked&&c.UncommittedConstructionMemoryDenial())
            return status; // SaveWorker logs the specific memory disposition.
        if(status==Publication::RetryIO||status==Publication::Blocked) {
            if(c.publication_error==detail)return status;
            c.publication_error=detail;
        } else c.publication_error.clear();
        TraceCaptureDisposition(c,event,detail.c_str());
        // Put outcome facts first so a long title cannot truncate quality/size.
        LogEvent(PublicationLogKind(status,newly_saved),event,detail+" | "+identity);return status;
    };
    auto acknowledge=[&](bool& acknowledged,const std::wstring& path,
                         const Quality& quality,size_t bytes,const char* event,const Catalog& saved_catalog) {
        if(!acknowledged) {
            RecordRecentDownload(heard.media.artist+L" - "+heard.media.title,path,bytes);
            const auto live=GetSettings();
            QueueMarkedFile(live.root,path,&saved_catalog);
            acknowledged=true;
            RefreshSongDestination();
        }
        return finish(Publication::Saved,event,SavedAudioDetails(quality,bytes));
    };
    if(c.format_receipt.committed) {
        auto& receipt=c.format_receipt;
        size_t published=0;
        const auto recovered=CompleteFormatUpgrade(receipt,&published,PublicationMemoryBudget::Admit,&inspection_budget);
        if(recovered==FilePublication::ResourceWait)return finish(Publication::Blocked,"deferred","upgrade recovery memory unavailable; committed recording retained");
        if(recovered==FilePublication::Failed)
            return finish(Publication::RetryIO,"deferred","committed format upgrade awaits verification/cleanup at its original destination");
        return acknowledge(receipt.acknowledged,receipt.destination,receipt.quality,published,"upgraded",receipt.catalog);
    }
    if(c.publication_committed) {
        if(!VerifiedExistingPublication(c.committed_destination,c.publication_artifact.catalog))
            return finish(Publication::RetryIO,"deferred","committed recording awaits acknowledgement at its original destination");
        return acknowledge(c.publication_acknowledged,c.committed_destination,c.committed_quality,c.committed_bytes,"finished",c.publication_artifact.catalog);
    }
    SYSTEMTIME t; GetSystemTime(&t); wchar_t stamp[64];
    swprintf(stamp,64,L"%04u-%02u-%02uT%02u:%02u:%02uZ",t.wYear,t.wMonth,t.wDay,t.wHour,t.wMinute,t.wSecond);
    auto settings=GetSettings();
    const PublicationPreferences preferences(settings);
    const auto metadata_revision=MetadataRevision();
    auto catalog=CatalogFor(heard.media,settings.music_layout,settings.music_path_template);
    Quality quality=c.Encoding();
    if(settings.capture_epoch!=expected_epoch || !PublicationOutputEnabled(quality.codec,catalog.kind,settings,native_output)||
       ((c.transcoded||native_output)&&!ConversionStillEnabled(c.pcm_mode,settings,c.pcm_settings))||
       (native_output&&!settings.mp3_keep_original))
        return finish(Publication::Cancelled,"skipped","capture settings changed or downloads/format disabled");
    auto output_settings=settings;
    if(c.transcoded) {
        output_settings.root=ResolveMp3OutputRoot(settings);
        if(output_settings.root.empty())
            return finish(Publication::RetryIO,"deferred","MP3 output directory is unavailable; completed audio retained");
        if(output_settings.root!=settings.root)output_settings.music_folder=false;
    }
    Tags tags;
    tags.fields={{"TITLE",Utf8(heard.media.title)},{"ARTIST",Utf8(heard.media.artist)},
      {"ALBUM",Utf8(heard.media.album)},{"ALBUMARTIST",Utf8(heard.media.album_artist)},
      {"TRACKNUMBER",std::to_string(heard.media.track)},
      {"HISTORY_COMPLETE_STREAM","1"},{"HISTORY_TRANSCODED",c.transcoded?"1":"0"},
      {"HISTORY_PLAYBACK_SOURCE",heard.media.source==MediaSource::Spotify?"spotify":"windows"},
      {"HISTORY_SOURCE_QUALITY",SourceQualityDescription(c.transcoded?c.pcm_source_quality:quality)},
      {"HISTORY_MEDIA_DURATION",std::to_string(heard.media.duration)},
      {"HISTORY_SAVED_UTC",Utf8(stamp)},{"HISTORY_CAPTURE",c.Source()}};
    if(c.mp3)tags.fields.push_back({"HISTORY_SAMPLES",std::to_string(c.Samples())});
    if(c.transcoded)tags.fields.push_back({"HISTORY_ENCODER",Mp3EncoderDescription(c.pcm_settings)});
    if(!heard.media.genre.empty())tags.fields.push_back({"GENRE",Utf8(heard.media.genre)});
    EnrichTags(heard.media,tags);
    // Use the same RAM-only canonical catalog as Song probing. Enrichment may
    // arrive while a completed listen waits for publication; make final tags
    // and path planning agree before inspecting any existing recording.
    catalog=CatalogFor(heard.media,settings.music_layout,settings.music_path_template);ApplyCatalogIdentity(tags,catalog);
    DestinationPermit permit{settings,preferences,expected_epoch,quality.codec,catalog.kind,metadata_revision,Publication::Replan,
        c.transcoded||native_output?c.pcm_mode:Mp3Conversion::Off,c.pcm_settings,native_output,output_settings.root};
    if(!PublicationStillCurrent(&permit))return finish(permit.rejected,"deferred","publication inputs changed; completed audio retained");
    PublicationDestinations destinations;
    auto failure=ResolvePublicationDestinations(c,output_settings,catalog,quality,false,destinations);
    if(failure==DestinationFailure::Directory)
        return finish(Publication::RetryIO,"failed","recording directory could not be listed; publication deferred");
    if(failure==DestinationFailure::Ogg)
        return finish(Publication::RetryIO,"failed","existing Ogg could not be inspected; publication deferred");
    if(failure==DestinationFailure::Preferred)
        return finish(Publication::RetryIO,"failed","preferred recording could not be inspected; publication deferred");
    if(failure!=DestinationFailure::None)
        return finish(Publication::RetryIO,"failed","no safe recording destination; existing files retained");
    // Preserve established canonical/legacy homes first. Reuse an existing
    // duplicate even after its original conflict is deleted, including no-ID
    // recordings; only new collisions choose a vacant duplicate destination.
    const bool external_vorbis=UsesFlatMusicLayout(catalog)&&
        destinations.resolved.state==RecordingDestinationState::Existing&&
        destinations.resolved.recording.quality.codec==Codec::Vorbis&&!destinations.resolved.recording.owned;
    if(!destinations.HasExisting()||external_vorbis) {
        PublicationDestinations duplicate;
        failure=ResolvePublicationDestinations(c,output_settings,catalog,quality,true,duplicate);
        if(failure!=DestinationFailure::None)
            return finish(Publication::RetryIO,"failed","duplicate recording destination could not be verified; publication deferred");
        const bool use_duplicate=external_vorbis?duplicate.HasOwned():
            duplicate.HasExisting()||destinations.explicit_uid_conflict||destinations.filename_conflict;
        if(use_duplicate)destinations=std::move(duplicate);
    }
    auto& resolved=destinations.resolved;
    auto& superseded_vorbis=destinations.superseded_vorbis;
    const bool format_upgrade=destinations.FormatUpgrade();
    const auto* preferred=destinations.preferred;
    const auto extension=preferred?preferred->extension:c.Extension();
    if(ConvertResolvedFilename(resolved,catalog,output_settings,extension,0,destinations.duplicate_namespace)==FilenameConversion::Failed)
        return finish(Publication::RetryIO,"failed","filename conversion failed; existing file retained");
    const auto& destination=resolved.path;
    const auto& inspected=resolved.recording;
    // These are planning decisions, not write authorization. PublishBytes
    // revalidates under its existing handle reservation before any replacement.
    const bool keep_existing=preferred||(resolved.state==RecordingDestinationState::Existing&&
        !CanUpgradeRecording(inspected,quality,catalog));
    if(keep_existing&&!format_upgrade) {
        constexpr auto plan_changed="existing-recording plan changed; completed audio retained";
        if(!PublicationStillCurrent(&permit))return finish(permit.rejected,"deferred",plan_changed);
        // An audio duplicate may still have missing metadata. Update only a
        // verified matching recording; this never adds a Latest Downloads entry.
        const auto latest=GetSettings();
        const auto target_codec=preferred?preferred->codec:quality.codec;
        auto result=FileMetadataUpdate::Skipped;
        if((native_output||SourceFormatEnabled(target_codec,settings))&&latest.generation==settings.generation&&
           latest.downloads&&latest.metadata&&latest.update_existing_metadata)
            result=FillExistingRecording(resolved,tags,catalog,settings);
        if(result==FileMetadataUpdate::Skipped&&!PublicationStillCurrent(&permit))
            return finish(permit.rejected,"deferred",plan_changed);
        if(!VerifiedExistingPublication(destination,catalog,nullptr,true))
            return finish(Publication::Replan,"deferred",result==FileMetadataUpdate::Failed
                ?"existing recording unavailable after metadata update; source retained"
                :"existing recording changed before acknowledgement; source retained");
        if(result==FileMetadataUpdate::Updated)
            return finish(Publication::AlreadyPresent,"updated","metadata and artwork updated; existing audio retained");
        if(result==FileMetadataUpdate::Failed)
            return finish(Publication::AlreadyPresent,"skipped","metadata update failed; verified existing audio retained");
        return finish(Publication::AlreadyPresent,"skipped",ExistingSkipReason(inspected,quality,catalog));
    }
    // Existing tags/art/lyrics are merged by PublishBytes while its exact old
    // object is locked. Do not take a separate stale preservation snapshot here.
    const bool had_artwork=inspected.has_artwork || superseded_vorbis.recording.has_artwork;
    resolved.recording={}; // No planning metadata retained across construction.
    std::vector<uint8_t> tagged;
    auto artifact_key=PublicationArtifactKey(catalog,tags);
    if(c.publication_artifact.bytes.empty()||!(c.publication_artifact.key==artifact_key)) {
        if(!inspection_budget.Reset())return finish(Publication::Blocked,"deferred","publication construction memory unavailable; source retained");
        if(const auto error=PreparePublicationSource(c))
            return finish(error->status,error->status==Publication::Blocked?"deferred":"failed",error->detail);
        if(c.aac) {
            if(const auto error=PreparePublicationAac(c,tags,tagged))
                return finish(error->status,error->status==Publication::Blocked?"deferred":"failed",error->detail);
        } else {
            const auto& source=c.publication_source;
            size_t metadata_bytes=0,largest_packet=0;
            if(c.lossless) {
                FlacInfo info;size_t audio;
                if(ParseFlacMetadata(source,info,audio,&metadata_bytes)!=FlacParse::Valid)
                    return finish(Publication::Blocked,"failed","invalid source metadata; source retained");
            } else if(!c.mp3&&!LargestOggPacket(source.data(),source.size(),largest_packet))
                return finish(Publication::Blocked,"failed","invalid source packet boundaries; source retained");
            TagMemoryPlan plan;
            if(!PlanTagConstructionMemory(quality.codec,source.size(),metadata_bytes,largest_packet,tags,plan)||
               !ReserveConstruction(c,plan.incremental_peak))
                return finish(Publication::Blocked,"deferred","tag construction memory unavailable; source retained");
            std::string error;
            const bool tagged_ok=c.mp3?MakeOwnedMp3(source.data(),source.size(),tags,tagged,error):
                c.lossless?TagFlac(source,tags,tagged,error):TagOgg(source,tags,tagged,error);
            if(!tagged_ok)return finish(Publication::RetryIO,"failed","tagging failed: "+error);
        }
        RecordingFile prepared;
        if(!InspectCaptureRecording(c,tagged,prepared,tagged.capacity())||!prepared.complete||!MatchesRecording(prepared,catalog)) {
            if(prepared.inspection_resource_failure)
                return finish(Publication::Blocked,"deferred","prepared artifact inspection memory unavailable; source retained");
            return finish(Publication::Blocked,"failed","prepared artifact failed identity or completeness validation; source retained");
        }
        c.publication_artifact={std::move(artifact_key),catalog,std::move(tagged)};
    }
    const auto& bytes=c.publication_artifact.bytes;
    if(!inspection_budget.Reset())return finish(Publication::Blocked,"deferred","publication transaction memory unavailable; source retained");
    if(!PublicationStillCurrent(&permit))return finish(permit.rejected,"deferred","publication plan changed; completed audio retained");
    if(!EnsureDirectory(destination.substr(0,destination.find_last_of(L'\\')))) return finish(Publication::RetryIO,"failed","could not create save directory");
    // Only complete tagged audio reaches the bounded save worker's staged,
    // flushed publication protocol. Recording identity authorizes replacement.
    c.committed_destination=destination;c.committed_quality=quality;
    size_t published_bytes=0;
    auto publication=format_upgrade
        ?PublishFormatUpgrade(superseded_vorbis.path,destination,quality,bytes.data(),bytes.size(),catalog,&published_bytes,PublicationStillCurrent,&permit,&c.format_receipt,PublicationMemoryBudget::Admit,&inspection_budget)
        :PublishBytes(destination,quality,bytes.data(),bytes.size(),catalog,&published_bytes,PublicationStillCurrent,&permit,PublicationMemoryBudget::Admit,&inspection_budget);
    if(publication==FilePublication::ResourceWait)return finish(Publication::Blocked,"deferred","publication transaction memory unavailable; source retained");
    if(publication==FilePublication::Saved||publication==FilePublication::Upgraded) {
        c.publication_committed=true;c.committed_bytes=published_bytes;
#ifdef FLOGGFY_PUBLICATION_TEST
        PublicationTestPhase(L"publication-committed",destination);
#endif
    }
    if(publication==FilePublication::Replan)return finish(permit.rejected,"deferred","publication permit changed; completed audio retained");
    if(publication==FilePublication::Skipped) {
        RecordingFile existing;
        if(!VerifiedExistingPublication(destination,catalog,&existing))
            return finish(Publication::Replan,"deferred","raced destination is not a verified existing recording; source retained");
        return finish(Publication::AlreadyPresent,"skipped",ExistingSkipReason(existing,quality,catalog));
    }
    if(publication==FilePublication::Failed)return finish(Publication::RetryIO,"failed","file publication failed; existing file retained");
    RefreshSongDestination();
    ImageInfo artwork;
    if(!ReadImageInfo(tags.cover,artwork) && !(publication==FilePublication::Upgraded && had_artwork))
        LogEvent(LogKind::Diagnostic,"metadata","artwork unavailable for completed publication");
    RecordRecentDownload(heard.media.artist+L" - "+heard.media.title,destination,published_bytes);
    QueueMarkedFile(settings.root,destination,&catalog);
    if(c.format_receipt.committed)c.format_receipt.acknowledged=true;
    c.publication_acknowledged=true;
    return finish(Publication::Saved,publication==FilePublication::Upgraded ? "upgraded" : "finished",
        SavedAudioDetails(quality,published_bytes),publication==FilePublication::Saved);
}
static bool PublicationPending(Publication result) noexcept {
    return result==Publication::RetryIO||result==Publication::Replan||result==Publication::Blocked;
}
static std::optional<Publication> PreparePostEncoding(Capture& capture,unsigned epoch) {
    if(capture.mp3_timing!=0||capture.pcm_mode==Mp3Conversion::Off||capture.pcm_rejected||capture.transcoded)return {};
    const auto settings=GetSettings();
    if(settings.capture_epoch!=epoch||!settings.downloads||settings.mp3_timing!=0||
       !ConversionStillEnabled(capture.pcm_mode,settings,capture.pcm_settings))return Publication::Cancelled;
    if(!capture.association||capture.ambiguous||capture.fallback_ambiguous) {
        RejectPcmConversion(capture,"post-encode-unresolved-source");return {};
    }
    if(const auto error=PreparePublicationSource(capture)) {
        capture.publication_error=error->detail;return error->status;
    }
    struct Budget {
        Capture& capture;unsigned epoch;size_t peak=0;
        bool running=workers_running.load(std::memory_order_acquire);
    } budget{capture,epoch};
    const Mp3TranscodeGuard guard{&budget,[](void* context,size_t extra) {
        auto& value=*static_cast<Budget*>(context);
        const auto peak=extra>std::numeric_limits<size_t>::max()-value.peak?
            std::numeric_limits<size_t>::max():value.peak+extra;
        if(!ReserveConstruction(value.capture,peak))return false;
        value.peak=peak;return true;
    },[](void* context) {
        const auto& value=*static_cast<Budget*>(context);const auto current=GetSettings();
        return (!value.running||workers_running.load(std::memory_order_acquire))&&current.downloads&&
            current.capture_epoch==value.epoch&&current.mp3_timing==0&&
            ConversionStillEnabled(value.capture.pcm_mode,current,value.capture.pcm_settings);
    }};
    const auto source_quality=capture.Encoding();const auto samples=capture.Samples();
    const auto duration=capture.Duration(),started=Now();
    std::vector<uint8_t> encoded;std::string error;
    const auto result=TranscodeMp3(capture.publication_source,source_quality,samples,capture.pcm_settings,encoded,guard,error);
    if(result==Mp3TranscodeResult::MemoryDenied&&capture.construction_memory_denial) {
        capture.publication_error=error;return Publication::Blocked;
    }
    if(result==Mp3TranscodeResult::Cancelled) {ReserveConstruction(capture,0);return Publication::Cancelled;}
    Mp3Info inspected;
    if(result!=Mp3TranscodeResult::Complete||
       !InspectMp3Source(encoded.data(),encoded.size(),inspected,error)||!inspected.DeclaredComplete()||
       inspected.rate!=source_quality.rate||inspected.channels!=source_quality.channels) {
        RejectPcmConversion(capture,("post-encode: "+error).c_str());
        ReserveConstruction(capture,0);return {};
    }
    capture.pcm_source_quality=source_quality;capture.pcm_source_samples=samples;capture.pcm_source_duration=duration;
    capture.original_publication.emplace(std::move(static_cast<PublicationState&>(capture)));
    static_cast<PublicationState&>(capture)=PublicationState{};
    capture.publication_source=std::move(encoded);capture.mp3_info=inspected;
    capture.mp3=capture.transcoded=capture.mp3_source_closed=true;capture.lossless=false;
    capture.mp3_bound_duration=duration;
    char line[200];snprintf(line,sizeof(line),"MP3 post-encode completed frames=%llu elapsed_ms=%.3f workspace_peak=%zu",
        static_cast<unsigned long long>(samples),(Now()-started)*1000,budget.peak);
    Log(LogKind::Activity,line);
    if(!ReserveConstruction(capture,0))return Publication::Blocked;
    return {};
}
static Publication PublishOutputs(Capture& capture,const Heard& heard,unsigned epoch) {
    capture.failed_output_native=false;
    if(const auto pending=PreparePostEncoding(capture,epoch))return *pending;
    if(!capture.original_publication)return Publish(capture,heard,epoch,
        capture.pcm_mode!=Mp3Conversion::Off&&capture.pcm_rejected&&GetSettings().mp3_keep_original);
    if(!capture.original_publication->publication_result)
        capture.original_publication_required=capture.original_publication->Committed()||GetSettings().mp3_keep_original;
    {
        PublicationOutputScope original(capture,*capture.original_publication);
        if(!capture.publication_result) {
            if(capture.original_publication_required) {
                capture.failed_output_native=true;
                const auto result=Publish(capture,heard,epoch,true);
                if(PublicationPending(result))return result;
                capture.publication_result=result;
            } else capture.publication_result=Publication::Cancelled;
        }
    }
    const auto native=*capture.original_publication->publication_result;
    if(capture.original_publication_required&&(native==Publication::Rejected||native==Publication::Cancelled))
        return native;
    capture.failed_output_native=false;
    if(!capture.publication_result) {
        const auto result=Publish(capture,heard,epoch);
        if(PublicationPending(result))return result;
        capture.publication_result=result;
    }
    const auto converted=*capture.publication_result;
    if(native==Publication::Rejected||converted==Publication::Rejected)return Publication::Rejected;
    if(native==Publication::Saved||converted==Publication::Saved)return Publication::Saved;
    if(native==Publication::AlreadyPresent||converted==Publication::AlreadyPresent)return Publication::AlreadyPresent;
    return Publication::Cancelled;
}
struct SaveJob {std::unique_ptr<Capture> capture;Heard heard;unsigned epoch=0;size_t reserved=0;
    bool unmatched=false;std::string correlation;unsigned retry_attempt=0;
    RecordCounter metadata_counter;};
static BoundedQueue<SaveJob,2> saves;
struct ReleaseAuditJob {
    std::unique_ptr<Capture> capture;
    const char* reason=nullptr;
    ownership::OwnershipBinding binding{};
    bool has_binding=false;
};
static BoundedQueue<ReleaseAuditJob,32> release_audits;
static HANDLE save_event=nullptr;
// Keep the dump open until both reader and publisher have emitted their final
// dispositions. The last worker closes it; neither waits for the other's I/O.
static std::atomic<unsigned> dump_worker_count{0};
struct DumpWorkerLifetime {
    DumpWorkerLifetime(){dump_worker_count.fetch_add(1,std::memory_order_acq_rel);}
    ~DumpWorkerLifetime(){if(dump_worker_count.fetch_sub(1,std::memory_order_acq_rel)==1)stream_dump::Stop();}
};
static hooks::InitController audio_init(1000,hooks::compatibility::Hook::AudioCapture);
static bool QueueReleaseAudit(Capture& capture,const char* reason,
                              const ownership::DecoderOwnershipTracker* tracker=nullptr) {
    ReleaseAuditJob job;job.reason=reason;
    if(tracker&&capture.capture_token) {job.binding=tracker->Binding(capture.capture_token);job.has_binding=true;}
    MemoryBudgetLock guard;
    const auto retained=capture.retained_reserved,previous=capture.publication_reserved;
    const auto reserved=capture.Capacity();
    try {job.capture=std::make_unique<Capture>(std::move(capture));}
    catch(...) {return false;}
    capture.retained_reserved=capture.publication_reserved=0;
    job.capture->retained_reserved=0;job.capture->publication_reserved=reserved;
    capture_reserved.fetch_sub(retained);
    ResizePublicationCharge(previous,reserved);
    if(!release_audits.Push(std::move(job))) {
        ResizePublicationCharge(reserved,previous);
        capture=std::move(*job.capture);
        capture.retained_reserved=retained;capture.publication_reserved=previous;
        capture_reserved.fetch_add(retained);
        return false;
    }
    if(save_event)SetEvent(save_event);
    return true;
}
static bool DrainOneReleaseAudit() {
    ReleaseAuditJob job;if(!release_audits.Pop(job))return false;
    struct Release {
        ReleaseAuditJob& job;
        ~Release() {
            const auto reserved=job.capture->publication_reserved;
            job.capture.reset();publishing_reserved.fetch_sub(reserved);
        }
    } release{job};
    CheckBeforeRelease(*job.capture,job.reason,nullptr,job.has_binding?&job.binding:nullptr);
    return true;
}
static void DrainReleaseAudits() {while(DrainOneReleaseAudit()) {}}
// Existing-file checks share the publication worker, but never consume an audio
// queue slot. They perform optional filename conversion and metadata filling.
// Rapid track changes retain only one superseding request; serial cancellation
// rejects an older request after a new track/settings observation.
struct FilenameCheck {
    Catalog catalog;Tags tags;Settings settings;
    PlaybackQualitySnapshot quality;
    uint64_t media_identity=0;
    std::string playback_instance;
    uint64_t serial=0;
};
static SRWLOCK filename_check_lock=SRWLOCK_INIT;
static std::optional<FilenameCheck> pending_filename_check;
// Producer-only state: the capture worker owns these two fields.
static std::string last_filename_check_key;
static std::string last_auto_skip_playback;
static uint64_t last_filename_check_serial=0,queued_filename_check_serial=0;
static void CancelFilenameChecks() {
    filename_check_serial.fetch_add(1,std::memory_order_acq_rel);
    last_filename_check_key.clear();last_filename_check_serial=queued_filename_check_serial=0;
}
static void QueueFilenameCheck(const Media& media,const Settings& settings) {
    try {
        const bool convert=settings.convert_numbered_filenames&&!settings.track_number_in_filename;
        const bool update=settings.metadata&&settings.update_existing_metadata&&
            media.spotify_uri.rfind("spotify:episode:",0)!=0;
        const bool auto_skip=settings.auto_skip_downloaded&&media.source==MediaSource::Spotify&&
            media.spotify_uri.rfind("spotify:track:",0)==0&&!media.playback_instance.empty();
        if(!settings.downloads || (!convert&&!update&&!auto_skip) || media.title.empty() || !media.playing) {
            if(!last_filename_check_key.empty())CancelFilenameChecks();
            return;
        }
        const auto metadata_revision=update?MetadataRevision():0;
        const auto media_identity=PlaybackIdentity(media.PlaybackKey());
        const auto quality=auto_skip?ReadPlaybackQuality():PlaybackQualitySnapshot{};
        auto catalog=CatalogFor(media,settings.music_layout,settings.music_path_template);
        std::string key;
        auto text=[&](const std::string& value){key+=std::to_string(value.size())+":"+value;};
        auto wide=[&](const std::wstring& value){text(Utf8(value));};
        // Use raw identity, not sanitized filenames: A/B and A:B may share a
        // basename but are still distinct recordings when Spotify URI is absent.
        const std::wstring* fields[]={&settings.root,&catalog.title,&catalog.artist,&catalog.folder_artist,&catalog.legacy_artist,&catalog.album,&catalog.author,&catalog.series,&catalog.book,&catalog.show,&catalog.path_template,&catalog.track_artist};
        for(const auto* field:fields)wide(*field);
        text(catalog.spotify_uri);text(catalog.spotify_album_uri);
        if(auto_skip) {
            text(media.playback_instance);
            key+=std::to_string(quality.identity)+":"+std::to_string(unsigned(quality.format))+":"+
                std::to_string(quality.rate)+":"+std::to_string(quality.channels)+":"+
                std::to_string(quality.bits)+":"+std::to_string(quality.display_only)+":"+
                std::to_string(quality.MatchesPlaybackInstance(media.playback_instance))+":";
        }
        key+=std::to_string(unsigned(catalog.kind))+":"+std::to_string(catalog.track)+":"+
            std::to_string(catalog.disc)+":"+std::to_string(catalog.episode_year)+":"+
            std::to_string(catalog.duration)+":"+std::to_string(settings.generation)+":"+std::to_string(settings.music_folder)+":"+
            std::to_string(unsigned(catalog.music_layout))+":"+std::to_string(catalog.year)+":"+std::to_string(metadata_revision);
        // Invalidate the previous intent even if submission loses the try-lock.
        // Retrying this same intent preserves its serial instead of starving I/O.
        if(key!=last_filename_check_key || last_filename_check_serial!=filename_check_serial.load(std::memory_order_acquire)) {
            last_filename_check_serial=filename_check_serial.fetch_add(1,std::memory_order_acq_rel)+1;
            last_filename_check_key.swap(key);
        }
        if(queued_filename_check_serial==last_filename_check_serial)return;
        Tags tags;
        tags.fields={{"TITLE",Utf8(media.title)},{"ARTIST",Utf8(media.artist)},
            {"ALBUM",Utf8(media.album)},{"ALBUMARTIST",Utf8(media.album_artist)},
            {"TRACKNUMBER",std::to_string(media.track)}};
        if(!media.genre.empty())tags.fields.push_back({"GENRE",Utf8(media.genre)});
        EnrichTags(media,tags);ApplyCatalogIdentity(tags,catalog);
        FilenameCheck check{std::move(catalog),std::move(tags),settings,quality,media_identity,
            media.playback_instance,last_filename_check_serial};
        TryExclusiveSrw guard(filename_check_lock);
        if(!guard)return;
        if(check.serial!=filename_check_serial.load(std::memory_order_acquire))return;
        pending_filename_check=std::move(check);
        queued_filename_check_serial=last_filename_check_serial;
        SetEvent(save_event);
    }catch(...) {CancelFilenameChecks(); /* Retry later; never leave an older request authorized. */}
}
static std::optional<FilenameCheck> TakeFilenameCheck() {
    ExclusiveSrw guard(filename_check_lock);
    auto check=std::move(pending_filename_check);pending_filename_check.reset();return check;
}
static void ProcessFilenameCheck(const FilenameCheck& check) {
    auto current=[&] {
        const auto settings=GetSettings();
        const bool convert=settings.convert_numbered_filenames&&!settings.track_number_in_filename;
        const bool update=settings.metadata&&settings.update_existing_metadata&&check.catalog.kind!=MediaKind::Podcast;
        const bool auto_skip=settings.auto_skip_downloaded&&check.catalog.kind!=MediaKind::Podcast&&
            !check.playback_instance.empty();
        return check.serial==filename_check_serial.load(std::memory_order_acquire) &&
            settings.generation==check.settings.generation && settings.downloads &&
            (convert||update||auto_skip);
    };
    if(!current())return;
    auto inspect=[&](RecordingDirectory& directory,bool duplicates) {
        for(const auto& format:kRecordingFormats) {
            if(!current())return true;
            const auto bases=duplicates
                ?DuplicateLookupPaths(check.settings.root,check.catalog,format.extension,check.settings.music_folder,false)
                :std::vector<std::wstring>{OutputPath(check.settings.root,check.catalog,format.extension,check.settings.music_folder,false)};
            for(const auto& base:bases) {
                if(base.empty())continue;
                auto resolved=ResolveRecordingDestination(base,check.catalog,false,&directory);
                if(!current()||resolved.state==RecordingDestinationState::Blocked)return true;
                if(resolved.state!=RecordingDestinationState::Existing||!resolved.recording.complete)continue;
                if(ConvertResolvedFilename(resolved,check.catalog,check.settings,format.extension,check.serial,duplicates)==FilenameConversion::Failed)
                    LogEvent(LogKind::Failure,"failed","filename conversion deferred; existing recording retained | "+Utf8(check.catalog.title));
                if(!current())return true;
                const bool format_enabled=SourceFormatEnabled(format.codec,check.settings);
                const auto result=format_enabled?FillExistingRecording(resolved,check.tags,check.catalog,check.settings)
                                                :FileMetadataUpdate::Skipped;
                if(result!=FileMetadataUpdate::Skipped) {
                    const auto identity=Utf8(check.catalog.artist)+" - "+Utf8(check.catalog.title);
                    if(result==FileMetadataUpdate::Updated)
                        LogEvent(LogKind::Activity,"updated","metadata and artwork updated; existing audio retained | "+identity);
                    else
                        LogEvent(LogKind::Failure,"failed","metadata update failed; existing file retained | "+identity);
                }
                if(!current())return true;
                // An unchanged recording can still be absent from the Saved index.
                if(result==FileMetadataUpdate::Skipped&&resolved.recording.owned&&check.settings.marked_when_downloaded)
                    QueueMarkedFile(check.settings.root,resolved.path);
                const auto playback_key=check.catalog.spotify_uri+"\x1f"+check.playback_instance;
                if(result!=FileMetadataUpdate::Failed&&resolved.recording.owned&&check.settings.auto_skip_downloaded&&
                   check.catalog.kind!=MediaKind::Podcast&&playback_key!=last_auto_skip_playback&&
                   ShouldAutoSkipDownloaded(check.quality,check.media_identity,check.playback_instance,
                                            resolved.recording.quality)) {
                    const auto token=QueueAutoSkipRequest(check.catalog.spotify_uri,check.playback_instance,
                        check.settings.generation);
                    if(token) {
                        last_auto_skip_playback=playback_key;
                        LogEvent(LogKind::Activity,"auto-skip","requested after existing-file metadata check | "+
                            Utf8(check.catalog.artist)+" - "+Utf8(check.catalog.title));
                    }
                }
                return true; // Best verified format/recording found; no new audio is created.
            }
        }
        return false;
    };
    RecordingDirectory directory;
    if(!ListRecordingDirectory(OutputPath(check.settings.root,check.catalog,L".flac",check.settings.music_folder,false),directory,&check.catalog))return;
    if(inspect(directory,false))return;
    const auto duplicate=DuplicateOutputPath(check.settings.root,check.catalog,L".flac",check.settings.music_folder,false);
    RecordingDirectory duplicate_directory;
    if(duplicate.empty()||!ListRecordingDirectory(duplicate,duplicate_directory,&check.catalog))return;
    inspect(duplicate_directory,true);
}
// Verify and optionally remove the exact held object. A raced pathname can never
// authorize cleanup of another job's artifacts.
struct ArchiveReservation {
    HANDLE file=INVALID_HANDLE_VALUE;
    ~ArchiveReservation(){if(file!=INVALID_HANDLE_VALUE)CloseHandle(file);}
};
static Publication PublishUnmatched(SaveJob& job) {
    auto& capture=*job.capture;
    capture.construction_memory_denial.reset();
    const auto settings=GetSettings();
    const auto outcome=[&](Publication status,const char* reason) {
        TraceCaptureDisposition(capture,"unmatched-publication-detail",reason);return status;
    };
    if(!settings.downloads||settings.capture_epoch!=job.epoch||!settings.save_unmatched)
        return outcome(Publication::Cancelled,"downloads-disabled-capture-epoch-changed-or-save-unmatched-disabled");
    if(const auto error=PreparePublicationSource(capture)) {
        if(error->status==Publication::Rejected)LogEvent(LogKind::Failure,"failed",error->detail);
        return outcome(error->status,error->detail.c_str());
    }
    const auto fail=[&](const char* reason) {
        if(capture.publication_error!=reason) {
            capture.publication_error=reason;
            LogEvent(LogKind::Warning,"warning",std::string(reason)+"; unmatched bytes retained for retry");
        }
        return Publication::RetryIO;
    };
    if(capture.unmatched_name.empty()) {
        GUID id{};if(FAILED(CoCreateGuid(&id)))return fail("could not allocate unmatched identity");
        wchar_t guid[40]{};StringFromGUID2(id,guid,40);
        auto time=capture.started_utc;if(!time.wYear)GetSystemTime(&time);
        wchar_t stamp[64]{};swprintf(stamp,64,L"%04u-%02u-%02u_%02u-%02u-%02u.%03uZ-",
            time.wYear,time.wMonth,time.wDay,time.wHour,time.wMinute,time.wSecond,time.wMilliseconds);
        capture.unmatched_name=std::wstring(stamp)+guid;
    }
    if(capture.aac&&capture.publication_artifact.bytes.empty()) {
        std::vector<uint8_t> packaged;
        if(const auto error=PreparePublicationAac(capture,{},packaged)) {
            if(error->status==Publication::RetryIO)return fail(error->detail.c_str());
            if(error->status==Publication::Rejected)LogEvent(LogKind::Failure,"failed",error->detail);
            return outcome(error->status,error->detail.c_str());
        }
        capture.publication_artifact.bytes=std::move(packaged);
    }
    const auto extension=capture.Extension();
    const auto& bytes=capture.publication_artifact.bytes.empty()?capture.publication_source:capture.publication_artifact.bytes;
    const auto audio_hash=std::to_string(Fnv1a64(bytes.data(),bytes.size()));
    auto metadata=job.correlation;
    if(metadata.size()>=2)metadata.resize(metadata.size()-2);else metadata="{\"reason\":\"unresolved recording\"";
    metadata+=",\"job\":\""+Utf8(capture.unmatched_name)+"\",\"audio_hash\":\""+
        audio_hash+"\",\"complete\":true,\"validation\":\"valid\"}\n";
    const auto marker="{\"version\":1,\"job\":\""+Utf8(capture.unmatched_name)+"\",\"audio_bytes\":"+
        std::to_string(bytes.size())+",\"audio_hash\":\""+audio_hash+
        "\",\"metadata_hash\":\""+std::to_string(Fnv1a64(metadata.data(),metadata.size()))+"\"}\n";
    auto acknowledge=[&](UnmatchedAttempt& committed) {
        bool cleaned=true;
        for(auto& old:capture.unmatched_attempts)if(&old!=&committed) {
            cleaned=VerifiedArchiveFile(old.base+L".commit",marker.data(),marker.size(),true)&&cleaned;
            cleaned=VerifiedArchiveFile(old.base+extension,bytes.data(),bytes.size(),true)&&cleaned;
            cleaned=VerifiedArchiveFile(old.base+L".json",metadata.data(),metadata.size(),true)&&cleaned;
            cleaned=VerifiedArchiveFile(old.base+L".commit.partial",marker.data(),marker.size(),true)&&cleaned;
            cleaned=VerifiedArchiveFile(old.base+extension+L".partial",bytes.data(),bytes.size(),true)&&cleaned;
            cleaned=VerifiedArchiveFile(old.base+L".json.partial",metadata.data(),metadata.size(),true)&&cleaned;
        }
        if(!cleaned)return fail("committed unmatched pair awaits verified old-artifact cleanup");
        LogEvent(LogKind::Activity,"unmatched","saved "+std::to_string(bytes.size())+" bytes to "+Utf8(committed.base+extension));
        return Publication::Saved;
    };
    // Recover commit-before-ack even if the selected root has since changed.
    for(auto& attempt:capture.unmatched_attempts) {
        ArchiveReservation audio,sidecar,committed;
        if(VerifiedArchiveFile(attempt.base+extension,bytes.data(),bytes.size(),false,&audio.file)&&
           VerifiedArchiveFile(attempt.base+L".json",metadata.data(),metadata.size(),false,&sidecar.file)&&
           VerifiedArchiveFile(attempt.base+L".commit",marker.data(),marker.size(),false,&committed.file)) {
#ifdef FLOGGFY_PUBLICATION_TEST
            PublicationTestPhase(L"unmatched-recovered-pair",attempt.base);
#endif
            return acknowledge(attempt);
        }
    }
    auto found=std::find_if(capture.unmatched_attempts.begin(),capture.unmatched_attempts.end(),
        [&](const auto& attempt){return attempt.root==settings.root&&attempt.destination_revision==settings.destination_revision;});
    if(found==capture.unmatched_attempts.end()) {
        // Keep destination bookkeeping bounded without discarding recoverable audio.
        if(capture.unmatched_attempts.size()>=16)return outcome(Publication::Blocked,"destination-attempt-limit");
        capture.unmatched_attempts.push_back({settings.root,settings.root+L"\\Unmatched\\"+capture.unmatched_name+L"-"+std::to_wstring(settings.destination_revision),settings.destination_revision});
        found=std::prev(capture.unmatched_attempts.end());
    }
    auto& attempt=*found;
    if(!EnsureDirectory(settings.root+L"\\Unmatched"))return fail("could not create Unmatched folder");
    if(!WriteArchiveFile(attempt.base+L".json",metadata.data(),metadata.size()))return fail("could not save unmatched metadata");
#ifdef FLOGGFY_PUBLICATION_TEST
    PublicationTestPhase(L"unmatched-json",attempt.base);
#endif
    auto latest=GetSettings();
    if(!latest.downloads||latest.capture_epoch!=job.epoch||!latest.save_unmatched)
        return outcome(Publication::Cancelled,"capture-settings-changed-after-sidecar");
    if(latest.root!=settings.root||latest.destination_revision!=settings.destination_revision)
        return outcome(Publication::Replan,"destination-changed-after-sidecar");
    if(!WriteArchiveFile(attempt.base+extension,bytes.data(),bytes.size()))return fail("could not save unmatched audio");
#ifdef FLOGGFY_PUBLICATION_TEST
    PublicationTestPhase(L"unmatched-audio",attempt.base);
#endif
    ArchiveReservation audio,sidecar;
    if(!VerifiedArchiveFile(attempt.base+extension,bytes.data(),bytes.size(),false,&audio.file)||
       !VerifiedArchiveFile(attempt.base+L".json",metadata.data(),metadata.size(),false,&sidecar.file))return fail("could not verify unmatched pair");
    latest=GetSettings();
    if(!latest.downloads||latest.capture_epoch!=job.epoch||!latest.save_unmatched)
        return outcome(Publication::Cancelled,"capture-settings-changed-before-commit");
    if(latest.root!=settings.root||latest.destination_revision!=settings.destination_revision)
        return outcome(Publication::Replan,"destination-changed-before-commit");
    // This final revision check is the destination permit for the pair marker.
    if(!WriteArchiveFile(attempt.base+L".commit",marker.data(),marker.size()))return fail("could not commit unmatched pair");
    ArchiveReservation committed;
    if(!VerifiedArchiveFile(attempt.base+L".commit",marker.data(),marker.size(),false,&committed.file))return fail("could not verify unmatched commit marker");
#ifdef FLOGGFY_PUBLICATION_TEST
    PublicationTestPhase(L"unmatched-committed",attempt.base);
#endif
    return acknowledge(attempt);
}
static DWORD WINAPI SaveWorker(LPVOID) {
    DumpWorkerLifetime dump_lifetime;
    RetrySchedule<SaveJob> retries;
    // A failed retry-node allocation must leave the completed job owned. This
    // allocation-free emergency slot is consumed before taking another job.
    std::optional<SaveJob> emergency_retry;
    uint64_t emergency_after=0;
    bool prefer_fresh=true;
    while(workers_running.load(std::memory_order_acquire)) {
        SaveJob job;bool found=false;
        if(emergency_retry) {
            const auto now=GetTickCount64();
            if(now<emergency_after) {WaitForSingleObject(save_event,DWORD(std::min<uint64_t>(200,emergency_after-now)));continue;}
            job=std::move(*emergency_retry);emergency_retry.reset();found=true;
        } else if(prefer_fresh&&saves.Pop(job)) {found=true;prefer_fresh=false;}
        else if(auto retry=retries.PopDue(GetTickCount64())) {
            job=std::move(*retry);found=true;prefer_fresh=true;
        } else if(saves.Pop(job)) {found=true;prefer_fresh=false;}
        if(!found) {
            if(DrainOneReleaseAudit())continue;
            auto check=TakeFilenameCheck();
            if(check) {
                try {ProcessFilenameCheck(*check);}catch(...) {Log(LogKind::Failure,"filename check failed; existing recordings retained");}
                continue;
            }
            const auto deadline=retries.NextDeadline();const auto now=GetTickCount64();
            const DWORD wait=deadline?DWORD(*deadline<=now?0:std::min<uint64_t>(200,*deadline-now)):200;
            WaitForSingleObject(save_event,wait);continue;
        }
        auto& capture=*job.capture;
        auto result=Publication::RetryIO;
        try {
            result=job.unmatched?PublishUnmatched(job):PublishOutputs(capture,job.heard,job.epoch);
        } catch(...) {
            TraceCaptureDisposition(*job.capture,"publication-retry","publication-exception");
            Log(LogKind::Failure,"publication exception; completed recording retained for retry");
        }
        auto& failed_output=capture.FailedPublication();
        const bool memory_blocked=result==Publication::Blocked&&failed_output.UncommittedConstructionMemoryDenial();
        if(memory_blocked) {
            const auto& denial=*failed_output.construction_memory_denial;
            const bool release=denial.intrinsic_oversize||failed_output.memory_retry_attempt!=0;
            const bool native_fallback=release&&capture.mp3_timing==0&&capture.pcm_mode!=Mp3Conversion::Off&&
                !capture.pcm_rejected&&!capture.transcoded;
            const auto* disposition=denial.intrinsic_oversize?"recording exceeds the configured budget":
                release?"memory still unavailable after retry":"waiting 30 seconds to retry";
            constexpr double MiB=1024*1024;
            char detail[384];snprintf(detail,sizeof(detail),
                "publication memory: %s; %s | configured=%.2f MiB required=%.2f MiB (%zu bytes) "
                "required_with_other_captures=%.2f MiB (%zu bytes) capture=%llu",
                disposition,native_fallback?"conversion skipped; native recording retained":
                    release?"unsaved recording released":"recording retained",
                denial.limit/MiB,denial.intrinsic_peak/MiB,denial.intrinsic_peak,
                denial.global_peak/MiB,denial.global_peak,static_cast<unsigned long long>(capture.capture_token));
            Log(release?LogKind::Failure:LogKind::Warning,detail);
            failed_output.publication_error.clear();
            if(native_fallback) {
                RejectPcmConversion(capture,"post-encode-memory-budget");
                failed_output.construction_memory_denial.reset();
                result=Publication::Replan;
            } else if(release) {
                failed_output.publication_result=Publication::Rejected;
                result=capture.original_publication&&!job.unmatched?Publication::Replan:Publication::Rejected;
            } else ++failed_output.memory_retry_attempt;
        }
        const char* outcome=result==Publication::Saved?"saved":result==Publication::AlreadyPresent?"already-present":
            result==Publication::Replan?"settings-or-metadata-changed":result==Publication::RetryIO?"retry-io":
            result==Publication::Blocked?"blocked":result==Publication::Rejected?"rejected":"cancelled";
        TraceCaptureDisposition(*job.capture,job.unmatched?"unmatched-publication":"named-publication",outcome);
        if((result==Publication::RetryIO||result==Publication::Blocked)&&!failed_output.publication_error.empty())
            TraceCaptureDisposition(*job.capture,"publication-detail",failed_output.publication_error.c_str());
        const auto reserved=job.capture->Capacity();
        {
            ExclusiveSrw guard(memory_budget_lock);
            const auto charged=job.capture->publication_reserved?job.capture->publication_reserved:job.reserved;
            ResizePublicationCharge(charged,reserved);
            job.capture->publication_reserved=reserved;
        }
        job.reserved=reserved;
        if(result==Publication::RetryIO||result==Publication::Replan||result==Publication::Blocked) {
            const auto delay=result==Publication::Replan?0u:result==Publication::Blocked?30000u:
                std::min(30000u,1000u<<std::min(5u,job.retry_attempt++));
            // All retained jobs remain included in publishing_reserved, so the
            // configured RAM budget bounds this backlog without blocking fresh jobs.
            const auto after=GetTickCount64()+delay;
            if(!memory_blocked&&(DebugLoggingEnabled()||stream_dump::Enabled())) {
                char line[220];snprintf(line,sizeof(line),
                    "publication_retry capture=%llu epoch=%u attempt=%u delay_ms=%u memory_bytes=%zu reason=%s",
                    static_cast<unsigned long long>(job.capture->capture_token),job.capture->capture_epoch,
                    job.retry_attempt,delay,job.reserved,outcome);DecisionLog(line);
            }
            try {retries.Push(std::move(job),after);}
            catch(...) {
                emergency_retry.emplace(std::move(job));emergency_after=after;
                Log(LogKind::Warning,"retry queue allocation failed; completed recording retained in emergency slot");
            }
            // A failed destination must not block unrelated metadata checks.
            auto check=TakeFilenameCheck();
            if(check)try {ProcessFilenameCheck(*check);}catch(...) {Log(LogKind::Diagnostic,"filename check deferred");}
            continue;
        }
        if(result==Publication::Rejected)
            LogRecordingStatus(capture,"rejected",memory_blocked?"publication-memory-release":"publication-rejected","save-worker");
        if(result==Publication::Cancelled)LogRecordingStatus(capture,"discarded","publication-cancelled","save-worker");
        if(result==Publication::AlreadyPresent||result==Publication::Cancelled)recording_counters.skipped.fetch_add(1,std::memory_order_relaxed);
        else if(result==Publication::Saved)
            (job.unmatched?recording_counters.unmatched:recording_counters.saved).fetch_add(1,std::memory_order_relaxed);
        job.capture.reset();job.metadata_counter.Reset();publishing_reserved.fetch_sub(job.reserved);
    }
    while(auto retry=retries.PopDue(UINT64_MAX)) {
        TraceCaptureDisposition(*retry->capture,"released","shutdown-pending-retry","retry-pending");
        publishing_reserved.fetch_sub(retry->reserved);
    }
    if(emergency_retry) {
        TraceCaptureDisposition(*emergency_retry->capture,"released","shutdown-emergency-retry","retry-pending");
        publishing_reserved.fetch_sub(emergency_retry->reserved);
    }
    SaveJob pending;
    while(saves.Pop(pending)) {
        TraceCaptureDisposition(*pending.capture,"released","shutdown-pending-publication","queued");
        pending.capture.reset();pending.metadata_counter.Reset();publishing_reserved.fetch_sub(pending.reserved);
    }
    DrainReleaseAudits();
    return 0;
}
enum class EncodedCodec { Unknown,Ogg,Flac,Aac,Mp3,Rejected };
struct EncodedCaptureState {
    EncodedCodec codec=EncodedCodec::Unknown;
    unsigned epoch=0;uint64_t generation=0;double last=0;
    size_t length=0;
    bool complete=false,boundary_pending=false;unsigned padding=0;
    std::array<unsigned char,8> boundary_prefix{};size_t boundary_length=0;
    std::array<unsigned char,42> quality_prefix{};size_t quality_prefix_size=0;double quality_start=0;
    // The largest possible Ogg page, also used to collect the four-byte probe.
    std::array<unsigned char,65307> bytes{};
};
struct CaptureBuffers {
    ownership::DecoderOwnershipTracker* ownership_tracker=nullptr;
    RecordingHistory history;
    RetiredMatchEvidence retired_evidence;
    uint64_t matcher_pruned_metadata=0;
    // Recomputed by the ordinary matcher; never an assignment or save permit.
    uint64_t live_quality_generation=0;
    Quality live_quality;
    bool unidentified_interstitial_active=false;
    bool unidentified_advertisement=false;
    std::string unidentified_successor_uri;
    std::string unidentified_successor_instance;
    std::map<uintptr_t,std::unique_ptr<EncodedCaptureState>> encoded;
    std::map<uintptr_t,std::unique_ptr<Capture>> active;
    struct OggKey {
        uintptr_t context=0;uint32_t serial=0;
        bool operator<(const OggKey& other) const noexcept {
            return context<other.context || (context==other.context&&serial<other.serial);
        }
    };
    std::map<OggKey,std::unique_ptr<Capture>> ogg_active;
    std::vector<std::unique_ptr<Capture>> ready;
    template<class Visitor>
    void ForEachActiveCapture(const Visitor& visit) const {
        for(const auto& item:active)visit(*item.second);
        for(const auto& item:ogg_active)visit(*item.second);
    }
    template<class Visitor>
    void ForEachCapture(const Visitor& visit) const {
        ForEachActiveCapture(visit);
        for(const auto& item:ready)visit(*item);
    }
    size_t AvailableBytes() const {
        size_t used=publishing_reserved.load()+encoded.size()*(sizeof(EncodedCaptureState)+64);
        ForEachCapture([&](const Capture& item){used+=item.Capacity();});
        return used<memory_limit?memory_limit-used:0;
    }
    bool Append(Capture& capture,const Slot& slot) const {
        if(!capture.data.Append(slot.bytes,slot.length,AvailableBytes()))return false;
        capture.bytes+=slot.length;
        return true;
    }
    template<class Streams>
    auto MoveToReady(Streams& streams,typename Streams::iterator item) {
        ready.push_back(std::move(item->second));
        return streams.erase(item);
    }
    template<class Streams>
    auto RetainUnresolved(Streams& streams,typename Streams::iterator item,double time,
                          const char* reason,ownership::CaptureAbortReason abort_reason=ownership::CaptureAbortReason::InvalidData) {
        auto& capture=*item->second;
        if(!capture.exact_identity)retired_evidence.RememberCapture(
            {capture.capture_token,capture.born,DeclaredCaptureDuration(capture)});
        capture.ambiguous=true;capture.finished=time;capture.retention_reason=reason;
        capture.stream.active=false;
        TraceCaptureDisposition(capture,"retained-unresolved",reason);
        if(ownership_tracker&&capture.capture_token)
            ownership_tracker->AbortCapture(capture.capture_token,abort_reason);
        return MoveToReady(streams,item);
    }
    // Lightweight evidence boundaries survive removal of unmatched bytes/records.
    double lost_capture_start_through=-std::numeric_limits<double>::infinity();
    struct LostActiveEvidence {double born=0,duration=0;uint64_t listen_generation=0;};
    std::array<LostActiveEvidence,32> lost_active{};
    unsigned lost_active_count=0,next_lost_active=0;
    void RecordLostActive(Capture* capture,
                          ownership::CaptureAbortReason reason=ownership::CaptureAbortReason::InvalidData,
                          bool defer_audit=false) {
        if(!capture)return;
        live_quality_generation=0;live_quality={};
        const char* cause=reason==ownership::CaptureAbortReason::DecoderError?"decoder-error":
            reason==ownership::CaptureAbortReason::InvalidData?"invalid-data":
            reason==ownership::CaptureAbortReason::Reinitialized?"decoder-reinitialized":
            reason==ownership::CaptureAbortReason::MemoryLimit?"memory-limit":
            reason==ownership::CaptureAbortReason::QueueLoss?"capture-queue-loss":
            reason==ownership::CaptureAbortReason::SettingsChange?"settings-change":
            reason==ownership::CaptureAbortReason::Timeout?"timeout":"shutdown";
        TraceCaptureDisposition(*capture,"discard-requested",cause);
        capture->matcher_snapshot.abort_reason=unsigned(reason);
        EmitMatcherSnapshot(*capture,MatcherReason::CaptureAborted);
        const auto born=capture->born,duration=DeclaredCaptureDuration(*capture);
        if(!capture->exact_identity)retired_evidence.RememberCapture({capture->capture_token,born,duration});
        const auto lost_generation=capture->mp3&&ownership_tracker&&capture->capture_token?
            ownership_tracker->Binding(capture->capture_token).listen_generation:0;
        if(ownership_tracker&&capture->capture_token) {
            ownership_tracker->AbortCapture(capture->capture_token,reason);
            if(DebugLoggingEnabled()||stream_dump::Enabled()) {
                const auto binding=ownership_tracker->Binding(capture->capture_token);
                char line[260];snprintf(line,sizeof(line),
                    "ownership event=capture-abort capture=%llu owner=%llu abort_reason=%u state=%u state_reason=%s",
                    static_cast<unsigned long long>(binding.capture_token),
                    static_cast<unsigned long long>(binding.owner_token),unsigned(reason),unsigned(binding.state),
                    ownership::OwnershipReasonName(binding.reason));
                DecisionLog(line);
            }
        }
        if(!defer_audit||!QueueReleaseAudit(*capture,"active capture discarded",ownership_tracker))
            CheckBeforeRelease(*capture,"active capture discarded",ownership_tracker);
        if(lost_active_count==lost_active.size())
            lost_capture_start_through=std::max(lost_capture_start_through,lost_active[next_lost_active].born+20);
        else ++lost_active_count;
        lost_active[next_lost_active]={born,duration,lost_generation};
        next_lost_active=(next_lost_active+1)%lost_active.size();
    }
    template<class Streams>
    auto DiscardActive(Streams& streams,typename Streams::iterator item,
                       ownership::CaptureAbortReason reason=ownership::CaptureAbortReason::InvalidData,
                       bool defer_audit=false) {
        RecordLostActive(item->second.get(),reason,defer_audit);
        return streams.erase(item);
    }
    bool LostActiveMatches(const Heard& heard) const {
        if(heard.start<=lost_capture_start_through)return true;
        for(unsigned i=0;i<lost_active_count;++i) {
            const auto& evidence=lost_active[i];
            if(evidence.listen_generation&&evidence.listen_generation!=heard.generation)continue;
            if(evidence.born>=heard.start-20&&evidence.born<=heard.start+3&&evidence.born<heard.finish&&
               (!evidence.duration||std::fabs(evidence.duration-heard.media.duration)<=1.0))return true;
        }
        return false;
    }
};
static bool CompleteMp3Capture(std::map<uintptr_t,std::unique_ptr<Capture>>::iterator,
                               CaptureBuffers&,double);
static void RefreshCaptureBudget(CaptureBuffers& buffers) {
    MemoryBudgetLock lock;
    size_t used=buffers.encoded.size()*(sizeof(EncodedCaptureState)+64);
    const auto account=[&](Capture& capture) {
        capture.retained_reserved=capture.Capacity();used+=capture.retained_reserved;
    };
    buffers.ForEachCapture(account);
    capture_reserved.store(used);
}
// Serializes construction reservations with capture-worker allocations. The
// hook callbacks only queue data and never acquire this worker-only lock.
struct CaptureBudgetScope {
    MemoryBudgetLock lock;
    CaptureBuffers& buffers;
    explicit CaptureBudgetScope(CaptureBuffers& value):buffers(value){}
    ~CaptureBudgetScope() {RefreshCaptureBudget(buffers);}
};
static void TraceCaptureDiscard(const Capture& capture,double now) {
    if(capture.lossless)stream_dump::CaptureEvent(capture.capture_context,capture.capture_epoch,0,
        "capture_discard",nullptr,0,now);
}
static void ResetCaptureBuffers(CaptureBuffers& buffers,ownership::DecoderOwnershipTracker* tracker,
                                unsigned epoch,double now) {
    CaptureBudgetScope budget(buffers);
    stream_dump::CaptureEvent(0,epoch,0,"capture_reset",nullptr,0,now);
    buffers={};buffers.ownership_tracker=tracker;
}
static void PruneExcessCaptures(CaptureBuffers& buffers,double now) {
    if(buffers.active.size()<=32&&buffers.ogg_active.size()<=32)return;
    // Capacity pressure is explicit resource evidence; elapsed time alone is
    // not a reason to declare otherwise valid audio unrelated or invalid.
    const auto prune=[&](auto& streams) {
        while(streams.size()>32) {
            const auto oldest=std::min_element(streams.begin(),streams.end(),
                [](const auto& left,const auto& right){return left.second->born<right.second->born;});
            TraceCaptureDiscard(*oldest->second,now);
            buffers.DiscardActive(streams,oldest,ownership::CaptureAbortReason::MemoryLimit);
        }
    };
    prune(buffers.active);prune(buffers.ogg_active);
    RefreshCaptureBudget(buffers);
}
static void ReleaseCaptureBuffers(CaptureBuffers& buffers) {
    buffers.ForEachActiveCapture([&](Capture& capture) {
        buffers.RecordLostActive(&capture,ownership::CaptureAbortReason::Shutdown);
    });
    for(auto& capture:buffers.ready)
        CheckBeforeRelease(*capture,"worker shutdown",buffers.ownership_tracker);
    buffers.active.clear();buffers.ogg_active.clear();buffers.ready.clear();buffers.encoded.clear();
    RefreshCaptureBudget(buffers);
}
static bool ApplyCaptureQueueLosses(CaptureBuffers& buffers,const CaptureQueueLossBatch& loss,double now) {
    if(!loss.global&&!loss.count)return false;
    if(loss.global)stream_dump::CaptureEvent(0,0,0,"queue_loss_global",nullptr,0,now);
    else for(unsigned i=0;i<loss.count;++i)
        stream_dump::CaptureEvent(loss.entries[i].context,loss.entries[i].epoch,0,"queue_loss",nullptr,0,now);
    constexpr auto reason=ownership::CaptureAbortReason::QueueLoss;
    if(loss.global) {
        buffers.ForEachActiveCapture([&](Capture& capture){buffers.RecordLostActive(&capture,reason,true);});
        buffers.active.clear();buffers.ogg_active.clear();buffers.encoded.clear();
        for(auto& capture:buffers.ready)if(!capture->exact_identity) {
            capture->ambiguous=true;capture->retention_reason="global capture queue loss";
            TraceCaptureDisposition(*capture,"retained-unresolved","global-capture-queue-loss");
        }
        if(buffers.ownership_tracker)
            buffers.ownership_tracker->ObservationLost(ownership::ObservationLoss::CaptureQueue,now);
        ResetDecoderInputs();
        RefreshCaptureBudget(buffers);
        return true;
    }
    unsigned affected=0;
    for(unsigned index=0;index<loss.count;++index) {
        const auto& missing=loss.entries[index];
        {
            QueueGuard guard;
            for(auto& probe:decoder_inputs)if(probe.context==missing.context&&probe.epoch==missing.epoch&&
                (!missing.input_generation||probe.generation==missing.input_generation)) {
                probe.state=DecoderInputState::Rejected;
                break;
            }
        }
        const auto encoded=buffers.encoded.find(missing.context);
        if(encoded!=buffers.encoded.end()&&encoded->second->epoch==missing.epoch&&
           (!missing.input_generation||encoded->second->generation==missing.input_generation))
            encoded->second->codec=EncodedCodec::Rejected;
        auto active=buffers.active.find(missing.context);
        if(active!=buffers.active.end()&&active->second->mp3&&
           active->second->capture_epoch==missing.epoch&&missing.input_generation&&
           active->second->mp3_pending_generation==missing.input_generation) {
            auto& capture=*active->second;auto cut=capture.mp3_cut;
            if(cut==std::numeric_limits<size_t>::max())FindMp3StreamStart(capture.data,capture.mp3_scan,cut);
            bool preserved=false;
            if(!capture.mp3_prior_uncertain&&cut!=std::numeric_limits<size_t>::max()&&cut<=capture.data.size()&&
               capture.data.RetainPrefixAndSuffix(cut,capture.data.size())) {
                capture.bytes=capture.data.size();capture.mp3_pending_generation=0;
                capture.mp3_marker=capture.mp3_cut=std::numeric_limits<size_t>::max();
                preserved=CompleteMp3Capture(active,buffers,now);
            }
            if(!preserved) {
                active=buffers.active.find(missing.context);
                if(active!=buffers.active.end())buffers.DiscardActive(buffers.active,active,reason,true);
            }
            ++affected;continue;
        }
        if(active!=buffers.active.end()&&active->second->capture_epoch==missing.epoch&&
           (!missing.input_generation||(active->second->mp3&&active->second->mp3_generation==missing.input_generation))) {
            buffers.DiscardActive(buffers.active,active,reason,true);++affected;
        }
        for(auto stream=buffers.ogg_active.begin();stream!=buffers.ogg_active.end();) {
            if(!missing.input_generation&&stream->first.context==missing.context&&stream->second->capture_epoch==missing.epoch) {
                stream=buffers.DiscardActive(buffers.ogg_active,stream,reason,true);++affected;
            } else ++stream;
        }
        for(auto& ready:buffers.ready)
            if(ready->capture_context==missing.context&&ready->capture_epoch==missing.epoch&&
               (!missing.input_generation||(ready->mp3&&ready->mp3_generation==missing.input_generation))) {
                // A lost reuse boundary leaves the old identity window open.
                // Retain complete bytes, but never bind a later song through it.
                if(ready->exact_identity)continue;
                ready->ambiguous=true;ready->retention_reason="capture queue loss may hide a decoder reuse boundary";
                if(buffers.ownership_tracker&&ready->capture_token)
                    buffers.ownership_tracker->AbortCapture(ready->capture_token,reason);
                TraceCaptureDisposition(*ready,"retained-unresolved","capture-queue-loss");
            }
    }
    char message[160];snprintf(message,sizeof(message),
        "capture queue loss isolated contexts=%u active_captures=%u loss_reports=%llu; unrelated captures retained",
        loss.count,affected,static_cast<unsigned long long>(loss.reports));Log(affected?LogKind::Warning:LogKind::Diagnostic,message);
    RefreshCaptureBudget(buffers);
    return false;
}
static bool SpotifyCurrentItemChanged(const Media& previous,const Media& next) {
    if(previous.source!=MediaSource::Spotify||next.source!=MediaSource::Spotify||
       previous.spotify_uri.empty()||next.spotify_uri.rfind("spotify:track:",0)!=0||
       next.playback_instance.empty()||!next.playing)return false;
    return previous.spotify_uri!=next.spotify_uri||
        (!previous.playback_instance.empty()&&
         previous.playback_instance!=next.playback_instance);
}
static void ClearUnidentifiedSuccessor(CaptureBuffers& buffers) {
    buffers.unidentified_interstitial_active=false;
    buffers.unidentified_advertisement=false;
    buffers.unidentified_successor_uri.clear();
    buffers.unidentified_successor_instance.clear();
}
static bool ActiveInterstitialReason(const char* reason) noexcept {
    return reason&&(std::strcmp(reason,"client-active-advertisement")==0||
                   std::strcmp(reason,"client-active-interstitial")==0||
                   std::strcmp(reason,"client-active-without-uri")==0);
}
static void MarkUnidentifiedInterstitial(CaptureBuffers& buffers,const char* reason) {
    const bool advertisement=reason&&std::strcmp(reason,"client-active-advertisement")==0;
    const bool changed=!buffers.unidentified_interstitial_active||
        buffers.unidentified_advertisement!=advertisement;
    buffers.unidentified_interstitial_active=true;
    buffers.unidentified_advertisement=advertisement;
    buffers.unidentified_successor_uri.clear();
    buffers.unidentified_successor_instance.clear();
    if(changed)LogEvent(LogKind::Activity,"ignored",advertisement?
        "Spotify advertisement (audio excluded from downloads)":
        "Spotify interstitial without a supported URI (audio excluded from downloads)");
}
static bool PrepareUnidentifiedSuccessor(CaptureBuffers& buffers,const Media& previous,
                                         const Media& next) {
    if(!buffers.unidentified_interstitial_active)return false;
    if(next.explicit_skip||next.explicit_control||next.prior_control) {
        ClearUnidentifiedSuccessor(buffers);return false;
    }
    if(buffers.unidentified_successor_uri.empty()) {
        if(!SpotifyCurrentItemChanged(previous,next))return false;
        buffers.unidentified_successor_uri=next.spotify_uri;
        buffers.unidentified_successor_instance=next.playback_instance;
    }
    if(next.playing&&next.spotify_uri==buffers.unidentified_successor_uri&&
       next.playback_instance==buffers.unidentified_successor_instance)return true;
    if(next.source==MediaSource::Spotify&&next.playing&&
       next.spotify_uri.rfind("spotify:track:",0)==0)
        ClearUnidentifiedSuccessor(buffers);
    return false;
}
static uint64_t BindReadyCapture(CaptureBuffers& buffers,const Media& media,
                                 uint64_t generation,double observed,
                                 const std::string& transition_uri={},
                                 bool reconcile_interstitial=false) {
    if(!buffers.ownership_tracker||!generation||media.duration<=0)return 0;
    const auto& resolved_uri=media.spotify_uri.empty()?transition_uri:media.spotify_uri;
    const bool episode=resolved_uri.rfind("spotify:episode:",0)==0;
    const bool track=resolved_uri.rfind("spotify:track:",0)==0;
    const bool kind_unknown=resolved_uri.empty();
    if(!episode&&!track&&!kind_unknown)return 0;
    const auto ready_playback=media.playback_instance.empty()?0:
        buffers.ownership_tracker->PlaybackToken(media.playback_instance);
    Capture* candidate=nullptr;size_t candidates=0;
    uint64_t already_bound=0;
    const auto inspect=[&](Capture& capture) {
        if(capture.ambiguous||capture.mp3_source_staged||!capture.decoder_owner||!capture.capture_token)return;
        const auto declared=DeclaredCaptureDuration(capture);
        const bool active_ogg_without_duration=!declared&&!capture.lossless&&!capture.aac&&
            !capture.mp3&&capture.stream.pages&&!capture.finished;
        const bool active_mp3_without_duration=!declared&&(episode||track)&&capture.mp3&&
            !capture.finished&&capture.bytes;
        if((!declared&&!active_ogg_without_duration&&!active_mp3_without_duration)||
           (declared&&DurationMismatch(declared,media.duration,GetSettings().matcher_duration_ms)))return;
        const auto binding=buffers.ownership_tracker->Binding(capture.capture_token);
        if(binding.state==ownership::OwnershipState::Bound) {
            if(binding.listen_generation==generation) {
                capture.listen_generation=generation;
                if(!already_bound)already_bound=binding.playback_token;
                else if(already_bound!=binding.playback_token)already_bound=~uint64_t(0);
            } else if(!binding.listen_generation&&ready_playback&&
                      binding.playback_token==ready_playback) {
                candidate=&capture;++candidates;
            }
            return;
        }
        const bool recoverable_successor=reconcile_interstitial&&track&&
            !media.playback_instance.empty()&&
            binding.state==ownership::OwnershipState::Conflict&&
            binding.reason==ownership::OwnershipReason::AmbiguousSuccessor;
        if(binding.state==ownership::OwnershipState::AwaitingPlaybackInstance||recoverable_successor) {
            candidate=&capture;++candidates;
        }
    };
    buffers.ForEachCapture(inspect);
    if(already_bound&&already_bound!=~uint64_t(0))return already_bound;
    if(candidates!=1||!candidate)return 0;
    const auto selected=buffers.ownership_tracker->Binding(candidate->capture_token);
    if(selected.state==ownership::OwnershipState::Conflict&&
       !buffers.ownership_tracker->ReconsiderAmbiguousSuccessor(candidate->capture_token))return 0;
    if(!buffers.ownership_tracker->BindCapture(candidate->capture_token,
        media.playback_instance,resolved_uri,generation,observed))return 0;
    candidate->listen_generation=generation;
    return buffers.ownership_tracker->Binding(candidate->capture_token).playback_token;
}
static void ReportNativeDecision(Capture& capture,const Media& media,uint64_t generation,
                                 const ownership::DecoderOwnershipTracker& tracker,const char* reason,
                                 bool candidate=false) noexcept {
    if(candidate&&LoggingEnabled()&&capture.mp3&&capture.finished&&
       generation>=capture.native_notice.generation&&ValidSpotifyMediaUri(media.spotify_uri)) {
        auto& notice=capture.native_notice;
        notice.generation=generation;notice.duration=media.duration;notice.reason=reason;
        std::memcpy(notice.uri.data(),media.spotify_uri.c_str(),media.spotify_uri.size()+1);
    }
    if(!DebugLoggingEnabled()&&!stream_dump::Enabled())return;
    try {
        auto& prior=capture.native_decisions[generation];
        if(prior&&std::strcmp(prior,reason)==0)return;
        prior=reason;
        const auto binding=tracker.Binding(capture.capture_token);
        const auto duration=DeclaredCaptureDuration(capture);
        char line[720];snprintf(line,sizeof(line),
            "native_match capture=%llu epoch=%u metadata=%llu decision=%s owner=%llu ownership_state=%u ownership_reason=%s born_ms=%.3f identity_closed_ms=%.3f source_duration_ms=%.6f metadata_duration_ms=%.6f duration_tolerance_ms=%u",
            static_cast<unsigned long long>(capture.capture_token),capture.capture_epoch,
            static_cast<unsigned long long>(generation),reason,static_cast<unsigned long long>(binding.owner_token),
            unsigned(binding.state),ownership::OwnershipReasonName(binding.reason),capture.born*1000,
            capture.identity_closed_at*1000,duration*1000,media.duration*1000,GetSettings().matcher_duration_ms);
        DecisionLog(line);
    } catch(...) {DecisionLog("native_match coverage=omitted reason=diagnostic-allocation-failed");}
}
static uint64_t BindDirectReadyCapture(
    CaptureBuffers& buffers,const Media& media,uint64_t generation,double observed,
    const std::array<playback_identity::Match,playback_identity::kObservationCapacity>& matches,
    size_t match_count) {
    if(!buffers.ownership_tracker||!generation||media.playback_instance.empty())return 0;
    if(media.spotify_uri.rfind("spotify:episode:",0)!=0&&
       media.spotify_uri.rfind("spotify:track:",0)!=0)return 0;
    if(!match_count&&!DebugLoggingEnabled()&&!stream_dump::Enabled())return 0;
    const auto expected_playback=buffers.ownership_tracker->PlaybackToken(media.playback_instance);
    const auto* record=buffers.history.Find(generation);
    Capture* candidate=nullptr;bool multiple=false;
    const auto inspect=[&](Capture& capture) {
        const auto report=[&](const char* reason) {
            // Traversing historical metadata is not itself evidence that it
            // belongs to this capture. Store one relevant native observation.
            const bool relevant=LoggingEnabled()&&capture.mp3&&capture.finished&&capture.decoder_owner&&
                record&&record->started&&std::any_of(matches.begin(),matches.begin()+match_count,[&](const auto& match) {
                    return match.metadata_generation==generation&&match.role==playback_identity::SnapshotRole::PlayerPlaybackId&&
                        match.decoder==capture.decoder_owner&&match.epoch==capture.capture_epoch&&match.observed_at>0&&
                        match.ObservedDuring(capture.born,capture.identity_closed_at);
                });
            ReportNativeDecision(capture,media,generation,*buffers.ownership_tracker,reason,relevant);
        };
        if(capture.ambiguous){report("reader-marked-ambiguous");return;}
        const bool complete_mp3=capture.mp3_source_staged&&capture.mp3_info.DeclaredComplete()&&
            std::fabs(capture.Duration()-media.duration)<=mp3_duration_tolerance;
        const bool mp3_rewind=complete_mp3&&!capture.mp3_ready_boundary_at&&capture.mp3_rewind_predecessor&&record&&
            record->rewind_after>=0&&capture.born>=record->rewind_after&&capture.born<=record->metadata.finish&&
            (!record->rewind_left_start||capture.born<=record->rewind_left_start);
        playback_identity::Instance expected{};
        const bool mp3_ready_boundary=complete_mp3&&capture.mp3_ready_boundary_at&&
            playback_identity::ParseInstance(media.playback_instance,expected)&&expected.bytes==capture.mp3_ready_playback_id;
        if(capture.mp3_source_staged&&!mp3_rewind&&!mp3_ready_boundary){report("source-staged");return;}
        if(!capture.capture_token||!capture.decoder_owner){report("decoder-owner-unavailable");return;}
        if(!match_count){report("no-native-id-match-for-metadata");return;}
        bool exact=false,inherited=false;
        inherited=std::find(capture.inherited_native_generations.begin(),
            capture.inherited_native_generations.end(),generation)!=capture.inherited_native_generations.end();
        for(size_t index=0;index<match_count;++index)
            if(matches[index].metadata_generation==generation&&
               matches[index].role==playback_identity::SnapshotRole::PlayerPlaybackId&&
               matches[index].decoder==capture.decoder_owner) {
                const auto& match=matches[index];
                if(match.ObservedDuring(capture.born,capture.identity_closed_at)&&
                   (!mp3_ready_boundary||(match.epoch==capture.capture_epoch&&match.observed_at>=capture.mp3_ready_boundary_at)))exact=true;
                if(!inherited&&match.observed_at>0&&match.observed_at<capture.born) {
                    // A first native snapshot can precede the first bytes of a
                    // cold stream. Only an existing metadata/source lifecycle
                    // makes this an inherited ID rather than ordinary UI lag.
                    inherited=record&&record->metadata.start<capture.born;
                    const auto older_source=[&](const Capture& other) {
                        if(&other==&capture||other.decoder_owner!=capture.decoder_owner||
                           other.capture_epoch!=capture.capture_epoch||other.born>=capture.born)return;
                        const auto end=other.finished>0?other.finished:other.identity_closed_at;
                        if(match.observed_at>=other.born&&end>0&&match.observed_at<=end)inherited=true;
                    };
                    buffers.ForEachCapture(older_source);
                    if(inherited)capture.inherited_native_generations.push_back(generation);
                }
            }
        if(!exact){report("no-native-id-in-capture-lifetime");return;}
        if(mp3_rewind||mp3_ready_boundary) {
            if(CachedFinalValidation(capture)!=FinalCaptureValidation::Valid){report("invalid-staged-mp3-source");return;}
        } else if(inherited) {
            // Refreshing unchanged provider bytes is not a new source identity.
            // Same-ID restarts can bind once their full codec coverage and
            // duration corroborate the metadata; a genuinely changed ID need
            // not wait for stream completion.
            if(!capture.CompleteCoverage()){report("inherited-id-awaiting-complete-coverage");return;}
            const auto duration=DeclaredCaptureDuration(capture);
            if(duration<=0){report("inherited-id-duration-unknown");return;}
            if(DurationMismatch(duration,media.duration,GetSettings().matcher_duration_ms))
                {report("inherited-id-duration-mismatch");return;}
        }
        const auto binding=buffers.ownership_tracker->Binding(capture.capture_token);
        if(binding.state==ownership::OwnershipState::Bound) {
            if((!expected_playback||binding.playback_token==expected_playback)&&
               (!binding.listen_generation||binding.listen_generation==generation))
                {candidate=&capture;}
            else report("bound-to-other-metadata");
            return;
        }
        const bool completed_source=capture.lossless&&capture.flac_source.complete;
        if(binding.state!=ownership::OwnershipState::AwaitingPlaybackInstance&&
           !(binding.state==ownership::OwnershipState::AwaitingOutput&&completed_source)&&
           !(binding.state==ownership::OwnershipState::Conflict&&
             binding.reason==ownership::OwnershipReason::AmbiguousSuccessor))
            {report("ownership-excluded");return;}
        if(candidate&&candidate!=&capture)multiple=true;
        else candidate=&capture;
    };
    buffers.ForEachCapture(inspect);
    if(!candidate||multiple) {
        if(multiple)ReportNativeDecision(*candidate,media,generation,*buffers.ownership_tracker,
            "multiple-native-candidates",record&&record->started);
        return 0;
    }
    const bool already_bound=candidate->exact_identity&&candidate->listen_generation==generation;
    const auto rewind_predecessor=candidate->mp3_source_staged&&!candidate->mp3_ready_boundary_at?candidate->mp3_rewind_predecessor:0;
    const char* rejection_reason=nullptr;
    if(!buffers.ownership_tracker->BindCaptureExact(candidate->capture_token,
        media.playback_instance,media.spotify_uri,generation,observed,
        (candidate->lossless&&candidate->flac_source.complete)||rewind_predecessor,&rejection_reason,rewind_predecessor)) {
        ReportNativeDecision(*candidate,media,generation,*buffers.ownership_tracker,
            rejection_reason?rejection_reason:"exact-bind-rejected",record&&record->started);return 0;
    }
    candidate->listen_generation=generation;
    candidate->exact_identity=true;
    if(rewind_predecessor||candidate->mp3_ready_boundary_at)candidate->mp3_source_staged=false;
    ReportNativeDecision(*candidate,media,generation,*buffers.ownership_tracker,"bound-native-id",record&&record->started);
    const auto binding=buffers.ownership_tracker->Binding(candidate->capture_token);
    if(!already_bound&&(DebugLoggingEnabled()||stream_dump::Enabled())) {
        char line[220];snprintf(line,sizeof(line),
            "identity-bridge event=bound capture=%llu playback=%llu listen_generation=%llu",
            static_cast<unsigned long long>(candidate->capture_token),
            static_cast<unsigned long long>(binding.playback_token),
            static_cast<unsigned long long>(generation));
        DecisionLog(line);
    }
    return binding.playback_token;
}
static void CarryBoundReadyIdentity(Media& media,const Media& current,
                                    bool successor_transition_pending) {
    if(successor_transition_pending||media.source!=MediaSource::Windows||
       current.source!=MediaSource::Windows||!media.spotify_uri.empty()||
       current.spotify_uri.empty()||media.duration<=0||current.duration<=0||
       std::fabs(media.duration-current.duration)>1.0||
       media.position<current.position-1.5)return;
    media.spotify_uri=current.spotify_uri;
}
static void RememberBoundCaptureIdentity(CaptureBuffers& buffers,const Media& media,
                                         uint64_t generation,uint64_t playback_token) {
    if(!buffers.ownership_tracker||!generation||!playback_token)return;
    const auto remember=[&](Capture& capture) {
        if(!capture.capture_token)return;
        const auto binding=buffers.ownership_tracker->Binding(capture.capture_token);
        if(binding.state==ownership::OwnershipState::Bound&&
           binding.listen_generation==generation&&binding.playback_token==playback_token) {
            if(capture.bound_identity.empty()||!capture.association||
               capture.association->media.artist!=media.artist||capture.association->media.title!=media.title)
                capture.bound_identity=Utf8(media.artist)+" - "+Utf8(media.title);
            if(capture.mp3&&capture.mp3_bound_duration!=media.duration) {
                capture.mp3_bound_duration=media.duration;capture.final_validation=-1;capture.mp3_end_checked_bytes=0;
            }
            if(const auto* record=buffers.history.Find(generation)) {
                capture.association=record->metadata;
                buffers.history.MarkAssigned(generation,capture.Encoding(),playback_token);
                if(record->started)capture.retention_start=record->start_number;
            }
        }
    };
    buffers.ForEachCapture(remember);
}
static void BeginCaptureOwnership(Capture& capture,CaptureBuffers& buffers,
                                  ownership::DecoderCodec codec,uintptr_t context,
                                  uint32_t stream,double time,unsigned epoch,uint64_t sequence=0,
                                  uint64_t input_generation=0) {
    buffers.ForEachCapture([&](Capture& other) {
        if(other.mp3_timing==1&&other.capture_context==context&&other.capture_epoch==epoch)
            RejectPcmConversion(other,"decoder-lifetime-replaced");
    });
    capture.pcm_encoder.reset();capture.pcm_mode=Mp3Conversion::Off;
    capture.pcm_rejected=false;capture.pcm_callback_complete=false;capture.transcoded=false;
    capture.pcm_begin_sequence=sequence;capture.pcm_end_sequence=0;
    capture.pcm_generation=input_generation;capture.pcm_confirmed_generation=0;capture.pcm_last=0;
    if((codec==ownership::DecoderCodec::Flac||codec==ownership::DecoderCodec::Ogg)&&
       Mp3ConversionMode()!=Mp3Conversion::Off) {
        const auto preferences=GetSettings();
        if(preferences.mp3_enabled&&preferences.capture_epoch==epoch) {
            capture.pcm_mode=preferences.mp3_conversion;
            capture.pcm_settings=Mp3SettingsFor(capture.pcm_mode,preferences.mp3_encoder);
            capture.mp3_timing=preferences.mp3_timing;
            capture.pcm_native_flac=codec==ownership::DecoderCodec::Flac;
        }
    }
    capture.capture_context=context;
    capture.stream_counter.Begin(RecordKind::Stream);
    capture.association.reset();capture.exact_identity=false;capture.fallback_ambiguous=false;
    capture.inherited_native_generations.clear();
    capture.listen_generation=0;capture.mp3_bound_duration=0;capture.mp3_source_closed=false;
    capture.matcher_reports.clear();capture.native_decisions.clear();capture.bound_identity.clear();capture.retention_reason.clear();
    capture.native_notice={};capture.queue_wait_reported=capture.pending_notice_reported=false;
    capture.retention_start=std::max(uint64_t(1),buffers.history.Starts());
    GetSystemTime(&capture.started_utc);
    capture.capture_epoch=epoch;
    // Compressed input and decoded output arrive with the same decoder object.
    uintptr_t owner=0;
    if(decoded_sink_target)ownership::NormalizeDecoderOwner(context,0,owner);
    capture.decoder_owner=owner;
    capture.identity_closed_at=0;
    if(owner) {
        for(const auto& record:buffers.history.Records()) {
            std::array<playback_identity::Match,playback_identity::kObservationCapacity> matches{};
            AcquireSRWLockShared(&playback_identity_lock);
            const auto count=playback_identity_bridge.QueryMatches(record.metadata.media.playback_instance,
                record.metadata.generation,epoch,matches.data(),matches.size());
            ReleaseSRWLockShared(&playback_identity_lock);
            for(size_t index=0;index<count;++index)if(matches[index].decoder==owner&&
                matches[index].role==playback_identity::SnapshotRole::PlayerPlaybackId&&
                matches[index].observed_at>0&&matches[index].observed_at<time) {
                capture.inherited_native_generations.push_back(record.metadata.generation);break;
            }
        }
        const auto close_window=[&](Capture& other) {
            if(&other==&capture||other.decoder_owner!=owner||other.capture_epoch!=epoch)return;
            if(other.born<=time) {
                if(!other.identity_closed_at||time<other.identity_closed_at)other.identity_closed_at=time;
            } else if(!capture.identity_closed_at||other.born<capture.identity_closed_at)
                capture.identity_closed_at=other.born;
        };
        buffers.ForEachCapture(close_window);
    }
    auto refresh_floor=playback_identity_refresh_floor.load(std::memory_order_relaxed);
    while(refresh_floor<time&&!playback_identity_refresh_floor.compare_exchange_weak(
              refresh_floor,time,std::memory_order_release,std::memory_order_relaxed)) {}
    if(buffers.ownership_tracker) {
        capture.capture_token=buffers.ownership_tracker->BeginCapture(codec,owner,stream,time,epoch,sequence);
        if(DebugLoggingEnabled()||stream_dump::Enabled()) {
            const auto binding=buffers.ownership_tracker->Binding(capture.capture_token);
            const char* name=codec==ownership::DecoderCodec::Flac?"flac":
                codec==ownership::DecoderCodec::Ogg?"ogg":codec==ownership::DecoderCodec::Aac?"aac":"mp3";
            char line[420];snprintf(line,sizeof(line),
                "ownership event=capture-begin capture=%llu owner=%llu codec=%s stream=%u epoch=%u state=%u reason=%s mono_ms=%.3f producer_sequence=%llu",
                static_cast<unsigned long long>(binding.capture_token),
                static_cast<unsigned long long>(binding.owner_token),name,stream,epoch,unsigned(binding.state),
                ownership::OwnershipReasonName(binding.reason),time*1000,static_cast<unsigned long long>(sequence));
            DecisionLog(line);
        }
    }
}
static void CompleteCaptureOwnership(Capture& capture,CaptureBuffers& buffers,double time,
                                     uint64_t sequence=0) {
    capture.pcm_end_sequence=sequence;
    TraceCaptureDisposition(capture,"reader-boundary","decoder-lifetime-closed");
    if(buffers.ownership_tracker&&capture.capture_token) {
        buffers.ownership_tracker->CompleteCapture(capture.capture_token,time,sequence);
        if(DebugLoggingEnabled()||stream_dump::Enabled()) {
            const auto binding=buffers.ownership_tracker->Binding(capture.capture_token);
            char line[280];snprintf(line,sizeof(line),
                "ownership event=capture-complete capture=%llu owner=%llu state=%u reason=%s bytes=%llu mono=%.3f",
                static_cast<unsigned long long>(binding.capture_token),
                static_cast<unsigned long long>(binding.owner_token),unsigned(binding.state),
                ownership::OwnershipReasonName(binding.reason),
                static_cast<unsigned long long>(capture.bytes),time);
            DecisionLog(line);
        }
    }
}
static void LogOwnershipBindings(CaptureBuffers& buffers) {
    if((!DebugLoggingEnabled()&&!stream_dump::Enabled())||!buffers.ownership_tracker)return;
    const auto observe=[&](Capture& capture) {
        if(!capture.capture_token)return;
        const auto binding=buffers.ownership_tracker->Binding(capture.capture_token);
        if(capture.reported_ownership_state==unsigned(binding.state)&&
           capture.reported_ownership_reason==unsigned(binding.reason)&&
           capture.reported_playback_token==binding.playback_token&&
           capture.reported_generation==binding.listen_generation)return;
        capture.reported_ownership_state=unsigned(binding.state);
        capture.reported_ownership_reason=unsigned(binding.reason);
        capture.reported_playback_token=binding.playback_token;
        capture.reported_generation=binding.listen_generation;
        char line[300];snprintf(line,sizeof(line),
            "ownership event=binding capture=%llu owner=%llu instance=%llu listen_generation=%llu state=%u reason=%s",
            static_cast<unsigned long long>(binding.capture_token),
            static_cast<unsigned long long>(binding.owner_token),
            static_cast<unsigned long long>(binding.playback_token),
            static_cast<unsigned long long>(binding.listen_generation),unsigned(binding.state),
            ownership::OwnershipReasonName(binding.reason));
        DecisionLog(line);
        if(binding.reason==ownership::OwnershipReason::AmbiguousDecoderLifetime)
            if(const auto* evidence=buffers.ownership_tracker->ConflictEvidence(capture.capture_token)) {
                char detail[420];snprintf(detail,sizeof(detail),
                    "ownership_conflict capture=%llu epoch=%u owner=%llu reason=ambiguous-decoder-lifetime candidates=%u callback_sequence=%llu callback_first_ms=%.3f callback_last_ms=%.3f produced_floats=%llu consumed_bytes=%llu",
                    static_cast<unsigned long long>(capture.capture_token),capture.capture_epoch,
                    static_cast<unsigned long long>(binding.owner_token),evidence->count,
                    static_cast<unsigned long long>(evidence->activity.sequence),evidence->activity.first*1000,
                    evidence->activity.last*1000,static_cast<unsigned long long>(evidence->activity.produced_floats),
                    static_cast<unsigned long long>(evidence->activity.consumed_bytes));DecisionLog(detail);
                for(unsigned i=0;i<evidence->count;++i) {
                    snprintf(detail,sizeof(detail),"ownership_competitor capture=%llu epoch=%u competitor=%llu",
                        static_cast<unsigned long long>(capture.capture_token),capture.capture_epoch,
                        static_cast<unsigned long long>(evidence->captures[i]));DecisionLog(detail);
                }
            }
    };
    buffers.ForEachCapture(observe);
}
// Reuse the capture's proven ownership and already parsed codec headers. The
// independent timing tracker remains a fallback when downloads are disabled.
static PlaybackQualitySnapshot BoundPlaybackQuality(const CaptureBuffers& buffers,
    const Media& media,uint64_t generation,PlaybackQualitySnapshot fallback) {
    if(!buffers.ownership_tracker||!generation||media.playback_instance.empty()||
       fallback.identity!=PlaybackIdentity(media.PlaybackKey()))return fallback;
    const auto playback=buffers.ownership_tracker->PlaybackToken(media.playback_instance);
    const auto bound=[&](const Quality& encoding,bool exact_playback) {
        auto result=WithPlaybackEncoding(fallback,encoding);
        result.decoder_bound=true;
        if(exact_playback)result.SetPlaybackInstance(media.playback_instance);
        return result;
    };
    const Capture* selected=nullptr;bool ambiguous=false;
    const auto inspect=[&](const Capture& capture) {
        if(capture.ambiguous||capture.mp3_source_staged||capture.mp3_pending_generation||
           !capture.capture_token)return;
        const auto binding=buffers.ownership_tracker->Binding(capture.capture_token);
        if(binding.state!=ownership::OwnershipState::Bound||binding.listen_generation!=generation||
           !playback||binding.playback_token!=playback)return;
        const auto encoding=capture.Encoding();
        if(!encoding.rate)return;
        if(selected)ambiguous=true;else selected=&capture;
    };
    buffers.ForEachCapture(inspect);
    if(ambiguous) {
        fallback.format=PlaybackFormat::Unknown;fallback.rate=fallback.channels=fallback.bits=0;
        fallback.decoder_bound=false;return fallback;
    }
    if(!selected) {
        if(const auto* known=buffers.history.Find(generation);known&&known->bound_quality.rate&&
           (!known->bound_playback||known->bound_playback==playback))
            return bound(known->bound_quality,known->bound_playback!=0);
        if(buffers.live_quality_generation==generation&&buffers.live_quality.rate) {
            fallback=WithPlaybackEncoding(fallback,buffers.live_quality);
            fallback.decoder_bound=false;fallback.display_only=true;
        }
        return fallback;
    }
    return bound(selected->Encoding(),true);
}
static void ObserveCodecQuality(const Slot& s,PlaybackQualityTracker& quality) {
    switch(s.kind) {
        case AudioEventKind::OggPage: quality.Ogg(s.context,s.bytes,s.length,s.time); break;
        case AudioEventKind::FlacBegin: quality.FlacBegin(s.context,s.time); break;
        case AudioEventKind::FlacBytes: quality.FlacBytes(s.context,s.bytes,s.length,size_t(s.input_length)); break;
#ifndef NDEBUG
        case AudioEventKind::FlacFrame: quality.FlacFrame(s.context,s.bytes,s.length); break;
        case AudioEventKind::FlacError: quality.FlacEnd(s.context,true); break;
        case AudioEventKind::FlacEnd: quality.FlacEnd(s.context,false); break;
#endif
        default:break;
    }
}
#ifndef NDEBUG
static const char* ErrorOrigin(FlacErrorSource source) {
    switch(source) {
        case FlacErrorSource::ReadCallback:return "native-read-return";
        case FlacErrorSource::FrameCallback:return "native-frame-return";
        case FlacErrorSource::DecoderCallback:return "native-error-callback";
        default:return "unknown";
    }
}
#endif
static void LogCaptureContext(const Slot& s,const Capture* capture,const char* origin,const char* extra="") {
    if(!DebugLoggingEnabled()&&!stream_dump::Enabled())return;
    char line[760];snprintf(line,sizeof(line),
        "FLAC observation origin=%s capture=%llu mono=%.3f epoch=%u code=%u requested=%llu returned=%llu age=%.3f queue_lag_ms=%.1f metadata=%d frames=%u covered=%llu total=%llu bytes=%llu dropped=%ld%s",
        origin,static_cast<unsigned long long>(capture?capture->capture_token:0),s.time,s.epoch,s.format,
        static_cast<unsigned long long>(s.requested),static_cast<unsigned long long>(s.returned),
        capture?s.time-capture->born:0,std::max(0.0,Now()-s.time)*1000,capture&&capture->metadata,
        capture?capture->coverage.frames:0,static_cast<unsigned long long>(capture?capture->coverage.samples:0),
        static_cast<unsigned long long>(capture?capture->flac.total_samples:0),static_cast<unsigned long long>(capture?capture->bytes:0),dropped,extra);
    DecisionLog(line);
}
#ifndef NDEBUG
static bool RestartFlacCaptureAtSampleZero(Capture& capture,const Slot& slot,
                                           CaptureBuffers& buffers) {
    if(!capture.metadata||!capture.flac_audio_offset||
       capture.flac_audio_offset>=capture.data.size())return false;
    size_t offset=0;
    const Quality quality{Codec::Flac,capture.flac.rate,capture.flac.channels,
                          capture.flac.bits,0};
    if(!FindValidatedFlacFrame(capture.data,quality,capture.flac.max_block,
                               0,0,capture.flac_audio_offset+1,offset)||
       !capture.data.RetainPrefixAndSuffix(capture.flac_audio_offset,offset))return false;
    if(buffers.ownership_tracker&&capture.capture_token)
        buffers.ownership_tracker->AbortCapture(
            capture.capture_token,ownership::CaptureAbortReason::Reinitialized);
    capture.bytes=capture.data.size();
    capture.coverage={};capture.flac_source={};capture.reported_flac_coverage_reason=nullptr;
    capture.reported_flac_source_reason=nullptr;capture.flac_input_bytes=capture.data.size();
    capture.born=slot.time;capture.finished=0;
    capture.ambiguous=false;capture.final_validation=-1;
    capture.bound_identity.clear();
    capture.capture_token=0;capture.decoder_owner=0;
    BeginCaptureOwnership(capture,buffers,ownership::DecoderCodec::Flac,
                          slot.context,0,slot.time,slot.epoch,slot.sequence,slot.input_generation);
    if(DebugLoggingEnabled())Log(LogKind::Diagnostic,
        "FLAC sample-zero restart began a fresh compressed capture");
    return true;
}
#endif
static void TraceFlacSource(Capture& capture,bool terminal=false) {
    const auto& reader=capture.flac_source;
    const char* reason=reader.reason;
    if(!terminal&&(!std::strncmp(reason,"waiting",7)||
       (capture.reported_flac_source_reason&&!std::strcmp(capture.reported_flac_source_reason,reason))))return;
    capture.reported_flac_source_reason=reason;
    char line[600];snprintf(line,sizeof(line),
        "FLAC reader capture=%llu reason=%s terminal=%d input_bytes=%llu retained_bytes=%zu offset=%zu samples=%llu expected_samples=%llu incoming_sample_known=%d incoming_sample=%llu frames=%llu duplicate_frames=%llu duplicate_bytes=%llu interrupted_bytes=%llu index_bytes=%zu complete=%d resync_bytes=%llu resync_candidates=%llu",
        static_cast<unsigned long long>(capture.capture_token),reason,terminal,
        static_cast<unsigned long long>(capture.flac_input_bytes),capture.data.size(),reader.next_offset,
        static_cast<unsigned long long>(reader.samples),static_cast<unsigned long long>(capture.flac.total_samples),
        reader.incoming_sample_known,static_cast<unsigned long long>(reader.incoming_sample),
        static_cast<unsigned long long>(reader.frames),static_cast<unsigned long long>(reader.duplicate_frames),
        static_cast<unsigned long long>(reader.duplicate_bytes),static_cast<unsigned long long>(reader.interrupted_bytes),
        reader.MemoryUsage(),reader.complete,
        static_cast<unsigned long long>(reader.resync_bytes_examined),
        static_cast<unsigned long long>(reader.resync_candidate_parses));
    DecisionLog(line);
}
static void ScanFlacCapture(Capture& capture,CaptureBuffers& buffers) {
    capture.flac_source.Scan(capture.data,capture.flac,capture.flac_audio_offset,buffers.AvailableBytes());
    capture.bytes=capture.data.size();
    if(capture.flac_source.complete&&
       (capture.flac_source.duplicate_frames||capture.flac_source.interrupted_bytes)) {
        // A repaired source earns no ownership/completion proof until a fresh
        // strict parse validates the canonical bytes independently of recovery.
        capture.final_validation=-1;
        if(CachedFinalValidation(capture)!=FinalCaptureValidation::Valid) {
            capture.flac_source.complete=false;
            capture.flac_source.reason="normalized_source_validation_failed";
        }
    }
    TraceFlacSource(capture);
}
static void ProcessFlacCapture(const Slot& s,CaptureBuffers& buffers) {
    if(stream_dump::Enabled()) {
        const char* name=s.kind==AudioEventKind::FlacBegin?"flac_begin":
            s.kind==AudioEventKind::FlacBytes?"flac_bytes":
#ifndef NDEBUG
            s.kind==AudioEventKind::FlacFrame?"flac_frame":
            s.kind==AudioEventKind::FlacEnd?"flac_end":s.kind==AudioEventKind::FlacError?"flac_error":
#endif
            nullptr;
        if(name)stream_dump::CaptureEvent(s.context,s.epoch,s.sequence,name,s.bytes,s.length,s.time,
            s.format,unsigned(s.error_source),s.requested,s.returned,s.input_length);
    }
    auto& active=buffers.active;
    const auto found=active.find(s.context);
#ifndef NDEBUG
    if(s.kind==AudioEventKind::FlacError && (found==active.end()||!found->second->lossless))
        LogCaptureContext(s,nullptr,ErrorOrigin(s.error_source));
#endif
    if(s.kind==AudioEventKind::FlacBegin) {
        if(found!=active.end()) {
            buffers.RecordLostActive(found->second.get(),ownership::CaptureAbortReason::Reinitialized);
            LogCaptureContext(s,found->second.get(),"context-reinitialized");
        }
        auto c=std::make_unique<Capture>(); c->lossless=true; c->born=s.time;
        BeginCaptureOwnership(*c,buffers,ownership::DecoderCodec::Flac,s.context,0,s.time,s.epoch,s.sequence,s.input_generation);
        active[s.context]=std::move(c);return;
    }
    if(found==active.end() || !found->second->lossless) return;
    Capture& c=*found->second;
#ifndef NDEBUG
    if(s.kind==AudioEventKind::FlacError) {
        LogCaptureContext(s,&c,ErrorOrigin(s.error_source));
        buffers.DiscardActive(active,found,ownership::CaptureAbortReason::DecoderError);
        Log(LogKind::Failure,"FLAC decoder error; stream discarded");return;
    }
#endif
    if(s.kind==AudioEventKind::FlacBytes) {
        if(!buffers.Append(c,s)) {
            buffers.DiscardActive(active,found,ownership::CaptureAbortReason::MemoryLimit);
            Log(LogKind::Failure,"FLAC capture memory limit; stream discarded");return;
        }
        c.flac_input_bytes+=s.length;
        if(!c.metadata) {
            size_t audio=0; auto parsed=ParseFlacMetadata(c.data,c.flac,audio);
            if(parsed==FlacParse::Invalid) {
                buffers.DiscardActive(active,found);
                Log(LogKind::Failure,"FLAC metadata invalid; stream discarded");return;
            }
            if(parsed!=FlacParse::Valid)return;
            c.metadata=true;c.flac_audio_offset=audio; char line[180]; snprintf(line,sizeof(line),"FLAC STREAMINFO rate=%u channels=%u bits=%u total=%llu metadata_bytes=%zu",c.flac.rate,c.flac.channels,c.flac.bits,static_cast<unsigned long long>(c.flac.total_samples),audio); Log(LogKind::Diagnostic,line);
        }
        ScanFlacCapture(c,buffers);
    }
#ifndef NDEBUG
    else if(s.kind==AudioEventKind::FlacFrame) {
        uint32_t frame[6]; uint64_t number; memcpy(frame,s.bytes,24); memcpy(&number,s.bytes+24,8);
        if(frame[5]==0) number=uint32_t(number);
        const char* reason="metadata-not-ready";
        bool accepted=c.metadata&&c.coverage.Frame(
            c.flac,frame[0],frame[1],frame[2],frame[4],frame[5],number,&reason);
        if(!accepted&&c.metadata&&reason&&!std::strcmp(reason,"sample-position")&&
           number==0&&c.coverage.samples&&RestartFlacCaptureAtSampleZero(c,s,buffers)) {
            ScanFlacCapture(c,buffers);
            accepted=c.coverage.Frame(
                c.flac,frame[0],frame[1],frame[2],frame[4],frame[5],number,&reason);
        }
        if(!accepted&&(!c.reported_flac_coverage_reason||std::strcmp(c.reported_flac_coverage_reason,reason)!=0)) {
            c.reported_flac_coverage_reason=reason;
            if(DebugLoggingEnabled()||stream_dump::Enabled()) {
                char line[400];snprintf(line,sizeof(line),
                    " reason=%s native_frame_result=0 expected_rate=%u got_rate=%u expected_channels=%u got_channels=%u expected_bits=%u got_bits=%u block=%u min_block=%u max_block=%u number_type=%u number=%llu expected_sample=%llu",
                    reason,c.flac.rate,frame[1],c.flac.channels,frame[2],c.flac.bits,frame[4],
                    frame[0],c.flac.min_block,c.flac.max_block,frame[5],static_cast<unsigned long long>(number),
                    static_cast<unsigned long long>(c.coverage.samples));
                LogCaptureContext(s,&c,"capture-coverage-guard",line);
            }
            // Playback callbacks may be skipped, repeated, or arrive late.
            // They describe playback, not completeness of the compressed source.
            TraceCaptureDisposition(c,"retained","decoded-coverage-disagrees-with-source");
        }
    } else if(s.kind!=AudioEventKind::FlacEnd)return;
#else
    else return;
#endif
    if(!c.flac_source.complete) {
#ifndef NDEBUG
        if(s.kind==AudioEventKind::FlacEnd) {
            TraceFlacSource(c,true);
            LogCaptureContext(s,&c,"end-before-compressed-coverage");
            buffers.RetainUnresolved(active,found,s.time,"FLAC end before complete compressed coverage");
        }
#endif
        return;
    }
    c.finished=s.time;
    CompleteCaptureOwnership(c,buffers,s.time,s.sequence);
    char line[240]; snprintf(line,sizeof(line),"FLAC COMPLETE capture=%llu compressed_frames=%llu samples=%llu bytes=%llu duration=%.6f decoded_samples=%llu",
        static_cast<unsigned long long>(c.capture_token),static_cast<unsigned long long>(c.flac_source.frames),
        static_cast<unsigned long long>(c.flac_source.samples),static_cast<unsigned long long>(c.bytes),c.Duration(),
        static_cast<unsigned long long>(c.coverage.samples));DecisionLog(line);
    buffers.MoveToReady(active,found);
}
static void LogOggRejection(const Slot& slot,const Capture* capture,const Stream* previous,
                            const Page* page,OggRejection reason) {
    if(!DebugLoggingEnabled()&&!stream_dump::Enabled())return;
    const Stream empty{};const auto& stream=previous?*previous:empty;
    char line[640];snprintf(line,sizeof(line),
        "Ogg observation reason=%s capture=%llu epoch=%u capture_known=%d page_known=%d expected_serial=%u actual_serial=%u expected_seq=%u actual_seq=%u previous_granule=%lld incoming_granule=%lld flags=%u rate=%u channels=%u pages=%u bytes=%llu capture_age_ms=%.1f dropped_total=%ld",
        OggRejectionName(reason),static_cast<unsigned long long>(capture?capture->capture_token:0),slot.epoch,capture!=nullptr,page!=nullptr,
        stream.serial,page?page->serial:0,stream.next,page?page->sequence:0,
        static_cast<long long>(stream.samples),static_cast<long long>(page?page->granule:-1),
        page?unsigned(page->flags):0,stream.rate,unsigned(stream.channels),stream.pages,
        static_cast<unsigned long long>(capture?capture->bytes:0),capture?(slot.time-capture->born)*1000:0,dropped);
    DecisionLog(line);
}
static void ProcessOggCapture(const Slot& s,CaptureBuffers& buffers) {
    auto& active=buffers.ogg_active;auto& ready=buffers.ready;
    Page page; if(!ParsePage(s.bytes,s.length,page)) {
        uint32_t serial=0,sequence=0;
        if(ParsePageIdentity(s.bytes,s.length,serial,sequence)) {
            const auto damaged=active.find({s.context,serial});
            if(damaged!=active.end())buffers.RetainUnresolved(active,damaged,s.time,"invalid Ogg page CRC or header");
        } else for(auto it=active.begin();it!=active.end();) {
            if(it->first.context==s.context)it=buffers.RetainUnresolved(active,it,s.time,"unclassified invalid Ogg page");
            else ++it;
        }
        LogOggRejection(s,nullptr,nullptr,nullptr,OggRejection::InvalidPage);
        Log(LogKind::Failure,"invalid Ogg page rejected"); return;
    }
    const CaptureBuffers::OggKey key{s.context,page.serial};
    if(page.vorbis_start) {
        size_t streams=0;for(const auto& item:active)streams+=item.first.context==s.context;
        if(active.find(key)==active.end()&&streams>=16) {
            LogOggRejection(s,nullptr,nullptr,&page,OggRejection::Inactive);
            Log(LogKind::Failure,"Ogg logical stream limit reached; new stream ignored");return;
        }
        const auto previous=active.find(key);
        if(previous!=active.end()) {
            // Close the decoder generation, retaining its logical stream so
            // uniquely sequenced late pages can still finish the old recording.
            CompleteCaptureOwnership(*previous->second,buffers,s.time,s.sequence);
            buffers.MoveToReady(active,previous);
        }
        auto c=std::make_unique<Capture>(); c->born=s.time;
        BeginCaptureOwnership(*c,buffers,ownership::DecoderCodec::Ogg,s.context,page.serial,s.time,s.epoch,s.sequence,s.input_generation);
        active[key]=std::move(c);
        char line[160]; snprintf(line,sizeof(line),"BOS ctx=%llx seq=%u serial=%u rate=%u channels=%u",
            static_cast<unsigned long long>(s.context),page.sequence,page.serial,page.rate,page.channels); Log(LogKind::Diagnostic,line);
    }
    auto found=active.find(key);
    Capture* selected=found==active.end()?nullptr:found->second.get();bool retained=false;
    if(!page.vorbis_start)for(auto& prior:ready) {
        if(prior->mp3||prior->aac||prior->lossless||!prior->stream.active||
           prior->capture_context!=s.context||prior->stream.serial!=page.serial||
           prior->stream.next!=page.sequence)continue;
        if(selected&&selected->stream.next==page.sequence) {
            TraceCaptureDisposition(*selected,"retained-unresolved","ogg-page-fits-two-logical-streams");
            TraceCaptureDisposition(*prior,"retained-unresolved","ogg-page-fits-two-logical-streams");
            selected->ambiguous=prior->ambiguous=true;
            Log(LogKind::Diagnostic,"ambiguous Ogg logical-stream page; recordings retained unresolved");return;
        }
        selected=prior.get();retained=true;
    }
    if(!selected) {
        LogOggRejection(s,nullptr,nullptr,&page,OggRejection::Inactive);return;
    }
    Capture& c=*selected;Stream previous;
    const bool diagnostic=DebugLoggingEnabled()||stream_dump::Enabled();if(diagnostic)previous=c.stream;
    Result result=c.stream.Push(s.bytes,s.length);
    if(result==Result::Invalid || result==Result::Ignore) {
        LogOggRejection(s,&c,diagnostic?&previous:nullptr,&page,c.stream.rejection);
        const bool midstream=UnboundOggSequenceGap(c);
        const bool identified=!c.bound_identity.empty();
        char message[180];snprintf(message,sizeof(message),"Ogg stream incomplete: %s; bytes retained for unmatched handling",OggRejectionName(c.stream.rejection));
        if(retained) {c.ambiguous=true;c.stream.active=false;c.finished=s.time;}
        else buffers.RetainUnresolved(active,found,s.time,"Ogg page sequence or integrity failure");
        if(midstream)LogEvent(LogKind::Activity,"ignored",
            "unidentified mid-stream Ogg audio (capture began after the stream start)");
        else if(!identified)Log(LogKind::Failure,message);
        return;
    }
    if(!buffers.Append(c,s)) {
        if(retained) {
            c.ambiguous=true;c.stream.active=false;c.finished=s.time;
            c.retention_reason="RAM limit prevented appending a late Ogg tail";
            Log(LogKind::Warning,"Ogg late tail exceeded RAM limit; existing bytes retained");return;
        }
        buffers.DiscardActive(active,found);
        Log(LogKind::Failure,"capture memory limit reached; track discarded without scratch files"); return;
    }
    c.final_validation=-1;
    if(result==Result::Complete) {
        c.finished=s.time;
        CompleteCaptureOwnership(c,buffers,s.time,s.sequence);
        char line[200]; snprintf(line,sizeof(line),"EOS pages=%u bytes=%llu duration=%.6f capture_seconds=%.3f",
          c.stream.pages,static_cast<unsigned long long>(c.bytes),c.stream.Duration(),c.finished-c.born); Log(LogKind::Diagnostic,line);
        if(!retained)buffers.MoveToReady(active,found);
    }
}
static void ProcessAacCapture(const Slot& s,CaptureBuffers& buffers) {
    auto& active=buffers.active;
    const auto found=active.find(s.context);
    if(s.kind==AudioEventKind::AacBegin) {
        if(found==active.end()&&active.size()>=16){Log(LogKind::Failure,"AAC decoder limit reached; stream ignored");return;}
        auto capture=std::make_unique<Capture>();capture->aac=true;capture->born=s.time;
        if(found!=active.end())buffers.RecordLostActive(found->second.get(),ownership::CaptureAbortReason::Reinitialized);
        BeginCaptureOwnership(*capture,buffers,ownership::DecoderCodec::Aac,s.context,0,s.time,s.epoch,s.sequence,s.input_generation);
        active[s.context]=std::move(capture);return;
    }
    if(found==active.end()||!found->second->aac)return;
    auto& c=*found->second;
    if(!c.spac.MemoryUsage()&&buffers.AvailableBytes()<65536+64) {
        buffers.DiscardActive(active,found);Log(LogKind::Failure,"AAC capture memory limit; stream discarded");return;
    }
    const auto result=c.spac.Push(s.bytes,s.length);
    if(result==AacParse::Invalid||result==AacParse::Unsupported) {
        buffers.DiscardActive(active,found);Log(LogKind::Failure,result==AacParse::Unsupported?
            "unsupported SpAC AAC configuration; stream discarded":"AAC page checksum or frame gap; stream discarded");return;
    }
    if(!buffers.Append(c,s)) {
        buffers.DiscardActive(active,found);Log(LogKind::Failure,"AAC capture memory limit; stream discarded");return;
    }
    if(result==AacParse::Complete) {
        c.finished=s.time;
        CompleteCaptureOwnership(c,buffers,s.time,s.sequence);
        char line[180];snprintf(line,sizeof(line),"AAC COMPLETE source_bytes=%llu rate=%u channels=%u samples=%u priming=%u duration=%.6f",
            static_cast<unsigned long long>(c.bytes),c.spac.info.rate,c.spac.info.channels,c.spac.info.total_samples,c.spac.info.priming,c.Duration());Log(LogKind::Diagnostic,line);
        buffers.MoveToReady(active,found);
    }
}
static bool CompleteMp3Capture(std::map<uintptr_t,std::unique_ptr<Capture>>::iterator found,
                               CaptureBuffers& buffers,double time) {
    auto& active=buffers.active;auto& capture=*found->second;
    if(capture.mp3_pending_generation&&capture.mp3_pending_generation!=capture.mp3_generation)return false;
    Mp3Info info;std::string error;
    if(!InspectMp3Source(capture.data,info,error))return false;
    capture.final_validation=-1;
    capture.mp3_info=info;capture.mp3_source_closed=true;capture.finished=capture.last_input?capture.last_input:time;
    if(capture.finished<=capture.born)capture.finished=time;
    CompleteCaptureOwnership(capture,buffers,capture.finished);
    buffers.MoveToReady(active,found);return true;
}
static void ReconcileMp3Bytes(uintptr_t context,CaptureBuffers& buffers,double time,uint64_t sequence) {
    auto found=buffers.active.find(context);if(found==buffers.active.end()||!found->second->mp3)return;
    auto& old=*found->second;
    size_t cut=old.mp3_cut;
    if(cut==std::numeric_limits<size_t>::max()) {
        if(FindMp3StreamStart(old.data,old.mp3_scan,cut))old.mp3_cut=cut;
        else if(old.mp3_pending_generation&&old.mp3_marker<old.data.size()) {
            // A positively marked new input can recover an incomplete old
            // stream, but an arbitrary interior MPEG frame is not a start.
            const auto at=old.mp3_marker;
            const bool tag=old.data.size()-at>=3&&old.data[at]=='I'&&old.data[at+1]=='D'&&old.data[at+2]=='3';
            Mp3Info prior;
            const bool exact_prior_end=old.mp3_bound_duration>0&&!old.mp3_prior_uncertain&&
                InspectMp3Range(old.data,0,at,prior)&&std::fabs(prior.Duration()-old.mp3_bound_duration)<=.001;
            if(tag||exact_prior_end)old.mp3_cut=cut=at;
        }
    }
    if(cut==std::numeric_limits<size_t>::max())return;
    Mp3Info next_info;if(!InspectMp3Prefix(old.data,cut,next_info))return;
    const auto available=buffers.AvailableBytes();
    auto next=std::make_unique<Capture>();next->mp3=true;next->born=time;next->last_input=time;
    next->capture_context=context;next->capture_epoch=old.capture_epoch;
    next->mp3_generation=old.mp3_pending_generation?old.mp3_pending_generation:old.mp3_generation;
    next->mp3_source_staged=!old.mp3_pending_generation;
    if(!old.data.SplitSuffix(cut,next->data,available))return;
    next->bytes=next->data.size();old.bytes=old.data.size();old.mp3_pending_generation=0;
    const auto epoch=old.capture_epoch;const auto next_generation=next->mp3_generation;
    if(next->mp3_source_staged&&!old.mp3_prior_uncertain&&old.exact_identity&&old.capture_token&&
       old.mp3_scan.complete&&!old.mp3_scan.DeclaredComplete()&&
       old.mp3_bound_duration-old.mp3_scan.Duration()>mp3_duration_tolerance&&
       (next_info.declared_frames||next_info.declared_bytes)) {
        // Keep the short predecessor's claim until its complete replacement
        // and an observed rewind agree.
        next->mp3_rewind_predecessor=old.capture_token;
        next->mp3_scan=next_info;
        buffers.RetainUnresolved(buffers.active,found,time,"MP3 incomplete predecessor at source restart",
            ownership::CaptureAbortReason::Reinitialized);
    } else if(old.mp3_prior_uncertain||!CompleteMp3Capture(found,buffers,time)) {
        buffers.RetainUnresolved(buffers.active,found,time,"MP3 source boundary before complete coverage");
    }
    BeginCaptureOwnership(*next,buffers,ownership::DecoderCodec::Mp3,context,0,time,epoch,sequence);
    buffers.active[context]=std::move(next);
    // The prior source has now been retired; keep the current raw input alive.
    {QueueGuard guard;for(auto& probe:decoder_inputs)if(probe.context==context&&probe.epoch==epoch&&probe.generation==next_generation) {
        probe.prior_inflight=false;break;
    }}
}
static void RememberReadyMp3Boundary(const Slot& slot,CaptureBuffers& buffers) {
    if(slot.format!=0||slot.length!=playback_identity::kInstanceBytes||!slot.input_length||
       slot.input_generation<=slot.input_length||slot.time<=0)return;
    Capture* selected=nullptr;
    for(const auto& capture:buffers.ready) {
        if(!capture->mp3||!capture->mp3_source_staged||capture->ambiguous||capture->mp3_prior_uncertain||
           capture->capture_context!=slot.context||capture->capture_epoch!=slot.epoch||
           capture->mp3_generation!=slot.input_length||capture->identity_closed_at||
           !capture->mp3_source_closed||!capture->mp3_info.DeclaredComplete()||capture->finished>slot.time)continue;
        if(selected)return;
        selected=capture.get();
    }
    // A source can close while it is still staged for a successor ID. Keep
    // the actual encoded generation for loss accounting and await exact binding.
    if(selected&&!selected->mp3_ready_boundary_at) {
        selected->mp3_ready_boundary_at=slot.time;
        std::memcpy(selected->mp3_ready_playback_id.data(),slot.bytes,slot.length);
    }
}
static void ReconcilePcmPlaybackBoundary(const Slot& slot,CaptureBuffers& buffers) {
    if(slot.format||slot.length!=playback_identity::kInstanceBytes||!slot.input_length||
       slot.input_generation<=slot.input_length||slot.requested!=slot.input_length)return;
    Capture* selected=nullptr;unsigned candidates=0;
    const auto eligible=[&](const Capture& capture) {
        return capture.mp3_timing==1&&capture.capture_context==slot.context&&capture.capture_epoch==slot.epoch&&
            capture.pcm_mode!=Mp3Conversion::Off&&!capture.pcm_rejected&&!capture.transcoded&&
            !capture.mp3&&!capture.aac&&capture.pcm_generation==slot.input_length&&
            capture.pcm_begin_sequence&&capture.pcm_begin_sequence<slot.sequence;
    };
    buffers.ForEachCapture([&](Capture& capture) {
        if(eligible(capture)){selected=&capture;++candidates;}
    });
    bool clean=false;
    {
        QueueGuard guard(false);
        for(auto& probe:decoder_inputs)if(probe.context==slot.context&&probe.epoch==slot.epoch) {
            if(probe.generation==slot.input_generation&&
               probe.clean_previous_pcm_generation==slot.input_length) {
                clean=!probe.pcm_rejected&&!probe.prior_inflight&&probe.state!=DecoderInputState::Rejected;
                if(clean&&candidates==1&&!selected->ambiguous&&!selected->fallback_ambiguous) {
                    selected->pcm_generation=slot.input_generation;
                    selected->pcm_confirmed_generation=0;
                } else clean=false;
                probe.clean_previous_pcm_generation=0;
            }
            break;
        }
    }
    if(!clean)buffers.ForEachCapture([&](Capture& capture) {
        if(eligible(capture))RejectPcmConversion(capture,"PCM-playback-handoff-unproven");
    });
}
static void ProcessMp3Capture(const Slot& s,CaptureBuffers& buffers) {
    auto& active=buffers.active;auto found=active.find(s.context);
    if(s.kind==AudioEventKind::Mp3Boundary) {
        ReconcilePcmPlaybackBoundary(s,buffers);
        if(found==active.end()){RememberReadyMp3Boundary(s,buffers);return;}
        if(!found->second->mp3||found->second->capture_epoch!=s.epoch)return;
        auto& capture=*found->second;
        if(s.format==2) {
            if(capture.mp3_source_staged) {
                capture.mp3_generation=s.input_generation;capture.mp3_source_staged=false;
            }
            return;
        }
        if(capture.mp3_source_staged) {
            capture.mp3_generation=s.input_generation;capture.mp3_source_staged=false;
            capture.ambiguous=capture.ambiguous||bool(s.format&1);return;
        }
        capture.mp3_pending_generation=s.input_generation;
        capture.mp3_marker=capture.data.size();
        capture.mp3_prior_uncertain=capture.mp3_prior_uncertain||bool(s.format&1);
        ReconcileMp3Bytes(s.context,buffers,s.time,s.sequence);return;
    }
    if(s.kind==AudioEventKind::Mp3Begin) {
        if(found==active.end()&&active.size()>=16){Log(LogKind::Failure,"MP3 decoder limit reached; stream ignored");return;}
        auto capture=std::make_unique<Capture>();capture->mp3=true;capture->born=s.time;
        capture->capture_epoch=s.epoch;capture->capture_context=s.context;capture->mp3_generation=s.input_generation;
        if(found!=active.end()) {
            const bool completed=found->second->mp3&&found->second->capture_epoch==s.epoch&&
                found->second->mp3_generation<s.input_generation&&!s.format&&CompleteMp3Capture(found,buffers,s.time);
            if(!completed)buffers.RetainUnresolved(active,found,s.time,"MP3 source replaced before complete coverage");
        }
        BeginCaptureOwnership(*capture,buffers,ownership::DecoderCodec::Mp3,s.context,0,s.time,s.epoch,s.sequence,s.input_generation);
        active[s.context]=std::move(capture);return;
    }
    if(found==active.end()||!found->second->mp3)return;
    if(s.kind!=AudioEventKind::Mp3Bytes||found->second->capture_epoch!=s.epoch||
       (found->second->mp3_generation!=s.input_generation&&found->second->mp3_pending_generation!=s.input_generation))return;
    if(!buffers.Append(*found->second,s)) {
        buffers.DiscardActive(active,found,ownership::CaptureAbortReason::MemoryLimit);
        Log(LogKind::Failure,"MP3 capture memory limit; stream discarded");return;
    }
    found->second->last_input=s.time;
    ReconcileMp3Bytes(s.context,buffers,s.time,s.sequence);
    found=active.find(s.context);
    if(found!=active.end()&&found->second->mp3&&found->second->mp3_scan.DeclaredComplete())
        CompleteMp3Capture(found,buffers,s.time);
}
static void ProcessCaptureEvent(const Slot&,CaptureBuffers&,PlaybackQualityTracker&,bool,bool,unsigned);
static void RetireEncodedContext(CaptureBuffers& buffers,uintptr_t context,double time) {
    const auto active=buffers.active.find(context);
    if(active!=buffers.active.end())buffers.RetainUnresolved(buffers.active,active,time,"shared decoder stream boundary");
    for(auto it=buffers.ogg_active.begin();it!=buffers.ogg_active.end();)
        if(it->first.context==context)it=buffers.RetainUnresolved(buffers.ogg_active,it,time,"shared decoder stream boundary");
        else ++it;
}
// Return the size needed to recognize a fresh source at the playback boundary.
static size_t ReplacementHeaderSize(EncodedCodec codec,bool partial_ogg,
                                    const unsigned char* bytes,size_t length) noexcept {
    const auto magic=[&](const char* value,size_t size) {
        return !std::memcmp(bytes,value,std::min(length,size));
    };
    if(magic("fLaC",4)) {
        // FLAC always starts with its type-zero, 34-byte STREAMINFO block.
        if((length>=5&&(bytes[4]&0x7f))||(length>=6&&bytes[5])||
           (length>=7&&bytes[6])||(length>=8&&bytes[7]!=34))return 0;
        return 8;
    }
    if(magic("SpAC",4)) {
        // Media pages carry the same magic. Only setup starts a new source.
        if((length>=5&&(bytes[4]&0xfe)!=0x80)||(length>=6&&!bytes[5]))return 0;
        return 6;
    }
    if((codec!=EncodedCodec::Ogg||partial_ogg)&&magic("OggS",4)) {
        if((length>=5&&bytes[4])||(length>=6&&(bytes[5]&0xfb)!=2))return 0;
        return 6;
    }
    if(codec==EncodedCodec::Mp3)return 0; // Its reader reconciles its own boundaries.
    if(magic("ID3",3))return length<4||(bytes[3]>=2&&bytes[3]<=4)?4:0;
    if(length&&bytes[0]==0xff) {
        const auto header=(uint32_t{0xff}<<24)|(uint32_t(length>=2?bytes[1]:0xfb)<<16)|
                           (uint32_t(length>=3?bytes[2]:0x90)<<8);
        if(!Mp3FrameHeader{header}.Error())return 4;
    }
    return 0;
}
static void ProcessEncodedCapture(const Slot& s,CaptureBuffers& buffers,PlaybackQualityTracker& quality,
                                  bool observing_quality,bool enabled,unsigned epoch) {
    if(s.epoch!=epoch||(!enabled&&!observing_quality))return;
    auto found=buffers.encoded.find(s.context);
    if(found==buffers.encoded.end()) {
        if(buffers.encoded.size()>=32) {
            const auto oldest=std::min_element(buffers.encoded.begin(),buffers.encoded.end(),
                [](const auto& a,const auto& b){return a.second->last<b.second->last;});
            RetireEncodedContext(buffers,oldest->first,s.time);buffers.encoded.erase(oldest);
        }
        if(buffers.AvailableBytes()<sizeof(EncodedCaptureState)+64) {
            QueueGuard guard;auto* probe=DecoderInput(s.context,s.epoch);probe->state=DecoderInputState::Rejected;
            RecordCaptureQueueLossLocked(s.context,s.epoch);return;
        }
        auto state=std::make_unique<EncodedCaptureState>();state->epoch=epoch;state->generation=s.input_generation;
        found=buffers.encoded.emplace(s.context,std::move(state)).first;
    }
    auto& state=*found->second;state.last=s.time;
    if(state.epoch!=epoch||state.generation!=s.input_generation) {
        // A playback ID can change after this decoder started prefetching.
        // Keep in-progress parsers until their input proves a source boundary.
        if(state.epoch!=epoch||state.codec==EncodedCodec::Rejected||
           (state.codec!=EncodedCodec::Unknown&&state.codec!=EncodedCodec::Ogg&&
            !state.complete&&buffers.active.find(s.context)==buffers.active.end())) {
            RetireEncodedContext(buffers,s.context,s.time);state={};
        }
        if(!state.complete&&(state.codec!=EncodedCodec::Unknown||state.length))state.boundary_pending=true;
        state.epoch=epoch;state.generation=s.input_generation;state.last=s.time;
    }
    // Saving can be disabled while the quality menu still observes playback.
    // A validated STREAMINFO at an input boundary restarts that observation;
    // it never creates a capture or authorizes publication.
    if(observing_quality&&!FlacEnabled()&&
       (state.codec==EncodedCodec::Unknown||state.codec==EncodedCodec::Flac)) {
        if(!state.quality_prefix_size&&s.length&&s.bytes[0]=='f')state.quality_start=s.time;
        if(state.quality_prefix_size||(s.length&&s.bytes[0]=='f')) {
            const auto amount=std::min(size_t(s.length),state.quality_prefix.size()-state.quality_prefix_size);
            std::memcpy(state.quality_prefix.data()+state.quality_prefix_size,s.bytes,amount);
            state.quality_prefix_size+=amount;
            if(std::memcmp(state.quality_prefix.data(),"fLaC",std::min(size_t(4),state.quality_prefix_size)))
                state.quality_prefix_size=0;
            else if(state.quality_prefix_size==state.quality_prefix.size()) {
                FlacInfo info;
                if(ParseFlacStreamInfo(state.quality_prefix.data(),state.quality_prefix.size(),info)==FlacParse::Valid) {
                    quality.FlacBegin(s.context,state.quality_start);
                    quality.FlacBytes(s.context,state.quality_prefix.data(),state.quality_prefix.size(),state.quality_prefix.size());
                }
                state.quality_prefix_size=0;
            }
        }
    }
    const auto emit=[&](AudioEventKind kind,const unsigned char* bytes,size_t size) {
        Slot item{};item.context=s.context;item.time=s.time;item.epoch=s.epoch;item.sequence=s.sequence;
        item.kind=kind;item.length=unsigned(size);item.input_length=size;item.input_generation=s.input_generation;
        const bool converting=DownloadsEnabled()&&Mp3ConversionMode()!=Mp3Conversion::Off;
        item.capture=state.codec==EncodedCodec::Ogg?(OggEnabled()||converting):state.codec==EncodedCodec::Flac?(FlacEnabled()||converting):
                     state.codec==EncodedCodec::Aac?AACEnabled():DownloadsEnabled();
        if(size)std::memcpy(item.bytes,bytes,size);
        const auto ready=buffers.ready.size();
        ProcessCaptureEvent(item,buffers,quality,observing_quality,enabled,epoch);
        if(buffers.ready.size()>ready&&buffers.active.find(s.context)==buffers.active.end()&&
           std::none_of(buffers.ogg_active.begin(),buffers.ogg_active.end(),
               [&](const auto& item){return item.first.context==s.context;}))state.complete=true;
    };
    const auto data_kind=[&] {return state.codec==EncodedCodec::Flac?AudioEventKind::FlacBytes:
        state.codec==EncodedCodec::Aac?AudioEventKind::AacBytes:AudioEventKind::Mp3Bytes;};
    const auto consume=[&](const unsigned char* input,size_t remaining) {
        while(remaining) {
            if(state.complete) {
                // A completed source may be followed by up to three alignment bytes.
                if(state.codec==EncodedCodec::Aac||state.codec==EncodedCodec::Ogg) {
                    while(remaining&&!*input&&state.padding<3) {
                        ++input;--remaining;++state.padding;
                    }
                }
                if(!remaining)return;
                state.codec=EncodedCodec::Unknown;state.length=0;state.complete=false;state.padding=0;
            }
            if(state.codec==EncodedCodec::Unknown) {
                const auto amount=std::min(remaining,size_t(4)-state.length);
                std::memcpy(state.bytes.data()+state.length,input,amount);
                state.length+=amount;input+=amount;remaining-=amount;
                if(state.length<4)return;
                const auto* bytes=state.bytes.data();
                if(!std::memcmp(bytes,"OggS",4))state.codec=EncodedCodec::Ogg;
                else if(!std::memcmp(bytes,"fLaC",4))state.codec=EncodedCodec::Flac;
                else if(!std::memcmp(bytes,"SpAC",4))state.codec=EncodedCodec::Aac;
                else if(!std::memcmp(bytes,"ID3",3)||!Mp3FrameHeader{binary::ReadBig32(bytes)}.Error())state.codec=EncodedCodec::Mp3;
                else {state.codec=EncodedCodec::Rejected;return;}
                if(state.codec!=EncodedCodec::Ogg) {
                    emit(state.codec==EncodedCodec::Flac?AudioEventKind::FlacBegin:
                         state.codec==EncodedCodec::Aac?AudioEventKind::AacBegin:AudioEventKind::Mp3Begin,nullptr,0);
                    emit(data_kind(),bytes,4);state.length=0;
                }
            }
            if(state.codec==EncodedCodec::Rejected)return;
            if(state.codec!=EncodedCodec::Ogg) {
                if(remaining)emit(data_kind(),input,remaining);
                return;
            }
            size_t needed=27;
            if(state.length>=27) {
                if(std::memcmp(state.bytes.data(),"OggS",4)||state.bytes[4]||(state.bytes[5]&~7)) {
                    RetireEncodedContext(buffers,s.context,s.time);state.codec=EncodedCodec::Rejected;return;
                }
                needed+=state.bytes[26];
                if(state.length>=needed)for(size_t i=27;i<27u+state.bytes[26];++i)needed+=state.bytes[i];
            }
            const auto amount=std::min(remaining,needed-state.length);
            std::memcpy(state.bytes.data()+state.length,input,amount);
            state.length+=amount;input+=amount;remaining-=amount;
            if(state.length<27||state.length<27u+state.bytes[26])continue;
            needed=27u+state.bytes[26];for(size_t i=27;i<27u+state.bytes[26];++i)needed+=state.bytes[i];
            if(state.length==needed) {
                emit(AudioEventKind::OggPage,state.bytes.data(),needed);state.length=0;
            }
        }
    };
    const unsigned char* input=s.bytes;size_t remaining=s.length;
    if(state.codec==EncodedCodec::Rejected)return;
    if(state.boundary_pending) {
        const auto required=[&] {
            return ReplacementHeaderSize(state.codec,state.length!=0,
                                         state.boundary_prefix.data(),state.boundary_length);
        };
        auto needed=required();
        while(remaining&&needed&&state.boundary_length<needed) {
            state.boundary_prefix[state.boundary_length++]=*input++;
            --remaining;
            needed=required();
        }
        if(needed) {
            if(state.boundary_length<needed)return;
            RetireEncodedContext(buffers,s.context,s.time);
            state.codec=EncodedCodec::Unknown;state.length=0;
        }
        state.boundary_pending=false;
        const auto prefix=std::exchange(state.boundary_length,0);
        consume(state.boundary_prefix.data(),prefix);
    }
    consume(input,remaining);
}
static void ProcessDecodedPcm(const Slot& slot,CaptureBuffers& buffers) {
    Capture* selected=nullptr;uint64_t latest=0;unsigned ties=0;
    buffers.ForEachCapture([&](Capture& capture) {
        if(capture.capture_context!=slot.context||capture.capture_epoch!=slot.epoch||
           !capture.pcm_begin_sequence||capture.pcm_begin_sequence>slot.sequence)return;
        if(capture.pcm_begin_sequence>latest) {
            selected=&capture;latest=capture.pcm_begin_sequence;ties=1;
        } else if(capture.pcm_begin_sequence==latest)++ties;
    });
    bool crossed=false;
    buffers.ForEachCapture([&](Capture& capture) {
        if(&capture!=selected&&capture.capture_context==slot.context&&capture.capture_epoch==slot.epoch&&
           capture.pcm_end_sequence>=slot.requested&&capture.pcm_end_sequence<=slot.sequence)crossed=true;
    });
    if(ties!=1||crossed) {
        buffers.ForEachCapture([&](Capture& capture) {
            if(capture.capture_context==slot.context&&capture.capture_epoch==slot.epoch)
                RejectPcmConversion(capture,"ambiguous-callback-boundary");
        });
        return;
    }
    if(!selected||selected->mp3_timing!=1||selected->pcm_mode==Mp3Conversion::Off||selected->pcm_rejected)return;
    auto& capture=*selected;
    if(PcmInputLost(capture)||capture.pcm_generation!=slot.input_generation) {
        RejectPcmConversion(capture,"PCM-queue-or-generation-loss");return;
    }
    if(capture.transcoded) {
        if(slot.length)RejectPcmConversion(capture,"PCM-after-finalization");
        return;
    }
    capture.pcm_callback_complete=slot.format==1;
    if(!slot.length)return;
    capture.pcm_last=slot.time;capture.pcm_confirmed_generation=0;
    const auto source=capture.Encoding();
    if(source.channels!=2||(source.rate!=44100&&source.rate!=48000)||slot.length%(2*sizeof(float))) {
        RejectPcmConversion(capture,"unsupported-or-unknown-PCM-format");return;
    }
    if(capture.ambiguous||capture.fallback_ambiguous||
       (capture.lossless&&(capture.flac_source.duplicate_frames||capture.flac_source.interrupted_bytes))) {
        RejectPcmConversion(capture,"source-discontinuity-or-ambiguity");return;
    }
    std::string error;
    if(!capture.pcm_encoder) {
        if(buffers.AvailableBytes()<Mp3Encoder::InitialCapacity()) {
            RejectPcmConversion(capture,"encoder-workspace-memory");return;
        }
        try {
            auto encoder=std::make_unique<Mp3Encoder>();
            if(!encoder->Begin(capture.pcm_mode,source.rate,capture.pcm_settings,error)) {
                RejectPcmConversion(capture,error.c_str());return;
            }
            capture.pcm_encoder=std::move(encoder);
        } catch(...) {RejectPcmConversion(capture,"encoder-allocation-failed");return;}
    }
    // Slot payloads are byte storage. Copy into real, aligned float objects.
    std::array<float,sizeof(Slot::bytes)/sizeof(float)> samples{};
    std::memcpy(samples.data(),slot.bytes,slot.length);
    if(!capture.pcm_encoder->Push(samples.data(),slot.length/sizeof(float),buffers.AvailableBytes(),error)) {
        RejectPcmConversion(capture,error.c_str());return;
    }
    if(capture.CompleteCoverage()&&capture.pcm_encoder->Frames()>capture.Samples())
        RejectPcmConversion(capture,"PCM-exceeds-complete-source");
}
static void ProcessCaptureEvent(const Slot& s,CaptureBuffers& buffers,PlaybackQualityTracker& quality,
                                bool observing_quality,bool enabled,unsigned epoch) {
    if(s.kind==AudioEventKind::DecodedPcm) {
        if(enabled&&s.epoch==epoch) {
            CaptureBudgetScope budget(buffers);ProcessDecodedPcm(s,buffers);
        }
        return;
    }
    if(s.kind==AudioEventKind::EncodedBytes) {
        CaptureBudgetScope budget(buffers);
        ProcessEncodedCapture(s,buffers,quality,observing_quality,enabled,epoch);return;
    }
    if(observing_quality&&(!enabled||!s.capture)) ObserveCodecQuality(s,quality);
    if(!enabled || !s.capture || s.epoch!=epoch) return;
    CaptureBudgetScope budget(buffers);
    if(s.kind>=AudioEventKind::Mp3Begin)ProcessMp3Capture(s,buffers);
    else if(s.kind>=AudioEventKind::AacBegin)ProcessAacCapture(s,buffers);
    else if(s.kind>=AudioEventKind::FlacBegin) ProcessFlacCapture(s,buffers);
    else ProcessOggCapture(s,buffers);
}
// The stream reader owns completion. UI observations only enrich and associate
// recording generations; they never revoke already captured audio.
static uint64_t ObserveRecordingMetadata(Media media,CaptureBuffers& buffers,Media& current,double time) {
    const auto* latest=buffers.history.Current();
    if(latest&&time<latest->metadata.finish)
        return latest->metadata.generation;
    const auto prior_observed=latest?latest->metadata.finish:-1;
    const bool same_spotify_item=latest&&time>prior_observed&&media.source==MediaSource::Spotify&&
        current.source==MediaSource::Spotify&&!media.spotify_uri.empty()&&media.spotify_uri==current.spotify_uri&&
        !media.playback_instance.empty()&&media.playback_instance==current.playback_instance;
    CarryBoundReadyIdentity(media,current,!buffers.unidentified_successor_uri.empty());
    RetainMetadata(media);
    const auto before=buffers.history.Starts();
    PrepareUnidentifiedSuccessor(buffers,current,media);
    auto& record=buffers.history.Observe(media,time);
    buffers.ForEachCapture([&](Capture& capture) {
        if(capture.mp3_timing!=1||capture.pcm_mode==Mp3Conversion::Off||capture.pcm_rejected)return;
        if(media.explicit_control||media.prior_control) {
            // The existing control protocol also covers some pause transitions.
            // Conservatively retain native audio until typed controls exist.
            RejectPcmConversion(capture,"observed-playback-control");return;
        }
        if(media.source==MediaSource::Spotify&&capture.finished>0&&capture.pcm_callback_complete&&
           time>std::max(capture.finished,capture.pcm_last)+.250)
            capture.pcm_confirmed_generation=record.metadata.generation;
    });
    if(same_spotify_item&&media.playing) {
        // Bracket decoder starts with ordered Ready observations. The new
        // header can precede or follow the first Ready after a seek.
        if(media.explicit_control&&media.position>=0&&media.position<=rewind_start_position&&
           current.position-media.position>1.5) {
            record.rewind_after=prior_observed;record.rewind_left_start=0;
        } else if(record.rewind_after>=0&&!record.rewind_left_start&&media.position>rewind_start_position) {
            record.rewind_left_start=time;
        }
    }
    current=record.metadata.media;current.position=media.position;current.playing=media.playing;
    if(buffers.history.Starts()!=before)
        LogEvent(LogKind::Activity,"started",Utf8(current.artist)+" - "+Utf8(current.title));
    return record.metadata.generation;
}
static bool UsableRecordingMetadata(const Media& media) {
    return !media.title.empty()&&media.duration>0&&
        (media.source==MediaSource::Windows||media.spotify_uri.rfind("spotify:track:",0)==0||
         media.spotify_uri.rfind("spotify:episode:",0)==0);
}
static unsigned MatcherPlaybackSpeed(const RecordingMetadata& metadata) {
    const auto configured=CaptureSpeed();
    return configured>1?configured:std::max(1u,metadata.media.playback_speed);
}
static double EstimatedPlaybackStart(const RecordingMetadata& metadata) {
    return metadata.start-std::max(0.0,metadata.media.position)/MatcherPlaybackSpeed(metadata);
}
static bool DeclaredCaptureComplete(const Capture& capture) {
    return capture.stream.complete||capture.flac_source.complete||
        capture.spac.Complete()||capture.mp3_info.DeclaredComplete();
}
static MatcherDiagnosticBudget matcher_diagnostic_budget;
static uint64_t matcher_snapshot_sequence=0,matcher_capture_sequence=0;
static uint64_t MatcherCaptureId(Capture& capture) {
    if(!capture.matcher_diagnostic_id)capture.matcher_diagnostic_id=capture.capture_token?
        capture.capture_token:((uint64_t(1)<<63)|++matcher_capture_sequence);
    return capture.matcher_diagnostic_id;
}
static void LogMatcherSnapshot(MatcherSnapshot& snapshot,MatcherReason terminal,
                               MatcherSnapshotEmissionState* emission=nullptr) noexcept {
    try {
    snapshot.snapshot_id=++matcher_snapshot_sequence;snapshot.FinalizeSnapshot(terminal);
    auto next=emission?*emission:MatcherSnapshotEmissionState{};
    const auto serialized=emission?SerializeMatcherSnapshot(snapshot,next):SerializeMatcherSnapshot(snapshot);
    const auto admission=matcher_diagnostic_budget.Admit(serialized.bytes,serialized.records.size()+serialized.omitted_records);
    if(admission.admitted) {
        for(const auto& line:serialized.records)DecisionLog(line.c_str());
        if(emission)*emission=next;
    }
    else if(admission.emit_exhaustion)DecisionLog(
        "matcher_snapshot budget-exhausted coverage=omitted; further detailed snapshots suppressed for this session");
    } catch(...) {
        // Diagnostic allocation failure cannot unwind a completed queue handoff.
        DecisionLog("matcher_snapshot serialization-dropped coverage=omitted");
    }
}
static void EmitMatcherSnapshot(Capture& capture,MatcherReason terminal=MatcherReason::NotEvaluated) noexcept {
    if(!DebugLoggingEnabled()&&!stream_dump::Enabled())return;
    auto& snapshot=capture.matcher_snapshot;
    if(!snapshot.capture_id) {
        snapshot.capture_id=MatcherCaptureId(capture);snapshot.epoch=capture.capture_epoch;
        snapshot.codec=capture.Encoding().codec;
    }
    snapshot.source_bytes=capture.bytes;
    const auto signature=MatcherSnapshotSignature(snapshot);
    if(terminal==MatcherReason::NotEvaluated&&capture.matcher_signature==signature)return;
    capture.matcher_signature=signature;LogMatcherSnapshot(snapshot,terminal,&capture.matcher_emission);
}
static void RecordMatcherDecision(Capture& capture,const RecordingMetadata& metadata,MatcherReason reason,
                                  bool timing=false,bool duration=false) {
    if(!DebugLoggingEnabled()&&!stream_dump::Enabled())return;
    capture.matcher_snapshot.RecordDecision(metadata.generation,reason,timing,duration);
}
enum class MatcherReport {StartWindow,Duration,MultipleStreams,MultipleMetadata,Matched,
    RetiredStream,RetiredMetadata,NativeConflict,NativeLoss,WaitingForSource,InvalidSource,CompletedFallback,LiveQuality};
static void ReportMatcher(Capture& capture,const RecordingMetadata& metadata,
                          MatcherReport report,const char* decision) {
    if(!DebugLoggingEnabled()&&!stream_dump::Enabled())return;
    try {
    const auto reason=1u<<unsigned(report);
    auto& reported=capture.matcher_reports[metadata.generation];
    if(reported&reason)return;
    reported|=reason;
    const auto preferences=GetSettings();
    const auto speed=MatcherPlaybackSpeed(metadata);
    const auto start=EstimatedPlaybackStart(metadata);
    const auto end=start+metadata.media.duration/speed;
    char end_delta[32]="unknown",duration_delta[32]="unknown",source_duration[32]="unknown";
    if(capture.finished&&metadata.media.duration>0)
        snprintf(end_delta,sizeof(end_delta),"%.1f",(capture.finished-end)*1000);
    const auto declared=DeclaredCaptureDuration(capture);
    if(declared) {
        snprintf(source_duration,sizeof(source_duration),"%.6f",declared);
        if(metadata.media.duration>0)snprintf(duration_delta,sizeof(duration_delta),"%.1f",(declared-metadata.media.duration)*1000);
    }
    char line[640];snprintf(line,sizeof(line),
        "matcher capture=%llu epoch=%u metadata=%llu decision=%s first_seen_delta_ms=%.1f start_delta_ms=%.1f end_delta_ms=%s duration_delta_ms=%s source_duration=%s metadata_duration=%.6f timing_tolerance_ms=%u duration_tolerance_ms=%u complete=%d",
        static_cast<unsigned long long>(capture.capture_token),
        capture.capture_epoch,
        static_cast<unsigned long long>(metadata.generation),decision,
        (capture.born-metadata.start)*1000,(capture.born-start)*1000,
        end_delta,duration_delta,source_duration,metadata.media.duration,
        preferences.matcher_time_offset_ms,preferences.matcher_duration_ms,
        DeclaredCaptureComplete(capture));
    DecisionLog(line);
    } catch(...) { /* Debug logging cannot change capture or matching ownership. */ }
}
static void RecordMatcherOutcome(Capture& capture,const RecordingMetadata& metadata,MatcherReason reason,
                                 MatcherReport report,bool timing=false,bool duration=false,const char* description=nullptr) {
    RecordMatcherDecision(capture,metadata,reason,timing,duration);
    ReportMatcher(capture,metadata,report,description?description:MatcherReasonName(reason));
}
static void DescribeMatcherCandidates(CaptureBuffers& buffers,const Settings& preferences) {
    // Inventory once, then copy a bounded value view per capture. No second
    // matcher or native binding is invoked by diagnostics.
    std::array<MatcherCompetitor,16> inventory{};size_t kept=0,total=0;
    buffers.ForEachCapture([&](Capture& capture) {
        const auto id=MatcherCaptureId(capture);++total;
        if(kept==inventory.size())return;
        auto& entry=inventory[kept++];entry.capture_id=id;entry.associated=capture.association.has_value();
        const auto duration=DeclaredCaptureDuration(capture);if(duration)entry.duration_ms=duration*1000;
        entry.complete=DeclaredCaptureComplete(capture);
    });
    buffers.ForEachCapture([&](Capture& capture) {
        auto& snapshot=capture.matcher_snapshot;snapshot={};
        snapshot.inventory_evaluated=true;
        snapshot.capture_id=MatcherCaptureId(capture);snapshot.epoch=capture.capture_epoch;
        snapshot.codec=capture.Encoding().codec;
        snapshot.source_bytes=capture.bytes;
        const auto duration=DeclaredCaptureDuration(capture);
        if(duration)snapshot.source_duration_ms=duration*1000;
        if(capture.finished)snapshot.end_ms=capture.finished*1000;
        snapshot.complete=DeclaredCaptureComplete(capture);
        snapshot.subsequent_starts=buffers.history.Starts()>=capture.retention_start?
            buffers.history.Starts()-capture.retention_start:0;
        snapshot.retirement_threshold=preferences.matcher_max_queue;
        snapshot.time_offset_tolerance_ms=preferences.matcher_time_offset_ms;
        snapshot.duration_tolerance_ms=preferences.matcher_duration_ms;
        snapshot.known_pruned_metadata=buffers.matcher_pruned_metadata;
        snapshot.prior_history=buffers.matcher_pruned_metadata?MatcherPriorHistory::NotRetained:MatcherPriorHistory::Unknown;
        snapshot.queue_dropped=uint64_t(InterlockedCompareExchange(&dropped,0,0));
        if(buffers.ownership_tracker&&capture.capture_token) {
            const auto binding=buffers.ownership_tracker->Binding(capture.capture_token);
            snapshot.ownership_state=unsigned(binding.state);snapshot.ownership_reason=unsigned(binding.reason);
        }
        for(size_t i=0;i<kept;++i)if(inventory[i].capture_id!=snapshot.capture_id)
            if(auto* entry=snapshot.AddCompetitor(inventory[i].capture_id))*entry=inventory[i];
        snapshot.competitor_total=total?total-1:0;
        for(const auto& record:buffers.history.Records()) {
            const auto& metadata=record.metadata;auto* entry=snapshot.AddCandidate(metadata.generation);
            if(!entry)continue;
            entry->assigned=record.assigned;entry->usable=UsableRecordingMetadata(metadata.media);
            entry->ownership_state=snapshot.ownership_state;entry->ownership_reason=snapshot.ownership_reason;
            entry->first_seen_delta_ms=(capture.born-metadata.start)*1000;
            entry->start_delta_ms=(capture.born-EstimatedPlaybackStart(metadata))*1000;
            if(metadata.media.duration>0)entry->metadata_duration_ms=metadata.media.duration*1000;
            if(duration) {entry->source_duration_ms=duration*1000;
                if(metadata.media.duration>0)entry->duration_delta_ms=(duration-metadata.media.duration)*1000;}
            if(capture.finished&&metadata.media.duration>0)
                entry->end_delta_ms=(capture.finished-EstimatedPlaybackStart(metadata)-
                    metadata.media.duration/MatcherPlaybackSpeed(metadata))*1000;
            entry->path=playback_identity_available.load(std::memory_order_acquire)&&!metadata.media.playback_instance.empty()?MatcherPath::Native:MatcherPath::Weak;
            if(record.assigned)entry->decision=MatcherReason::MetadataAssigned;
            else if(!entry->usable)entry->decision=MatcherReason::MetadataUnusable;
        }
    });
}
static void AssociateNativeMatches(CaptureBuffers& buffers) {
    if(!buffers.ownership_tracker)return;
    for(const auto& record:buffers.history.Records()) {
        const auto& metadata=record.metadata;
        std::array<playback_identity::Match,playback_identity::kObservationCapacity> matches{};
        AcquireSRWLockShared(&playback_identity_lock);
        const auto count=playback_identity_bridge.QueryMatches(metadata.media.playback_instance,
            metadata.generation,CaptureEpoch(),matches.data(),matches.size());
        ReleaseSRWLockShared(&playback_identity_lock);
        const auto playback=BindDirectReadyCapture(buffers,metadata.media,
            metadata.generation,metadata.finish,matches,count);
        if(playback)RememberBoundCaptureIdentity(buffers,metadata.media,metadata.generation,playback);
    }
}
static bool CanMatchWithoutNativeIdentity(CaptureBuffers& buffers,Capture& capture,const RecordingMetadata& metadata) {
    // An invalidated decoder is still a possible competitor above;
    // rejection is not evidence that its metadata belongs elsewhere.
    if(capture.decoder_owner&&buffers.ownership_tracker) {
        const auto binding=buffers.ownership_tracker->Binding(capture.capture_token);
        const bool unresolved_successor=binding.state==ownership::OwnershipState::Conflict&&
            binding.reason==ownership::OwnershipReason::AmbiguousSuccessor;
        const bool eligible=binding.state==ownership::OwnershipState::AwaitingPlaybackInstance||
            binding.state==ownership::OwnershipState::Bound||unresolved_successor;
        const bool conflicting_bound=binding.state==ownership::OwnershipState::Bound&&
            ((binding.listen_generation&&binding.listen_generation!=metadata.generation)||
             (binding.playback_token&&binding.playback_token!=buffers.ownership_tracker->PlaybackToken(metadata.media.playback_instance)));
        if(!eligible||conflicting_bound) {
            RecordMatcherDecision(capture,metadata,MatcherReason::OwnershipExcluded,true,true);return false;
        }
    }
    AcquireSRWLockShared(&playback_identity_lock);
    const bool observed=playback_identity_bridge.HasPlayerIdentity(capture.decoder_owner,
        capture.capture_epoch,capture.born,capture.identity_closed_at);
    ReleaseSRWLockShared(&playback_identity_lock);
    if(observed) {
        RecordMatcherOutcome(capture,metadata,MatcherReason::WaitingNativeIdentity,MatcherReport::NativeConflict,
                             true,true,"native-identity-evidence-conflict");
        return false;
    }
    // The same unique timing/duration result can describe live audio
    // without assigning its metadata or relaxing publication checks.
    // Require real decoded output; header-only preloads are not playback.
    const auto* current_record=buffers.history.Current();
    if(current_record&&current_record->metadata.generation==metadata.generation&&
       !buffers.unidentified_interstitial_active&&capture.decoder_owner&&buffers.ownership_tracker) {
        const auto binding=buffers.ownership_tracker->Binding(capture.capture_token);
        if(binding.state==ownership::OwnershipState::AwaitingPlaybackInstance||
           binding.state==ownership::OwnershipState::Bound) {
            buffers.live_quality=capture.Encoding();
            buffers.live_quality_generation=metadata.generation;
            if(buffers.live_quality.rate)
                ReportMatcher(capture,metadata,MatcherReport::LiveQuality,"live-quality-unique-evidence");
        }
    }
    // Incomplete competitors participated above: excluding them before
    // counting would manufacture uniqueness for a prefetched recording.
    if(!(capture.finished>0&&capture.CompleteCoverage())) {
        RecordMatcherOutcome(capture,metadata,MatcherReason::WaitingNativeIdentity,MatcherReport::WaitingForSource,
                             true,true,"waiting-complete-source");
        return false;
    }
    // A closed MP3 without a declared frame total additionally needs
    // the already-unique duration evidence for final source validation.
    const auto prior_mp3_duration=capture.mp3_bound_duration;
    if(capture.mp3) {capture.mp3_bound_duration=metadata.media.duration;capture.final_validation=-1;}
    if(CachedFinalValidation(capture)!=FinalCaptureValidation::Valid) {
        if(capture.mp3) {capture.mp3_bound_duration=prior_mp3_duration;capture.final_validation=-1;}
        RecordMatcherOutcome(capture,metadata,MatcherReason::OwnershipExcluded,MatcherReport::InvalidSource,
                             true,true,capture.validation_reason);
        return false;
    }
    ReportMatcher(capture,metadata,MatcherReport::CompletedFallback,"native-unavailable-complete-source");
    return true;
}
static void AssociateTimingMatches(CaptureBuffers& buffers,const Settings& preferences,bool diagnostics) {
    const auto& records=buffers.history.Records();
    const auto compatible=[&](Capture& capture,const RecordingMetadata& metadata) {
        if(!UsableRecordingMetadata(metadata.media)) {
            RecordMatcherDecision(capture,metadata,MatcherReason::MetadataUnusable);return false;
        }
        if(!preferences.matcher_time_offset_ms) {
            RecordMatcherDecision(capture,metadata,MatcherReason::WaitingNativeIdentity);return false;
        }
        if(std::fabs(capture.born-EstimatedPlaybackStart(metadata))*1000>preferences.matcher_time_offset_ms) {
            RecordMatcherOutcome(capture,metadata,MatcherReason::OutsideStartWindow,MatcherReport::StartWindow,true);
            return false;
        }
        const auto duration=DeclaredCaptureDuration(capture);
        if(duration&&DurationMismatch(duration,metadata.media.duration,preferences.matcher_duration_ms)) {
            RecordMatcherOutcome(capture,metadata,MatcherReason::DurationMismatch,MatcherReport::Duration,true,true);
            return false;
        }
        RecordMatcherDecision(capture,metadata,MatcherReason::Pending,true,bool(duration));
        return true;
    };
    // Weak matches require uniqueness in both collections, including unfinished
    // competing streams. Attachment alone is not native identity evidence.
    // When an attached hook supplies no identity, only a completed source may
    // use this path; positive or lost native evidence must never become a guess.
    for(const auto& record:records) {
        const auto& metadata=record.metadata;
        if(record.assigned||!UsableRecordingMetadata(metadata.media))continue;
        if(buffers.LostActiveMatches(metadata)) {
            if(diagnostics)buffers.ForEachCapture([&](Capture& capture){
                RecordMatcherDecision(capture,metadata,MatcherReason::RetiredStreamEvidence);
            });
            continue;
        }
        const bool native_fallback=playback_identity_available.load(std::memory_order_acquire)&&!metadata.media.playback_instance.empty();
        if(native_fallback) {
            playback_identity::Match first;
            AcquireSRWLockShared(&playback_identity_lock);
            const auto count=playback_identity_bridge.QueryMatches(metadata.media.playback_instance,
                metadata.generation,CaptureEpoch(),&first,1);
            const bool lost=playback_identity_bridge.ObservationLost();
            ReleaseSRWLockShared(&playback_identity_lock);
            if(count||lost) {
                if(diagnostics)buffers.ForEachCapture([&](Capture& capture) {
                    RecordMatcherOutcome(capture,metadata,MatcherReason::WaitingNativeIdentity,
                        lost?MatcherReport::NativeLoss:MatcherReport::NativeConflict,false,false,
                        lost?"native-identity-observations-lost":"native-identity-evidence-conflict");
                });
                continue;
            }
        }
        if(buffers.retired_evidence.BlocksMetadata(EstimatedPlaybackStart(metadata),
            metadata.media.duration,preferences.matcher_time_offset_ms,preferences.matcher_duration_ms)) {
            if(diagnostics)buffers.ForEachCapture([&](Capture& capture) {
                RecordMatcherOutcome(capture,metadata,MatcherReason::RetiredStreamEvidence,MatcherReport::RetiredStream);
            });
            continue;
        }
        Capture* candidate=nullptr;size_t candidates=0;
        buffers.ForEachCapture([&](Capture& capture) {
            if(capture.association||capture.ambiguous||capture.fallback_ambiguous) {
                RecordMatcherDecision(capture,metadata,MatcherReason::OwnershipExcluded);return;
            }
            if(!compatible(capture,metadata))return;
            if(!native_fallback&&capture.decoder_owner&&buffers.ownership_tracker) {
                const auto binding=buffers.ownership_tracker->Binding(capture.capture_token);
                if(binding.state!=ownership::OwnershipState::AwaitingPlaybackInstance&&
                   binding.state!=ownership::OwnershipState::Bound) {
                    RecordMatcherDecision(capture,metadata,MatcherReason::OwnershipExcluded,true,bool(DeclaredCaptureDuration(capture)));return;
                }
            }
            candidate=&capture;++candidates;
        });
        if(candidates!=1) {
            if(diagnostics&&candidates>1)buffers.ForEachCapture([&](Capture& capture) {
                if(!capture.association&&compatible(capture,metadata))
                    RecordMatcherOutcome(capture,metadata,MatcherReason::AmbiguousStreams,MatcherReport::MultipleStreams,
                                         true,bool(DeclaredCaptureDuration(capture)));
            });
            continue;
        }
        const auto alternatives=std::count_if(records.begin(),records.end(),[&](const auto& other) {
            return !other.assigned&&compatible(*candidate,other.metadata);
        });
        const auto duration=DeclaredCaptureDuration(*candidate);
        if(alternatives!=1) {
            RecordMatcherOutcome(*candidate,metadata,MatcherReason::AmbiguousMetadata,MatcherReport::MultipleMetadata,true,bool(duration));
            continue;
        }
        if(buffers.retired_evidence.BlocksCapture(candidate->born,duration,
            preferences.matcher_time_offset_ms,preferences.matcher_duration_ms)) {
            RecordMatcherOutcome(*candidate,metadata,MatcherReason::RetiredMetadataEvidence,MatcherReport::RetiredMetadata,true,bool(duration));
            continue;
        }
        if(!duration) {RecordMatcherDecision(*candidate,metadata,MatcherReason::WaitingDuration,true);continue;}
        if(candidate->mp3_source_staged&&candidate->mp3_ready_boundary_at) {
            RecordMatcherDecision(*candidate,metadata,MatcherReason::WaitingNativeIdentity,true,true);continue;
        }
        if(native_fallback&&!CanMatchWithoutNativeIdentity(buffers,*candidate,metadata))continue;
        if(!native_fallback&&candidate->decoder_owner&&buffers.ownership_tracker) {
            const bool reconcile=buffers.unidentified_successor_uri==metadata.media.spotify_uri&&
                buffers.unidentified_successor_instance==metadata.media.playback_instance;
            const auto playback=BindReadyCapture(buffers,metadata.media,metadata.generation,
                metadata.finish,{},reconcile);
            if(!playback) {RecordMatcherDecision(*candidate,metadata,MatcherReason::BindingPending,true,true);continue;}
            RememberBoundCaptureIdentity(buffers,metadata.media,metadata.generation,playback);
        } else {
            // This is a metadata/media association, not a claim of exact native
            // ownership. Keep adjacency conflicts intact for later diagnostics.
            candidate->association=metadata;candidate->listen_generation=metadata.generation;
            candidate->retention_start=record.start_number;
            buffers.history.MarkAssigned(metadata.generation,candidate->Encoding());
            if(candidate->mp3) {candidate->mp3_bound_duration=metadata.media.duration;candidate->final_validation=-1;}
        }
    }
}
static void RefreshRetainedAssociations(CaptureBuffers& buffers,const Settings& preferences,bool diagnostics) {
    buffers.ForEachCapture([&](Capture& capture) {
        auto& association=capture.association;
        const auto* latest=association?buffers.history.Find(association->generation):nullptr;
        if(association&&!capture.exact_identity) {
            if(latest)association=latest->metadata;
            const auto declared=DeclaredCaptureDuration(capture);
            if(declared&&DurationMismatch(declared,association->media.duration,preferences.matcher_duration_ms)) {
                capture.fallback_ambiguous=true;
                capture.retention_reason="weak association contradicted by updated metadata duration";
            }
        } else if(association&&!buffers.unidentified_successor_uri.empty()&&
                  association->media.spotify_uri==buffers.unidentified_successor_uri&&
                  association->media.playback_instance==buffers.unidentified_successor_instance) {
            ClearUnidentifiedSuccessor(buffers);
        }
        if(diagnostics&&association) {
            auto& snapshot=capture.matcher_snapshot;
            snapshot.path=capture.exact_identity?MatcherPath::Native:MatcherPath::Weak;
            snapshot.association_metadata_id=association->generation;snapshot.association_retained=latest!=nullptr;
            if(buffers.ownership_tracker&&capture.capture_token) {
                const auto binding=buffers.ownership_tracker->Binding(capture.capture_token);
                snapshot.ownership_state=unsigned(binding.state);snapshot.ownership_reason=unsigned(binding.reason);
            }
            bool timing_evaluated=false,duration_evaluated=false;
            const bool duration_conflict=!capture.exact_identity&&capture.fallback_ambiguous;
            if(auto* entry=snapshot.FindCandidate(association->generation)) {
                entry->path=snapshot.path;entry->ownership_state=snapshot.ownership_state;
                entry->ownership_reason=snapshot.ownership_reason;
                if(entry->decision==MatcherReason::Pending) {
                    timing_evaluated=entry->timing_evaluated;duration_evaluated=entry->duration_evaluated;
                }
                if(capture.ambiguous||duration_conflict)entry->decision=MatcherReason::NotEvaluated;
            }
            if(capture.ambiguous)RecordMatcherDecision(capture,*association,MatcherReason::OwnershipExcluded);
            else if(duration_conflict)
                RecordMatcherOutcome(capture,*association,MatcherReason::DurationMismatch,MatcherReport::Duration,false,true);
            else RecordMatcherOutcome(capture,*association,capture.exact_identity?MatcherReason::MatchedNative:MatcherReason::MatchedWeak,
                                      MatcherReport::Matched,timing_evaluated,duration_evaluated);
        }
        const auto prune_reports=[&](auto& reports) {
            for(auto report=reports.begin();report!=reports.end();)
                if(!buffers.history.Find(report->first))report=reports.erase(report);else ++report;
        };
        prune_reports(capture.matcher_reports);prune_reports(capture.native_decisions);
        if(diagnostics)EmitMatcherSnapshot(capture);
    });
}
static void AssociateRetainedRecordings(CaptureBuffers& buffers,const Settings& preferences=GetSettings()) {
    buffers.live_quality_generation=0;buffers.live_quality={};
    const auto& records=buffers.history.Records();
    if(buffers.ownership_tracker&&!records.empty()) {
        const auto* observed=buffers.history.Current();
        const auto& latest=observed?observed->metadata:records.back().metadata;
        SetExpectedPlaybackIdentity(latest.media,latest.generation);
    }
    // Metadata may lead the audio. Calibrate above, then leave the matching
    // passes until a capture exists.
    if(buffers.active.empty()&&buffers.ogg_active.empty()&&buffers.ready.empty())return;
    // Ineligible audio can still be an unresolved competitor. A decoder error
    // does not prove that its metadata belongs to the remaining healthy source.
    buffers.ForEachCapture([&](const Capture& capture) {
        if(!capture.exact_identity&&(capture.ambiguous||capture.fallback_ambiguous))
            buffers.retired_evidence.RememberCapture({capture.capture_token,capture.born,DeclaredCaptureDuration(capture)});
    });
    const bool diagnostics=DebugLoggingEnabled()||stream_dump::Enabled();
    if(diagnostics)DescribeMatcherCandidates(buffers,preferences);
    AssociateNativeMatches(buffers);
    AssociateTimingMatches(buffers,preferences,diagnostics);
    RefreshRetainedAssociations(buffers,preferences,diagnostics);
}
static std::string UnmatchedCorrelation(const Capture& capture,const CaptureBuffers& buffers) {
    std::string text="{\"reason\":\"unresolved after configured subsequent media starts\",\"codec\":"+
        stream_dump::Json(capture.Source())+",\"source_bytes\":"+std::to_string(capture.bytes)+
        ",\"start_number\":"+std::to_string(capture.retention_start)+
        ",\"retired_at_start\":"+std::to_string(buffers.history.Starts())+
        ",\"capture\":"+std::to_string(capture.capture_token)+
        ",\"reader_reason\":"+stream_dump::Json(capture.retention_reason)+",\"metadata\":[";
    bool first=true;
    for(const auto& record:buffers.history.Records()) {
        if(!first)text+=",";
        first=false;const auto& media=record.metadata.media;
        text+="{\"instance\":"+stream_dump::Json(media.playback_instance)+
            ",\"uri\":"+stream_dump::Json(media.spotify_uri)+
            ",\"title\":"+stream_dump::Json(Utf8(media.title))+
            ",\"artist\":"+stream_dump::Json(Utf8(media.artist))+
            ",\"duration\":"+std::to_string(media.duration)+"}";
    }
    return text+"]}\n";
}
static bool PreparePcmPublication(Capture& candidate,bool unmatched) {
    if(candidate.mp3_timing==0)return true;
    if(candidate.transcoded&&(unmatched||candidate.ambiguous||candidate.fallback_ambiguous||PcmInputLost(candidate)))
        RejectPcmConversion(candidate,"converted-recording-reconciliation");
    if(candidate.pcm_mode!=Mp3Conversion::Off&&!candidate.pcm_rejected&&!candidate.transcoded) {
        if(unmatched||candidate.ambiguous||candidate.fallback_ambiguous||PcmInputLost(candidate))
            RejectPcmConversion(candidate,"publication-unresolved-or-input-lost");
        else if(candidate.association) {
            if(candidate.association->media.source!=MediaSource::Spotify||
               (candidate.pcm_confirmed_generation&&candidate.pcm_confirmed_generation!=candidate.association->generation)) {
                RejectPcmConversion(candidate,"playback-generation-not-confirmed");return true;
            }
            if(candidate.pcm_confirmed_generation!=candidate.association->generation)return false;
            if(!candidate.pcm_encoder||!candidate.pcm_callback_complete||
               candidate.pcm_encoder->Frames()!=candidate.Samples()||
               (candidate.lossless&&(candidate.flac_source.duplicate_frames||candidate.flac_source.interrupted_bytes))||
               CachedFinalValidation(candidate)!=FinalCaptureValidation::Valid) {
                RejectPcmConversion(candidate,"PCM-or-native-source-incomplete");
            } else {
                std::vector<uint8_t> encoded;std::string error;
                candidate.pcm_source_samples=candidate.Samples();candidate.pcm_source_duration=candidate.Duration();
                bool complete=false;
                try {complete=candidate.pcm_encoder->Finish(candidate.pcm_source_samples,encoded,error);}
                catch(...) {error="encoder-finalization-exception";}
                Mp3Info inspected;
                if(!complete||!InspectMp3Source(encoded.data(),encoded.size(),inspected,error)||
                   !inspected.DeclaredComplete()||inspected.rate!=candidate.Encoding().rate||inspected.channels!=2) {
                    RejectPcmConversion(candidate,error.empty()?"encoded-MP3-validation":error.c_str());
                } else {
                    candidate.pcm_encoder.reset();
                    candidate.pcm_source_quality=candidate.Encoding();
                    candidate.original_publication.emplace(std::move(static_cast<PublicationState&>(candidate)));
                    static_cast<PublicationState&>(candidate)=PublicationState{};
                    candidate.publication_source=std::move(encoded);
                    candidate.mp3_info=inspected;candidate.mp3=true;candidate.lossless=false;candidate.transcoded=true;
                    candidate.mp3_source_closed=true;candidate.mp3_bound_duration=candidate.pcm_source_duration;
                    candidate.final_validation=-1;candidate.publication_source_validated=false;
                }
            }
        }
    }
    return true;
}
static bool QueueRecording(std::unique_ptr<Capture>& capture,unsigned epoch,bool unmatched,
                           const std::string& correlation={},RecordingHistory* history=nullptr) {
    if(!PreparePcmPublication(*capture,unmatched))return false;
    std::optional<MatcherSnapshot> diagnostic;
    if(DebugLoggingEnabled()||stream_dump::Enabled())diagnostic=capture->matcher_snapshot;
    const auto terminal=unmatched?MatcherReason::RetiredCompleteUnmatched:
        capture->exact_identity?MatcherReason::MatchedNative:MatcherReason::MatchedWeak;
    SaveJob job;job.reserved=capture->Capacity();job.epoch=epoch;job.unmatched=unmatched;
    job.correlation=correlation;
    if(capture->association)job.heard=*capture->association;
    const auto metadata_generation=capture->association?capture->association->generation:0;
    const auto capture_id=capture->capture_token;
    const auto capture_epoch=capture->capture_epoch;
    const bool matched=!unmatched&&capture->association.has_value();
    const bool report_queued=LoggingEnabled()&&(capture->pending_notice_reported||capture->queue_wait_reported);
    if(history&&metadata_generation)job.metadata_counter=history->TakePending(metadata_generation);
    capture->publication_reserved=job.reserved;
    job.capture=std::move(capture);publishing_reserved.fetch_add(job.reserved);
    if(saves.Push(std::move(job))){
        if(report_queued) {
            char line[200];snprintf(line,sizeof(line),"state=queued capture=%llu epoch=%u metadata=%llu queue=%s",
                static_cast<unsigned long long>(capture_id),capture_epoch,static_cast<unsigned long long>(metadata_generation),
                unmatched?"unmatched":"named");
            try {LogEvent(LogKind::Notice,"recording",line);}catch(...) { /* The queue already owns the recording. */ }
        }
        if(DebugLoggingEnabled()||stream_dump::Enabled()) {
            char line[220];snprintf(line,sizeof(line),
                "capture_disposition capture=%llu epoch=%u metadata=%llu event=queued reason=%s",
                static_cast<unsigned long long>(capture_id),capture_epoch,
                static_cast<unsigned long long>(metadata_generation),unmatched?"unmatched-retention-expired":"matched-complete");
            DecisionLog(line);
        }
        if(diagnostic)LogMatcherSnapshot(*diagnostic,terminal);
        if(matched)recording_counters.matched.fetch_add(1,std::memory_order_relaxed);
        SetEvent(save_event);return true;
    }
    publishing_reserved.fetch_sub(job.reserved);capture=std::move(job.capture);capture->publication_reserved=0;
    if(!capture->queue_wait_reported) {
        LogRecordingStatus(*capture,"pending","publication-queue-full","full");
        TraceCaptureDisposition(*capture,"retained","publication-queue-full");capture->queue_wait_reported=true;
    }
    if(history)history->ReturnPending(metadata_generation,std::move(job.metadata_counter));
    return false;
}
// Some MP3 decoders never report EOF or get reused. A different, proven
// playback can corroborate their end, but only after frame and length checks.
static void CompleteSupersededMp3Captures(CaptureBuffers& buffers,double now) {
    const auto* current=buffers.history.Current();
    if(!current||!current->started||!current->bound_playback)return;
    for(auto item=buffers.active.begin();item!=buffers.active.end();) {
        auto found=item++;auto& capture=*found->second;
        if(!capture.mp3||!capture.exact_identity||!capture.association||capture.ambiguous||
           capture.mp3_source_staged||capture.mp3_pending_generation||capture.mp3_prior_uncertain||
           capture.association->generation==current->metadata.generation||capture.mp3_bound_duration<=0||
           capture.mp3_end_checked_bytes==capture.data.size())continue;
        capture.mp3_end_checked_bytes=capture.data.size();
        Mp3Info info;std::string error;
        const bool valid=InspectMp3Source(capture.data,info,error);
        // Same allowance as final MP3 validation, including encoder padding.
        const bool complete=valid&&std::fabs(info.Duration()-capture.mp3_bound_duration)<=mp3_duration_tolerance;
        if(DebugLoggingEnabled()||stream_dump::Enabled()) {
            char line[420];snprintf(line,sizeof(line),
                "mp3_end capture=%llu metadata=%llu successor=%llu bytes=%zu decision=%s source_duration_ms=%.3f expected_duration_ms=%.3f reader_reason=%s",
                static_cast<unsigned long long>(capture.capture_token),
                static_cast<unsigned long long>(capture.association->generation),
                static_cast<unsigned long long>(current->metadata.generation),capture.data.size(),
                complete?"complete-after-playback-successor":"retained",info.Duration()*1000,
                capture.mp3_bound_duration*1000,valid?(complete?"frames-and-duration-verified":"duration-mismatch"):error.c_str());
            DecisionLog(line);
        }
        if(complete)CompleteMp3Capture(found,buffers,now);
    }
}
static void ScheduleStreamPublications(CaptureBuffers& buffers,unsigned epoch,double now) {
    CaptureBudgetScope budget(buffers);
    const auto preferences=GetSettings();
    AssociateRetainedRecordings(buffers,preferences);
    CompleteSupersededMp3Captures(buffers,now);
    const auto starts=buffers.history.Starts();
    const auto max_queue=preferences.matcher_max_queue;
    const auto expired=[&](uint64_t start) {return starts>=start&&starts-start>=max_queue;};
    const auto retire_capture=[&](std::unique_ptr<Capture>& item,bool active) {
        auto& capture=*item;
        const RetiredMatchEvidence::Entry retired{capture.capture_token,capture.born,DeclaredCaptureDuration(capture)};
        if(!preferences.save_unmatched||CachedFinalValidation(capture)!=FinalCaptureValidation::Valid) {
            EmitMatcherSnapshot(capture,preferences.save_unmatched?MatcherReason::RetiredInvalid:MatcherReason::SaveUnmatchedDisabled);
            TraceCaptureDisposition(capture,"released",preferences.save_unmatched?
                "retention-expired-validation-rejected":"save-unmatched-disabled");
            if(active)TraceCaptureDiscard(capture,now);
        } else {
            const auto context=capture.capture_context;
            const auto capture_epoch=capture.capture_epoch;
            const bool discard_flac=active&&capture.lossless;
            if(!QueueRecording(item,epoch,true,UnmatchedCorrelation(capture,buffers),&buffers.history))return false;
            if(discard_flac)stream_dump::CaptureEvent(context,capture_epoch,0,"capture_discard",nullptr,0,now);
        }
        buffers.retired_evidence.RememberCapture(retired);
        return true;
    };
    // A completed bound stream can publish during playback. Prefetch, a pause,
    // and an unrelated active stream cannot veto its exact native identity.
    for(auto item=buffers.ready.begin();item!=buffers.ready.end();) {
        auto& capture=**item;
        if(capture.association&&!capture.exact_identity&&
           DurationMismatch(capture.Duration(),capture.association->media.duration,preferences.matcher_duration_ms)) {
            capture.fallback_ambiguous=true;
            capture.retention_reason="weak association contradicted by completed source duration";
            if(auto* entry=capture.matcher_snapshot.FindCandidate(capture.association->generation))
                entry->decision=MatcherReason::NotEvaluated;
            RecordMatcherDecision(capture,*capture.association,MatcherReason::DurationMismatch,false,true);
            EmitMatcherSnapshot(capture);
            ReportMatcher(capture,*capture.association,MatcherReport::Duration,"duration-mismatch");
        }
        if(capture.association&&UsableRecordingMetadata(capture.association->media)&&
           !capture.ambiguous&&(!capture.fallback_ambiguous||capture.exact_identity)&&
           CachedFinalValidation(capture)==FinalCaptureValidation::Valid) {
            if(QueueRecording(*item,epoch,false,{},&buffers.history)){item=buffers.ready.erase(item);continue;}
        } else if(expired(capture.retention_start)&&retire_capture(*item,false)) {
            item=buffers.ready.erase(item);continue;
        } else if(capture.mp3&&NoticeSourceComplete(capture)&&(capture.association||capture.native_notice.generation)) {
            ReportPendingRecording(capture,capture.ambiguous?"ownership-ambiguous":capture.mp3_source_staged?"source-staged":
                capture.association?"publication-eligibility-unconfirmed":"awaiting-verified-metadata");
        }
        ++item;
    }
    const auto retire=[&](auto& active) {
        for(auto item=active.begin();item!=active.end();) {
            if(expired(item->second->retention_start)&&retire_capture(item->second,true))
                item=active.erase(item);
            else ++item;
        }
    };
    retire(buffers.active);retire(buffers.ogg_active);
    if(const auto* current=buffers.history.Current();LoggingEnabled()&&current&&current->started)for(auto& item:buffers.active) {
        auto& capture=*item.second;
        if(capture.mp3&&capture.exact_identity&&capture.association&&capture.bytes&&
           capture.association->generation!=current->metadata.generation&&current->start_number>capture.retention_start)
            ReportPendingRecording(capture,"source-end-unconfirmed");
    }
    for(const auto& record:buffers.history.Records())
        if(expired(record.start_number)) {
            if(DebugLoggingEnabled()||stream_dump::Enabled()) {
                char line[240];snprintf(line,sizeof(line),
                    "metadata_disposition metadata=%llu event=pruned reason=retention-expired assigned=%d subsequent_starts=%llu threshold=%u",
                    static_cast<unsigned long long>(record.metadata.generation),record.assigned,
                    static_cast<unsigned long long>(starts-record.start_number),max_queue);DecisionLog(line);
            }
            ++buffers.matcher_pruned_metadata;
            if(!record.assigned)buffers.retired_evidence.RememberMetadata({record.metadata.generation,
                EstimatedPlaybackStart(record.metadata),record.metadata.media.duration});
        }
    buffers.history.Prune(max_queue);
}
struct MediaWarningState {double since=-1;bool reported=false;};
static void ReportMediaUnavailable(const CaptureBuffers& buffers,bool unavailable,
                                   const MediaDiagnostic& diagnostic,double now,MediaWarningState& warning) {
    // App state can settle just after the first decoder pages arrive. The delay
    // controls warning noise only; it never changes capture or listen state.
    if(!unavailable || ActiveInterstitialReason(diagnostic.reason) ||
       (buffers.active.empty()&&buffers.ogg_active.empty()) ||
       std::strcmp(diagnostic.reason,"client-buffering-transition")==0) {
        warning={};return;
    }
    if(warning.since<0){warning.since=now;return;}
    if(warning.reported || now-warning.since<3)return;
    warning.reported=true;
    const auto message=std::string("playback verification unavailable while audio is being captured; ")+MediaRecoveryHint(diagnostic);
    Log(LogKind::Warning,message.c_str());
}
static void ReconcilePcmObservation(CaptureBuffers& buffers,const MediaDiagnostic& diagnostic,double last_ready,double now) {
    const auto* reason=diagnostic.reason?diagnostic.reason:"unknown";
    const bool lost=ActiveInterstitialReason(reason)||!std::strcmp(reason,"remote-playback")||
        !std::strcmp(reason,"client-observation-loss")||!std::strcmp(reason,"client-observation-overflow");
    buffers.ForEachCapture([&](Capture& capture) {
        if(capture.mp3_timing!=1||capture.pcm_mode==Mp3Conversion::Off||capture.pcm_rejected)return;
        // Decoder output may precede the first Ready after an idle period.
        // Give each source its own bounded window; dropped control events
        // still invalidate conversion immediately.
        if(!lost&&now-std::max(last_ready,capture.born)<=3)return;
        char detail[160];snprintf(detail,sizeof(detail),"playback-observation-timeout (%s)",reason);
        RejectPcmConversion(capture,lost?reason:detail);
    });
}
static DWORD WINAPI Worker(LPVOID) {
    DumpWorkerLifetime dump_lifetime;
    ownership::DecoderOwnershipTracker ownership_tracker;
    CaptureBuffers buffers;buffers.ownership_tracker=&ownership_tracker;
    auto& ready=buffers.ready;
    uint64_t recording_generation=0; PlaybackSnapshotReader reader; Media current; PlaybackQualityTracker quality; std::string client_quality;
    uint64_t media_sequence=0;
    PlaybackDiagnostics diagnostics;
    MediaDiagnostic media_diagnostic;MediaDiagnosticReporter media_reporter;
    double last_media=Now(),minimum_media_time=last_media,next_timing=0;
    bool observer_started=false,media_unavailable=false;MediaWarningState media_warning;
    std::string ownership_playback_uri;
    uint64_t ownership_playback_token=0,ownership_listen_generation=0;
    unsigned generation=~0u,epoch=~0u; bool enabled=false;
    RecordingCounterValues last_counts;double counts_logged_at=0;
    const auto report_counts=[&](double now) {
        if(!DebugLoggingEnabled()||now-counts_logged_at<1)return;
        const auto counts=recording_counters.Snapshot();if(counts==last_counts)return;
        char line[440];snprintf(line,sizeof(line),
            "matcher-counts stream_push=%llu stream_pop=%llu metadata_push=%llu metadata_pop=%llu matched=%llu saved=%llu skipped=%llu unmatched=%llu stream_pending=%llu metadata_pending=%llu",
            static_cast<unsigned long long>(counts.stream_push),static_cast<unsigned long long>(counts.stream_pop),
            static_cast<unsigned long long>(counts.metadata_push),static_cast<unsigned long long>(counts.metadata_pop),
            static_cast<unsigned long long>(counts.matched),static_cast<unsigned long long>(counts.saved),
            static_cast<unsigned long long>(counts.skipped),static_cast<unsigned long long>(counts.unmatched),
            static_cast<unsigned long long>(counts.StreamPending()),static_cast<unsigned long long>(counts.MetadataPending()));
        Log(LogKind::Diagnostic,line);last_counts=counts;counts_logged_at=now;
    };
    try {
        const auto dump_preferences=GetSettings();
        if(dump_preferences.dump_streams&&!stream_dump::Start(FloggfyDataRoot(dump_preferences,dump_preferences.root).native()))
            LogEvent(LogKind::Warning,"warning","DumpStreams could not start");
        while(workers_running.load(std::memory_order_acquire)) {
            NoteCaptureProgress();
            double now=Now();
            report_counts(now);
            DrainTiming(now,next_timing);
            if(decoded_fallback_requested.exchange(false,std::memory_order_acq_rel)) {
                const auto reason=DecodedFallbackReason(decoded_fallback_reason.exchange(
                    unsigned(DecodedFallbackReason::None),std::memory_order_acq_rel));
                const char* detail="unknown";
                switch(reason) {
                    case DecodedFallbackReason::MissingSpan:detail="missing-span";break;
                    case DecodedFallbackReason::DecodedSpan:detail="decoded-span";break;
                    case DecodedFallbackReason::EncodedSpan:detail="encoded-span";break;
                    case DecodedFallbackReason::MissingOwner:detail="missing-owner";break;
                    case DecodedFallbackReason::OddSamples:detail="odd-samples";break;
                    case DecodedFallbackReason::UnsupportedSpeed:detail="unsupported-speed";break;
                    default:break;
                }
                SetCaptureAccelerationAvailable(false);
                SetCaptureSpeed(1);
                char message[128];snprintf(message,sizeof(message),
                    "decoded audio layout became invalid (%s); capture speed fell back to 1x",detail);
                Log(LogKind::Warning,message);
            }
            auto preferences=GetSettings();
            if(preferences.generation!=generation) {
                bool initial=generation==~0u;
                generation=preferences.generation;
                reader.SetWindowsFallback(preferences.windows_playback_fallback);
                output=preferences.root; memory_limit=size_t(preferences.max_buffered_mib)*1024*1024;
                const bool capture=preferences.downloads;
                if(capture!=enabled || initial || preferences.capture_epoch!=epoch) {
                    buffers.ForEachActiveCapture([&](Capture& c) {
                        buffers.RecordLostActive(&c,ownership::CaptureAbortReason::SettingsChange,true);
                    });
                    for(auto& c:ready)
                        if(!QueueReleaseAudit(*c,"capture settings changed",buffers.ownership_tracker))
                            CheckBeforeRelease(*c,"capture settings changed",buffers.ownership_tracker);
                    ResetCaptureBuffers(buffers,&ownership_tracker,preferences.capture_epoch,now);
                    recording_generation=0;current={};quality.ClearStreams();
                    last_media=minimum_media_time=now;media_unavailable=false;media_warning={};diagnostics.known=false;CancelFilenameChecks();
                    enabled=capture;
                    ownership_tracker.Reset(preferences.capture_epoch);
                    ResetPlaybackIdentityBridge();
                    ResetCaptureQueueLosses();
                    ResetDecoderInputs();
                    ownership_output_logged={};ownership_output_logged_count=ownership_output_logged_next=0;
                    ownership_playback_uri.clear();
                    ownership_playback_token=ownership_listen_generation=0;
                    LogEvent(LogKind::Activity,"capture",enabled ? "enabled" : "disabled");
                }
                epoch=preferences.capture_epoch;
            }
            if(!enabled && !quality_enabled.load(std::memory_order_relaxed)&&!stream_dump::Enabled()) {
                reader.Stop();observer_started=false;
                PublishPlaybackQuality({});
                PublishSongDestination(0,L"",{},false,0);
                Slot discard; while(Pop(discard)) {}
                DrainDecodedActivity(ownership_tracker,epoch);
                WaitForSingleObject(event,200); continue;
            }
            const auto queue_loss=TakeCaptureQueueLosses();
            if(ApplyCaptureQueueLosses(buffers,queue_loss,now)) {
                quality.ClearStreams();
                Log(LogKind::Failure,"capture queue loss scope overflowed; affected active streams invalidated");
            }
            Slot s;
            while(Pop(s)) {
                ProcessCaptureEvent(s,buffers,quality,quality_enabled.load(std::memory_order_relaxed),enabled,epoch);
                // Draining a continuously busy queue is still forward progress.
                NoteCaptureProgress();
                if(HookDiagnosticsEnabled())DrainTiming(Now(),next_timing);
            }
            DrainDecodedActivity(ownership_tracker,epoch);
            buffers.ForEachCapture([&](Capture& capture) {
                if(capture.mp3_timing!=1||capture.pcm_mode==Mp3Conversion::Off||capture.pcm_rejected)return;
                const auto binding=ownership_tracker.Binding(capture.capture_token);
                if(const auto* loss=PcmInputLossReason(capture))RejectPcmConversion(capture,loss);
                else if(capture.ambiguous||capture.fallback_ambiguous)
                    RejectPcmConversion(capture,"PCM-source-ambiguity");
                else if(binding.state==ownership::OwnershipState::Conflict||binding.state==ownership::OwnershipState::Invalidated)
                    RejectPcmConversion(capture,"PCM-ownership-conflict");
            });
            LogPlaybackIdentityMatch();
            // Start only the basic media observer. All COM/WinRT work stays on
            // its thread; this consumer only try-locks a bounded RAM snapshot.
            // A still-stopping observer must finish before another can start.
            if(!observer_started) observer_started=reader.Start();
            Media media;double observed_at=0;
            auto observation=observer_started?reader.TryRead(media,observed_at,media_sequence,&media_diagnostic):MediaRead::Pending;
            if(observation!=MediaRead::Pending && observed_at<minimum_media_time)
                observation=MediaRead::Pending; // Never reuse an earlier capture epoch.
            if(!observer_started){media_diagnostic.stage="observer-start";media_diagnostic.reason="thread-start-failed";}
            if(observation==MediaRead::Pending && Now()-last_media>3 && std::strcmp(media_diagnostic.stage,"ready")==0) {
                media_diagnostic.stage="snapshot-freshness";media_diagnostic.reason="no-fresh-observation";
            }
            if(DebugLoggingEnabled() && media_reporter.Due(media_diagnostic,Now()))Log(LogKind::Diagnostic,DescribeMediaDiagnostic(media_diagnostic).c_str());
            // A saved-file shortcut needs the current item, not a playable timeline.
            // Buffering/offline state must not erase a fresh descriptive identity.
            UpdateCurrentDestination(observation==MediaRead::Ready?&media:nullptr,
                current,observation==MediaRead::Failed || Now()-last_media>3,preferences);
            if(observation==MediaRead::Ready) {
                if(stream_dump::Enabled())stream_dump::Metadata(media.playback_instance,media.spotify_uri,Utf8(media.title),Utf8(media.artist),Utf8(media.album),media.duration,media.position,media.playing,observed_at);
                last_media=observed_at;media_unavailable=false;
                diagnostics.Observe(media,observed_at,media_sequence);
                QueueFilenameCheck(media,preferences);
                quality.Media(media.PlaybackKey(),media.title,media.position,media.duration,observed_at,
                              media.playing,media.playback_instance);
                client_quality=ReadClientPlaybackQuality(media);
                const auto playback_uri=media.spotify_uri;
                recording_generation=ObserveRecordingMetadata(std::move(media),buffers,current,observed_at);
                const auto playback_token=ownership_tracker.PlaybackToken(current.playback_instance);
                if(DebugLoggingEnabled()&&playback_token&&
                   (playback_token!=ownership_playback_token||playback_uri!=ownership_playback_uri||
                    recording_generation!=ownership_listen_generation)) {
                    char line[240];snprintf(line,sizeof(line),
                        "ownership event=playback instance=%llu uri_changed=%d listen_generation=%llu mono=%.3f",
                        static_cast<unsigned long long>(playback_token),
                        !ownership_playback_uri.empty()&&ownership_playback_uri!=playback_uri,
                        static_cast<unsigned long long>(recording_generation),observed_at);
                    Log(LogKind::Diagnostic,line);
                }
                ownership_playback_uri=playback_uri;ownership_playback_token=playback_token;
                ownership_listen_generation=recording_generation;
            } else if(observation==MediaRead::Transition) {
                if(media.explicit_control||media.prior_control||media.explicit_skip)
                    buffers.ForEachCapture([&](Capture& capture){
                        if(capture.mp3_timing==1)RejectPcmConversion(capture,"controlled-transition");
                    });
                // Buffering positions remain useful observations of timeline movement.
                // This diagnostic baseline never controls capture or matching.
                diagnostics.Observe(media,observed_at,media_sequence,"buffering");
                if(stream_dump::Enabled())stream_dump::Metadata(media.playback_instance,media.spotify_uri,Utf8(media.title),Utf8(media.artist),Utf8(media.album),media.duration,media.position,media.playing,observed_at,"buffering");
                ownership_tracker.ObserveTransition(media.playback_instance,media.spotify_uri,
                    observed_at,media.explicit_skip||media.explicit_control,media.natural_transition);
                const auto next_token=ownership_tracker.PlaybackToken(media.playback_instance);
                if(DebugLoggingEnabled()) {
                    char line[240];snprintf(line,sizeof(line),
                        "ownership event=transition from=%llu to=%llu explicit_skip=%d controlled=%d monitoring=%d natural=%d mono=%.3f",
                        static_cast<unsigned long long>(ownership_playback_token),
                        static_cast<unsigned long long>(next_token),media.explicit_skip,
                        media.explicit_control,media.control_monitoring,
                        media.natural_transition,observed_at);Log(LogKind::Diagnostic,line);
                }
                if(next_token)ownership_playback_token=next_token;
                media_unavailable=true;
            } else if(observation==MediaRead::Failed || Now()-last_media>3) {
                ReconcilePcmObservation(buffers,media_diagnostic,last_media,Now());
                if(!media_unavailable&&stream_dump::Enabled())stream_dump::Metadata(current.playback_instance,current.spotify_uri,Utf8(current.title),Utf8(current.artist),Utf8(current.album),current.duration,current.position,false,Now(),"unavailable");
                if(ActiveInterstitialReason(media_diagnostic.reason))
                    MarkUnidentifiedInterstitial(buffers,media_diagnostic.reason);
                // Absence of a fresh observation is not evidence of a skip,
                // seek, pause, ownership conflict, or lost audio. Preserve the
                // last proven stages. A later Ready snapshot must reconcile
                // actual position before any listen can complete.
                const auto gap_time=Now();
                quality.Media({},L"",0,0,gap_time);client_quality.clear();
                if(!media_unavailable){CancelFilenameChecks();Log(LogKind::Diagnostic,
                    "Spotify media snapshot unavailable or stale; prior capture and listen evidence retained");}
                media_unavailable=true;diagnostics.known=false;
            }
            LogOwnershipBindings(buffers);
            ReportMediaUnavailable(buffers,media_unavailable,media_diagnostic,Now(),media_warning);
            if(!enabled) {
                PublishPlaybackQuality(quality.Snapshot(client_quality));
                WaitForSingleObject(event,50);continue;
            }
            now=Now();
            // Menu settings may change concurrently with snapshot processing.
            // Apply that generation before considering any publication.
            if(GetSettings().generation!=generation) continue;
            ScheduleStreamPublications(buffers,epoch,now);
            PruneExcessCaptures(buffers,now);
            // Consume current matcher/retirement evidence before exposing details.
            const auto quality_snapshot=quality.Snapshot(client_quality);
            PublishPlaybackQuality(media_unavailable?quality_snapshot:
                BoundPlaybackQuality(buffers,current,recording_generation,quality_snapshot));
            WaitForSingleObject(event,50);
        }
    } catch(...) { Log(LogKind::Failure,"history worker stopped after an exception; playback remains with original parser"); }
    ReleaseCaptureBuffers(buffers);
    capture_progress_ms.store(0,std::memory_order_release);
    CancelFilenameChecks();
    reader.Stop(); // Nonblocking even if Windows is still servicing a COM call.
    PublishPlaybackQuality({});
    PublishSongDestination(0,L"",{},false,0);
    {
        ExclusiveSrw lock(audio_hook_lock);
        workers_running.store(false,std::memory_order_release);
        for(auto* hook:installed_audio_hooks)if(hook)MH_DisableHook(hook);
        installed_audio_hooks={};
        if(audio_init.State()==hooks::InitState::Active) {
            hooks::compatibility::Publish(hooks::compatibility::Hook::AudioCapture,hooks::compatibility::Status::Unsupported);
            hooks::compatibility::Publish(hooks::compatibility::Hook::PlaybackIdentity,hooks::compatibility::Status::Unsupported);
        }
        playback_identity_available.store(false,std::memory_order_release);
        SetCaptureAccelerationAvailable(false);
    }
    if(save_event)SetEvent(save_event);
    return 0;
}
}

void StartAudioHistory(HMODULE spotify_module,HMODULE proxy) {
    const auto now=static_cast<std::uint64_t>(GetTickCount64());
    if(!audio_init.TryBegin(now)) return;
    (void)proxy;
    auto preferences=GetSettings(); output=preferences.root;
    quality_enabled.store(preferences.menu,std::memory_order_relaxed);
    StartSongDestinationWorker(preferences.menu);
    if(output.empty()) { Log(LogKind::Failure,"save location unavailable; history initialization will retry"); audio_init.Retry(now); return; }
    auto* base=reinterpret_cast<unsigned char*>(spotify_module);
    auto* dos=reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    if(!base||dos->e_magic!=IMAGE_DOS_SIGNATURE||dos->e_lfanew<=0||dos->e_lfanew>4096) {
        audio_init.MarkUnsupported();return;
    }
    auto* nt=reinterpret_cast<IMAGE_NT_HEADERS64*>(base+dos->e_lfanew);
    if(nt->Signature!=IMAGE_NT_SIGNATURE||nt->FileHeader.Machine!=IMAGE_FILE_MACHINE_AMD64) {
        audio_init.MarkUnsupported();return;
    }
    spotify::DecodedOutputTarget decoded{};
    const auto discovery=spotify::DiscoverDecodedOutputTarget(base,nt->OptionalHeader.SizeOfImage,decoded);
    if(discovery!=spotify::DiscoveryResult::Found) {
        char message[220];snprintf(message,sizeof(message),
            "Spotify shared audio target discovery failed: %s; capture disabled",DiscoveryFailure(discovery));
        Log(LogKind::Failure,message);audio_init.MarkUnsupported();return;
    }
    decoded_sink_target=base+decoded.rva;
    auto* const playback_pump_target=base+decoded.caller_rva;
    playback_pump_decoder_offset=decoded.decoder_offset;
    auto release_resources=[] {
        if(event) { CloseHandle(event); event=nullptr; }
        if(save_event) { CloseHandle(save_event); save_event=nullptr; }
        if(queue) { HeapFree(GetProcessHeap(),0,queue); queue=nullptr; }
        head=tail=count=0;
        original_decoded_process=nullptr;decoded_sink_target=nullptr;
        original_playback_pump=nullptr;playback_pump_decoder_offset=0;
        ResetPlaybackIdentityBridge(true);
        ResetCaptureQueueLosses();
        ResetDecodedActivityQueue();
        ownership_output_logged={};ownership_output_logged_count=ownership_output_logged_next=0;
        decoded_accelerator.Reset();decoded_fallback_requested.store(false,std::memory_order_release);
        decoded_fallback_reason.store(unsigned(DecodedFallbackReason::None),std::memory_order_release);
        SetCaptureAccelerationAvailable(false);
    };
    save_event=CreateEventW(nullptr,FALSE,FALSE,nullptr);
    queue=static_cast<Slot*>(HeapAlloc(GetProcessHeap(),HEAP_ZERO_MEMORY,sizeof(Slot)*capacity));
    event=CreateEventW(nullptr,FALSE,FALSE,nullptr);
    if(!save_event || !queue || !event) {
        Log(LogKind::Failure,"audio queue resources unavailable; initialization will retry"); release_resources(); audio_init.Retry(now); return;
    }
    workers_running.store(true,std::memory_order_release);
    HANDLE publisher=CreateThread(nullptr,0,SaveWorker,nullptr,0,nullptr);
    if(!publisher) {
        workers_running.store(false,std::memory_order_release);
        Log(LogKind::Failure,"publication worker startup failed; initialization will retry"); release_resources(); audio_init.Retry(now); return;
    }
    SetThreadPriority(publisher,THREAD_PRIORITY_BELOW_NORMAL);
    HANDLE worker=CreateThread(nullptr,0,Worker,nullptr,0,nullptr);
    if(!worker) {
        workers_running.store(false,std::memory_order_release); SetEvent(save_event);
        const bool stopped=WaitForSingleObject(publisher,5000)==WAIT_OBJECT_0;CloseHandle(publisher);
        if(stopped) {Log(LogKind::Failure,"audio worker startup failed; initialization will retry");release_resources();audio_init.Retry(now);}
        else {Log(LogKind::Failure,"audio worker startup failed and publisher did not quiesce; state preserved");audio_init.MarkUnsupported();}
        return;
    }
    auto close_threads=[&] {CloseHandle(publisher);CloseHandle(worker);publisher=nullptr;worker=nullptr;};
    std::array<void*,2> created_targets{};unsigned created_count=0;
    auto rollback=[&] {
        hooks::RollbackStatus result;
        auto disabled=[](MH_STATUS value){return value==MH_OK||value==MH_ERROR_DISABLED||value==MH_ERROR_NOT_CREATED;};
        auto removed=[](MH_STATUS value){return value==MH_OK||value==MH_ERROR_NOT_CREATED;};
        for(unsigned i=0;i<created_count;i++)result.ObserveDisable(disabled(MH_DisableHook(created_targets[i])));
        for(unsigned waited=0;audio_callbacks.Active()&&waited<5000;++waited)Sleep(1);
        result.ObserveQuiescence(audio_callbacks.Active()==0);
        if(result.quiescent)for(unsigned i=0;i<created_count;i++)result.ObserveRemove(removed(MH_RemoveHook(created_targets[i])));
        if(!result.CanRelease()){close_threads();return false;}
        workers_running.store(false,std::memory_order_release);SetEvent(event);SetEvent(save_event);
        const bool worker_stopped=WaitForSingleObject(worker,5000)==WAIT_OBJECT_0;
        const bool publisher_stopped=WaitForSingleObject(publisher,5000)==WAIT_OBJECT_0;
        close_threads();
        if(!worker_stopped||!publisher_stopped)return false;
        release_resources();return true;
    };
    auto create_hook=[&](void* address,void* callback,void** trampoline) {
        MH_STATUS result=MH_CreateHook(address,callback,trampoline);
        if(result==MH_OK)created_targets[created_count++]=address;
        return result;
    };
    bool apply_attempted=false;
    const auto status=[&]() -> MH_STATUS {
        // Serialize activation with worker exit. Discovery alone conveys no
        // ownership, so failed preparation leaves shutdown's list empty.
        ExclusiveSrw lock(audio_hook_lock);
        if(!workers_running.load(std::memory_order_acquire))return MH_UNKNOWN;
        MH_STATUS status=MH_Initialize(); if(status==MH_ERROR_ALREADY_INITIALIZED) status=MH_OK;
        if(status==MH_OK)status=create_hook(decoded_sink_target,reinterpret_cast<void*>(DecodedSinkHook),
            reinterpret_cast<void**>(&original_decoded_process));
        if(status==MH_OK)status=MH_QueueEnableHook(decoded_sink_target);
        if(status==MH_OK&&playback_pump_target) {
            const auto first_optional=created_count;
            const auto optional=hooks::PrepareOptional(
                [&]{return create_hook(playback_pump_target,reinterpret_cast<void*>(PlaybackPumpHook),reinterpret_cast<void**>(&original_playback_pump))==MH_OK;},
                [&]{return MH_QueueEnableHook(playback_pump_target)==MH_OK;},
                [&]{const auto removed=MH_RemoveHook(playback_pump_target);if(removed!=MH_OK)status=removed;return removed==MH_OK;});
            if(optional!=hooks::OptionalPreparation::Ready) {
                if(optional==hooks::OptionalPreparation::Unavailable) {
                    created_count=first_optional;original_playback_pump=nullptr;
                    playback_pump_decoder_offset=0;
                }
                Log(LogKind::Diagnostic,"identity-bridge event=hook-unavailable; ordinary capture unchanged");
            }
        }
        if(status==MH_OK) {apply_attempted=true;status=MH_ApplyQueued();}
        if(status==MH_OK) {
            std::copy_n(created_targets.begin(),created_count,installed_audio_hooks.begin());
            playback_identity_available.store(created_count==2,std::memory_order_release);
            hooks::compatibility::Publish(hooks::compatibility::Hook::PlaybackIdentity,
                created_count==2?hooks::compatibility::Status::Active:hooks::compatibility::Status::Unsupported);
            SetCaptureAccelerationAvailable(true);
            audio_init.Activate();
        }
        return status;
    }();
    if(status!=MH_OK) {
        char message[200];snprintf(message,sizeof(message),"audio hook transaction status=%s apply_attempted=%d",MH_StatusToString(status),apply_attempted);Log(LogKind::Diagnostic,message);
        if(apply_attempted) {
            // MH_ApplyQueued may have published some detours before reporting a
            // failure. A thread can be between the detour entry and our C++
            // callback counter, so keep every trampoline and callback resource
            // alive for the process lifetime after disabling the hooks.
            for(unsigned i=0;i<created_count;i++) MH_DisableHook(created_targets[i]);
            workers_running.store(false,std::memory_order_release);SetEvent(event);SetEvent(save_event);
            WaitForSingleObject(worker,5000);WaitForSingleObject(publisher,5000);close_threads();
            Log(LogKind::Failure,"audio hook activation failed; disabled hook state preserved for callback safety");
            audio_init.MarkUnsupported();
        } else if(rollback()){Log(LogKind::Failure,"audio hook preparation failed; rollback complete; retry scheduled");audio_init.Retry(now);}
        else {Log(LogKind::Failure,"audio hook rollback incomplete; callback state preserved and retries disabled");audio_init.MarkUnsupported();}
        return;
    }
    close_threads();
    char message[96];snprintf(message,sizeof(message),"single audio capture hook active; selected speed=%ux",CaptureSpeed());
    Log(LogKind::Activity,message);
}
