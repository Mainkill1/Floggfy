#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace ownership {

bool NormalizeDecoderOwner(std::uintptr_t capture_context,
                           std::int32_t capture_to_decoder,
                           std::uintptr_t& owner) noexcept;

enum class DecoderCodec : std::uint8_t { Ogg, Flac, Aac, Mp3 };
enum class OwnershipState : std::uint8_t {
    AwaitingOutput,
    AwaitingPlaybackInstance,
    Bound,
    Conflict,
    Invalidated,
};
enum class OwnershipReason : std::uint8_t {
    CaptureBegan,
    DecodedOutputObserved,
    PlaybackStageBound,
    CaptureAborted,
    InvalidCaptureBegin,
    InvalidCompletion,
    OwnerReplaced,
    PlaybackReplaced,
    OwnerUnavailable,
    InvalidDecodedRange,
    DecodedOrderRegression,
    DecodedBeforeCapture,
    AmbiguousDecoderLifetime,
    AmbiguousSuccessor,
    PlaybackOrderRegression,
    CausalOrderAmbiguous,
    ObservationLost,
    MissingCapture,
};
const char* OwnershipReasonName(OwnershipReason reason) noexcept;
enum class CaptureAbortReason : std::uint8_t {
    DecoderError,
    InvalidData,
    Reinitialized,
    MemoryLimit,
    QueueLoss,
    SettingsChange,
    Timeout,
    Shutdown,
};
enum class ObservationLoss : std::uint8_t {
    DecodedQueue,
    CaptureQueue,
    Media,
    Epoch,
};

struct DecodedActivity {
    std::uintptr_t owner=0;
    std::uint64_t calls=0;
    std::uint64_t produced_floats=0;
    std::uint64_t consumed_bytes=0;
    std::uint64_t kept_floats=0;
    double first=0;
    double last=0;
    unsigned epoch=0;
    std::uint64_t sequence=0;
    // Inclusive end of a coalesced callback range; zero means sequence.
    std::uint64_t last_sequence=0;
};

struct OwnershipBinding {
    std::uint64_t capture_token=0;
    std::uint64_t owner_token=0;
    std::uint64_t playback_token=0;
    std::uint64_t listen_generation=0;
    OwnershipState state=OwnershipState::AwaitingOutput;
    OwnershipReason reason=OwnershipReason::CaptureBegan;
};

struct DecoderConflictEvidence {
    DecodedActivity activity{};
    std::array<std::uint64_t,32> captures{};
    unsigned count=0;
};

class DecoderOwnershipTracker {
public:
    std::uint64_t BeginCapture(DecoderCodec codec,std::uintptr_t owner,
                               std::uint32_t stream,double time,unsigned epoch,
                               std::uint64_t producer_sequence=0);
    void CompleteCapture(std::uint64_t capture_token,double time,
                         std::uint64_t producer_sequence=0);
    void AbortCapture(std::uint64_t capture_token,CaptureAbortReason reason);
    void ObserveDecoded(const DecodedActivity& activity);
    bool BindCapture(std::uint64_t capture_token,const std::string& playback_id,
                     const std::string& uri,std::uint64_t listen_generation,
                     double observed);
    bool BindCaptureExact(std::uint64_t capture_token,const std::string& playback_id,
                          const std::string& uri,std::uint64_t listen_generation,
                          double observed,bool source_complete=false,
                          const char** rejection_reason=nullptr,
                          std::uint64_t mp3_rewind_predecessor=0);
    void ObservePlayback(const std::string& playback_id,const std::string& uri,
                         std::uint64_t listen_generation,double observed);
    void ObserveTransition(const std::string& playback_id,const std::string& uri,
                           double transition_time,bool explicit_skip,
                           bool natural_transition);
    bool ReconsiderAmbiguousSuccessor(std::uint64_t capture_token) noexcept;
    void ObservationLost(ObservationLoss source,double time);
    void Reset(unsigned epoch);
    OwnershipBinding Binding(std::uint64_t capture_token) const;
    const DecoderConflictEvidence* ConflictEvidence(std::uint64_t capture_token) const noexcept;
    std::uint64_t OwnerToken(std::uintptr_t owner) const noexcept;
    std::uint64_t PlaybackToken(const std::string& playback_id) const noexcept;

private:
    static constexpr std::size_t kCaptureCapacity=32;
    static constexpr std::size_t kOwnerCapacity=16;
    static constexpr std::size_t kPlaybackCapacity=16;

