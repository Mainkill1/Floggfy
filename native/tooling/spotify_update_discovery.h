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

// A DLL is visible through GetModuleHandle before the Windows loader has
// necessarily replaced raw 32-bit import RVAs with callable 64-bit pointers.
// Suspending threads for hook installation during that window is unsafe.
bool MappedImportsReady(const std::uint8_t* mapped_image,
                        std::size_t available) noexcept;

DiscoveryResult DiscoverTargets(const std::uint8_t* mapped_image,
                                std::size_t available,
                                Targets& targets) noexcept;

} // namespace updates
