#pragma once
#include "mp3_options.h"
#include <windows.h>
#include <cstddef>
#include <cstdint>
#include <atomic>
#include <memory>
#include <string>
#include <vector>

namespace history {
Mp3EncodingSettings Mp3SettingsFor(Mp3Conversion mode,const Mp3EncodingSettings& settings) noexcept;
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
    bool Begin(Mp3Conversion mode,unsigned rate,const Mp3EncodingSettings& settings,std::string& error);
    bool Begin(Mp3Conversion mode,unsigned rate,unsigned quality,std::string& error) {
        Mp3EncodingSettings settings;settings.encoder_quality=quality;return Begin(mode,rate,settings,error);
    }
    bool Push(const float* stereo,std::size_t floats,std::size_t budget,std::string& error);
    bool Finish(std::uint64_t expected_frames,std::vector<std::uint8_t>& output,std::string& error);
    std::uint64_t Frames() const noexcept;
    std::size_t Capacity() const noexcept;
    std::size_t OutputCapacity() const noexcept;
    std::size_t OutputSize() const noexcept;
    static std::size_t InitialCapacity() noexcept;
};
}
