#pragma once
#include <windows.h>
#include <cstddef>
#include <cstdint>
#include <atomic>
#include <memory>
#include <string>
#include <vector>

namespace history {
// ABR varies frame bitrates toward the selected average; CBR uses one bitrate.
enum class Mp3Conversion : unsigned { Off, Abr256, Abr320, Cbr256, Cbr320 };
bool InitializeMp3Encoder(HMODULE owner) noexcept;
inline std::atomic<bool> mp3_encoder_available{false};
inline bool Mp3EncoderAvailable() noexcept {return mp3_encoder_available.load(std::memory_order_acquire);}
class Mp3Encoder {
    struct State;
    std::unique_ptr<State> state_;
public:
    Mp3Encoder();
    ~Mp3Encoder();
    Mp3Encoder(const Mp3Encoder&)=delete;
    Mp3Encoder& operator=(const Mp3Encoder&)=delete;
    bool Begin(Mp3Conversion mode,unsigned rate,unsigned quality,std::string& error);
    bool Push(const float* stereo,std::size_t floats,std::size_t budget,std::string& error);
    bool Finish(std::uint64_t expected_frames,std::vector<std::uint8_t>& output,std::string& error);
    std::uint64_t Frames() const noexcept;
    std::size_t Capacity() const noexcept;
    static std::size_t InitialCapacity() noexcept;
};
}
