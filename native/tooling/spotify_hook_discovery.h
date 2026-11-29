#pragma once

#include <cstddef>
#include <cstdint>

namespace spotify {

enum class DiscoveryResult : unsigned char {
    Found,
    InvalidImage,
    MissingTarget,
    AmbiguousTarget,
    InconsistentLayout,
};

struct DecodedOutputTarget {
    std::uint32_t rva=0;
    std::uint32_t caller_rva=0;
    std::int32_t decoder_offset=0;
};
// Shared audio decoder dispatcher. Discovery validates the x64 unwind entry,
// codec virtual call and exact input/output span accounting before hooking it.
DiscoveryResult DiscoverDecodedOutputTarget(const std::uint8_t* mapped_image,
    std::size_t available,DecodedOutputTarget& target) noexcept;
// Optional Connect observation capability, independent of audio discovery.
// parser: unsigned char (*)(void* json_out,const void* native_string_in).
// Only the two verified return sites carry complete command JSON; another
// call in their owner parses the compressed envelope and must be ignored.
struct ConnectDecodeTargets {
    std::uint32_t parser=0,plain_return=0,decoded_return=0;
};
DiscoveryResult DiscoverConnectDecodeTargets(const std::uint8_t* mapped_image,
    std::size_t available,ConnectDecodeTargets& targets) noexcept;

} // namespace spotify
