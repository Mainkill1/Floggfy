#pragma once
#include "library_layout.h"
#include "mp3_options.h"
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace history {
enum class Mp3TranscodeResult { Complete,Unsupported,Invalid,MemoryDenied,Cancelled };
struct Mp3TranscodeGuard {
    void* context=nullptr;
    // Incremental increases in the conversion's working-memory high-water mark.
    // The caller already owns/charges source and releases the reservation after
    // this call, retaining the returned output's capacity when successful.
    bool (*reserve)(void*,std::size_t extra)=nullptr;
    bool (*current)(void*)=nullptr;
};
Mp3TranscodeResult TranscodeMp3(const std::vector<std::uint8_t>& source,const Quality& quality,
    std::uint64_t expected_frames,const Mp3EncodingSettings& settings,std::vector<std::uint8_t>& output,
    const Mp3TranscodeGuard& guard,std::string& error);
}