    struct CaptureRecord {
        std::uint64_t token=0;
        std::uint64_t sequence=0;
        std::uintptr_t owner=0;
        std::uint64_t owner_token=0;
        std::uint32_t stream=0;
        DecoderCodec codec=DecoderCodec::Ogg;
        OwnershipState state=OwnershipState::AwaitingOutput;
        OwnershipReason reason=OwnershipReason::CaptureBegan;
        double begun=0;
        double first_output=0;
        double last_output=0;
        double completed_at=0;
        std::uint64_t begun_sequence=0;
        std::uint64_t completed_sequence=0;
        unsigned epoch=0;
        std::uint64_t playback_token=0;
        std::uint64_t listen_generation=0;
        std::uint64_t ambiguity_group=0;
        bool active=false;
        bool complete=false;
        bool clean_restart_abort=false;
        DecoderConflictEvidence conflict_evidence{};
    };
    struct OwnerRecord {
        std::uintptr_t owner=0;
        std::uint64_t token=0;
        std::uint64_t sequence=0;
        double first=0;
        double last=0;
        unsigned epoch=0;
    };
    struct PlaybackRecord {
        std::string id;
        std::string uri;
        std::uint64_t token=0;
        std::uint64_t sequence=0;
        std::uint64_t listen_generation=0;
        std::uint64_t bound_capture=0;
        double first_observed=0;
        double observed=0;
        bool successor_transition=false;
    };

    CaptureRecord* FindCapture(std::uint64_t token) noexcept;
    const CaptureRecord* FindCapture(std::uint64_t token) const noexcept;
    OwnerRecord* FindOwner(std::uintptr_t owner) noexcept;
    PlaybackRecord* FindPlayback(const std::string& id) noexcept;
    PlaybackRecord* FindPlayback(std::uint64_t token) noexcept;
    OwnerRecord& EnsureOwner(std::uintptr_t owner,unsigned epoch);
    PlaybackRecord& EnsurePlayback(const std::string& id,const std::string& uri,
                                   std::uint64_t generation,double observed);
    void InvalidateOwner(std::uintptr_t owner,OwnershipReason reason) noexcept;
    void InvalidatePlayback(std::uint64_t playback,OwnershipReason reason) noexcept;
    void Conflict(CaptureRecord& capture,OwnershipReason reason) noexcept;
    void ConflictSuccessors(CaptureRecord* first,CaptureRecord* second,
                            CaptureRecord* third=nullptr) noexcept;
    void CommitBinding(CaptureRecord& capture,PlaybackRecord& playback) noexcept;
    void TryBind(CaptureRecord& capture,PlaybackRecord& playback,double observed) noexcept;
    void ObservePlaybackImpl(const std::string& playback_id,const std::string& uri,
                             std::uint64_t listen_generation,double observed,
                             bool successor_transition);

    std::array<CaptureRecord,kCaptureCapacity> captures_{};
    std::array<OwnerRecord,kOwnerCapacity> owners_{};
    std::array<PlaybackRecord,kPlaybackCapacity> playbacks_{};
    std::uint64_t next_capture_=1;
    std::uint64_t next_owner_=1;
    std::uint64_t next_playback_=1;
    std::uint64_t next_ambiguity_=1;
    std::uint64_t sequence_=1;
    std::uint64_t current_capture_=0;
    std::uint64_t pending_capture_=0;
    std::uint64_t current_playback_=0;
    std::uint64_t latest_playback_=0;
    unsigned epoch_=0;
};

} // namespace ownership
