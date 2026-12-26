#pragma once
#include <cstdint>
#include <vector>
#include <mutex>
namespace history {
enum class VorbisHeadersResult { Valid, Invalid, Unsupported, ResourceFailure };
// Upstream rebuilds a shared CRC table while opening. Serialize opening and
// frame decoding against the same lock, including header-only validation.
std::mutex& VorbisDecoderMutex() noexcept;
// Parse identification and setup with the pinned Vorbis implementation. This
// validates supported headers only: it does not decode audio packets. Bounded
// resource/unsupported-format failures never count as validated headers.
VorbisHeadersResult ValidateVorbisHeaders(const std::vector<uint8_t>& identification,
                                         const std::vector<uint8_t>& setup) noexcept;
}
