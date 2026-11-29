#pragma once

#include <cstddef>
#include <cstdint>

namespace updates {

enum class DiscoveryResult : unsigned char {
    Found,
    InvalidImage,
    MissingTarget,
    AmbiguousTarget,
    InconsistentLayout,
};

struct Targets {
    std::uint32_t download=0;
    std::uint32_t ready=0;
};

DiscoveryResult DiscoverTargets(const std::uint8_t* mapped_image,
                                std::size_t available,
                                Targets& targets) noexcept;

} // namespace updates
