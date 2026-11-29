#include "spotify_hook_discovery.h"

#include <algorithm>
#include <cstring>
#include <limits>

namespace spotify {
namespace {

constexpr std::uint32_t kExecutable = 0x20000000;
constexpr std::size_t kSectionSize = 40;
constexpr std::size_t kRuntimeFunctionSize = 12;

constexpr std::uint8_t kOggPageSeek[] = {
    0x0f,0xb6,0x47,0x1a,0x8d,0x48,0x1b,0x3b,0xe9,0x0f,0x8c,0x1e,0x01,
    0x00,0x00,0x33,0xd2,0x85,0xc0,0x74,0x20,0x44,0x8b,0x43,0x1c,
};
constexpr std::uint8_t kFormatSniff[] = {
    0x48,0x89,0x55,0x88,0x4c,0x8b,0xf9,0xc7,0x44,0x24,0x3c,0x4f,0x67,
    0x67,0x53,0xc7,0x44,0x24,0x40,0x53,0x70,0x41,0x43,0x66,0xc7,0x44,
    0x24,0x38,0x49,0x44,0xc6,0x44,0x24,0x3a,0x33,0xc7,0x44,0x24,0x44,
    0x66,0x74,0x79,0x70,0xc7,0x44,0x24,0x48,0x66,0x4c,0x61,0x43,0xc7,
    0x44,0x24,0x4c,0x52,0x49,0x46,0x46,0xc7,0x44,0x24,0x50,0x57,0x41,
    0x56,0x45,
};
constexpr std::uint8_t kFlacInit[] = {
    0x48,0x8b,0x57,0x20,0x48,0x89,0x47,0x20,0x48,0x85,0xd2,0x74,0x0a,
    0x48,0x8b,0x47,0x18,0x48,0x8b,0xcf,0xff,
};
constexpr std::uint8_t kFlacRead[] = {
    0x4c,0x8d,0x41,0x10,0x40,0x38,0x79,0x38,0x74,0x09,0x49,0x8b,0x48,
    0x08,0x49,0x2b,0x08,0xeb,0x1e,0x49,0x8b,0x48,0x20,0x49,0x3b,0x48,
    0x18,0x72,0x06,0x49,0x2b,0x48,0x18,
};
constexpr std::uint8_t kFlacFrame[] = {
    0x83,0x7a,0x08,0x02,0x75,0x64,0x48,0x39,0x41,0x08,0x74,0x5e,0x49,
    0x39,0x00,0x74,0x59,0x49,0x39,0x40,0x08,0x74,0x53,0x83,0x7a,0x10,
    0x10,0x74,0x06,0x83,0x7a,0x10,0x18,0x75,0x47,
};
constexpr std::uint8_t kFlacError[] = {
    0x48,0x8b,0xd9,0x48,0x63,0xfa,0x75,0x2b,0x85,0xd2,0x75,0x27,
};

struct Pattern {
    TargetKind kind;
    const std::uint8_t* bytes;
    std::size_t size;
    std::uint32_t minimum_function_size;
    std::uint32_t maximum_function_size;
};

constexpr Pattern kPatterns[] = {
    {TargetKind::OggPageSeek, kOggPageSeek, sizeof(kOggPageSeek), 0x140, 0x300},
    {TargetKind::FormatSniff, kFormatSniff, sizeof(kFormatSniff), 0x800, 0x1000},
    {TargetKind::FlacInit, kFlacInit, sizeof(kFlacInit), 0x180, 0x400},
    {TargetKind::FlacRead, kFlacRead, sizeof(kFlacRead), 0xa0, 0x200},
    {TargetKind::FlacFrame, kFlacFrame, sizeof(kFlacFrame), 0x80, 0x200},
    {TargetKind::FlacError, kFlacError, sizeof(kFlacError), 0x60, 0x200},
};

// Spotify 1.3.11 rebuilt the same codec functions with different register
// allocation and stack slots. Keep the prior anchors for older clients, then
// try these independently audited anchors. FindTarget still resolves the
// containing .pdata entry and Consistent still validates the complete layout.
constexpr std::uint8_t kCurrentOggPageSeek[] = {
    0x0f,0xb6,0x47,0x1a,0x8d,0x50,0x1b,0x3b,0xea,0x0f,0x8c,0x20,0x01,
    0x00,0x00,0x45,0x33,0xc0,0x84,0xc0,0x74,0x1f,0x44,0x8b,0x4b,0x1c,
};
constexpr std::uint8_t kCurrentFormatSniff[] = {
    0xc7,0x44,0x24,0x34,0x4f,0x67,0x67,0x53,0xc7,0x44,0x24,0x38,0x53,
    0x70,0x41,0x43,0x66,0xc7,0x44,0x24,0x30,0x49,0x44,0xc6,0x44,0x24,
    0x32,0x33,0xc7,0x44,0x24,0x3c,0x66,0x74,0x79,0x70,0xc7,0x44,0x24,
    0x40,0x66,0x4c,0x61,0x43,0xc7,0x44,0x24,0x44,0x52,0x49,0x46,0x46,
    0xc7,0x44,0x24,0x48,0x57,0x41,0x56,0x45,
};
constexpr std::uint8_t kCurrentFlacInit[] = {
    0x48,0x8b,0x96,0xd8,0x00,0x00,0x00,0x48,0x89,0x86,0xd8,0x00,0x00,
    0x00,0x48,0x85,0xd2,0x74,0x0a,0x48,0x8b,0xcf,0xff,0x96,0xd0,0x00,
    0x00,0x00,
};
constexpr std::uint8_t kCurrentFlacRead[] = {
    0x4c,0x8d,0x41,0x10,0x45,0x84,0xc9,0x74,0x09,0x48,0x8b,0x49,0x18,
    0x49,0x2b,0x08,0xeb,0x1b,0x48,0x8b,0x49,0x30,0x48,0x3b,0x0a,0x72,
    0x05,0x48,0x2b,0x0a,
};
constexpr std::uint8_t kCurrentFlacFrame[] = {
    0x48,0x8b,0xf9,0x38,0x81,0xb1,0x00,0x00,0x00,0x75,0x72,0x38,0x81,
    0x84,0x00,0x00,0x00,0x74,0x6a,0x83,0x7a,0x08,0x02,0x75,0x64,0x48,
    0x39,0x41,0x08,0x74,0x5e,0x49,0x39,0x00,0x74,0x59,0x49,0x39,0x40,
    0x08,
};
constexpr std::uint8_t kCurrentFlacError[] = {
    0x0f,0xb6,0x81,0xb0,0x00,0x00,0x00,0x48,0x8b,0xd9,0x48,0x63,0xfa,
    0x0b,0xc7,0x75,0x25,
};
constexpr Pattern kCurrentPatterns[] = {
    {TargetKind::OggPageSeek, kCurrentOggPageSeek, sizeof(kCurrentOggPageSeek), 0x140, 0x300},
    {TargetKind::FormatSniff, kCurrentFormatSniff, sizeof(kCurrentFormatSniff), 0x800, 0x1000},
    {TargetKind::FlacInit, kCurrentFlacInit, sizeof(kCurrentFlacInit), 0x180, 0x400},
    {TargetKind::FlacRead, kCurrentFlacRead, sizeof(kCurrentFlacRead), 0xa0, 0x200},
    {TargetKind::FlacFrame, kCurrentFlacFrame, sizeof(kCurrentFlacFrame), 0x80, 0x200},
    {TargetKind::FlacError, kCurrentFlacError, sizeof(kCurrentFlacError), 0x60, 0x200},
};
static_assert(std::size(kPatterns) == std::size(kCurrentPatterns));

template<class T>
bool Read(const std::uint8_t* image, std::size_t size, std::size_t offset,
          T& value) noexcept {
    if (offset > size || sizeof(T) > size - offset) return false;
    std::memcpy(&value, image + offset, sizeof(T));
    return true;
}

bool Range(std::size_t size, std::size_t offset, std::size_t length) noexcept {
    return offset <= size && length <= size - offset;
}

struct Image {
    const std::uint8_t* base = nullptr;
    std::size_t available = 0;
    std::uint32_t image_size = 0;
    std::size_t sections = 0;
    std::uint16_t section_count = 0;
    std::uint32_t exceptions = 0;
    std::uint32_t exception_size = 0;
};

bool ParseImage(const std::uint8_t* base, std::size_t available,
                Image& image) noexcept {
    if (!base || available < 0x40) return false;
    std::uint16_t dos = 0, machine = 0, optional_size = 0, magic = 0;
    std::uint32_t nt = 0, signature = 0, directory_count = 0;
    if (!Read(base, available, 0, dos) || dos != 0x5a4d ||
        !Read(base, available, 0x3c, nt) || nt > 0x100000 ||
        !Read(base, available, nt, signature) || signature != 0x00004550 ||
        !Read(base, available, nt + 4, machine) || machine != 0x8664 ||
        !Read(base, available, nt + 6, image.section_count) || !image.section_count ||
        !Read(base, available, nt + 20, optional_size) || optional_size < 240 ||
        !Read(base, available, nt + 24, magic) || magic != 0x20b ||
        !Read(base, available, nt + 24 + 56, image.image_size) ||
        !image.image_size || image.image_size > available ||
        !Read(base, available, nt + 24 + 108, directory_count) ||
        directory_count <= 3 ||
        !Read(base, available, nt + 24 + 112 + 3 * 8, image.exceptions) ||
        !Read(base, available, nt + 24 + 112 + 3 * 8 + 4, image.exception_size))
        return false;
    image.sections = std::size_t{nt} + 24 + optional_size;
    image.base = base;
    image.available = available;
    return Range(available, image.sections,
                 std::size_t{image.section_count} * kSectionSize) &&
           image.exception_size >= kRuntimeFunctionSize &&
           image.exception_size % kRuntimeFunctionSize == 0 &&
           Range(image.image_size, image.exceptions, image.exception_size);
}

bool ExecutableRange(const Image& image, std::uint32_t rva,
                     std::size_t length) noexcept {
    const std::uint64_t finish = std::uint64_t{rva} + length;
    for (std::uint16_t index = 0; index < image.section_count; ++index) {
        const std::size_t section = image.sections + std::size_t{index} * kSectionSize;
        std::uint32_t virtual_size = 0, virtual_address = 0, raw_size = 0, flags = 0;
        if (!Read(image.base, image.available, section + 8, virtual_size) ||
            !Read(image.base, image.available, section + 12, virtual_address) ||
            !Read(image.base, image.available, section + 16, raw_size) ||
            !Read(image.base, image.available, section + 36, flags)) return false;
        const std::uint64_t end = std::uint64_t{virtual_address} +
                                  std::max(virtual_size, raw_size);
        if ((flags & kExecutable) && rva >= virtual_address && finish <= end &&
            finish <= image.image_size) return true;
    }
    return false;
}

bool RuntimeFunction(const Image& image, std::uint32_t instruction,
                     std::size_t length, std::uint32_t& begin,
                     std::uint32_t& end) noexcept {
    const std::size_t count = image.exception_size / kRuntimeFunctionSize;
    std::size_t low = 0, high = count;
    while (low < high) {
        const std::size_t middle = low + (high - low) / 2;
        std::uint32_t candidate = 0;
        if (!Read(image.base, image.available,
                  image.exceptions + middle * kRuntimeFunctionSize, candidate)) return false;
        if (candidate <= instruction) low = middle + 1; else high = middle;
    }
    if (!low) return false;
    const std::size_t entry = image.exceptions + (low - 1) * kRuntimeFunctionSize;
    if (!Read(image.base, image.available, entry, begin) ||
        !Read(image.base, image.available, entry + 4, end) ||
        begin >= end || instruction < begin ||
        std::uint64_t{instruction} + length > end ||
        !ExecutableRange(image, begin, end - begin)) return false;
    return true;
}

DiscoveryResult FindTarget(const Image& image, const Pattern& pattern,
                           HookTarget& target) noexcept {
    std::uint32_t function = 0;
    bool found = false;
    for (std::uint16_t index = 0; index < image.section_count; ++index) {
        const std::size_t section = image.sections + std::size_t{index} * kSectionSize;
        std::uint32_t virtual_size = 0, virtual_address = 0, raw_size = 0, flags = 0;
        if (!Read(image.base, image.available, section + 8, virtual_size) ||
            !Read(image.base, image.available, section + 12, virtual_address) ||
            !Read(image.base, image.available, section + 16, raw_size) ||
            !Read(image.base, image.available, section + 36, flags))
            return DiscoveryResult::InvalidImage;
        if (!(flags & kExecutable) || virtual_address >= image.image_size) continue;
        const std::size_t extent = std::min<std::size_t>(
            std::max(virtual_size, raw_size), image.image_size - virtual_address);
        if (extent < pattern.size) continue;
        const std::uint8_t* const section_start = image.base + virtual_address;
        const std::uint8_t* cursor = section_start;
        const std::uint8_t* const finish = cursor + extent - pattern.size + 1;
        while (cursor < finish) {
            const void* next = std::memchr(cursor, pattern.bytes[0],
                                           static_cast<std::size_t>(finish - cursor));
            if (!next) break;
            cursor = static_cast<const std::uint8_t*>(next);
            if (std::memcmp(cursor, pattern.bytes, pattern.size) == 0) {
                const std::uint32_t hit = virtual_address +
                    static_cast<std::uint32_t>(cursor - section_start);
                std::uint32_t begin = 0, end = 0;
                if (RuntimeFunction(image, hit, pattern.size, begin, end) &&
                    end - begin >= pattern.minimum_function_size &&
                    end - begin <= pattern.maximum_function_size) {
                    if (found && function != begin)
                        return DiscoveryResult::AmbiguousTarget;
                    found = true;
                    function = begin;
                }
            }
            ++cursor;
        }
    }
    if (!found) return DiscoveryResult::MissingTarget;
    target = HookTarget{pattern.kind, function};
    return DiscoveryResult::Found;
}

DiscoveryResult FindAlternativeTarget(const Image& image,const Pattern& legacy,
                                      const Pattern& current,HookTarget& target) noexcept {
    HookTarget first{},second{};
    const auto legacy_result=FindTarget(image,legacy,first);
    if(legacy_result!=DiscoveryResult::Found&&legacy_result!=DiscoveryResult::MissingTarget)
        return legacy_result;
    const auto current_result=FindTarget(image,current,second);
    if(current_result!=DiscoveryResult::Found&&current_result!=DiscoveryResult::MissingTarget)
        return current_result;
    if(legacy_result==DiscoveryResult::Found&&current_result==DiscoveryResult::Found&&
       first.rva!=second.rva)return DiscoveryResult::AmbiguousTarget;
    if(legacy_result==DiscoveryResult::Found){target=first;return DiscoveryResult::Found;}
    if(current_result==DiscoveryResult::Found){target=second;return DiscoveryResult::Found;}
    return DiscoveryResult::MissingTarget;
}

bool Gap(std::uint32_t lower, std::uint32_t upper,
         std::uint32_t minimum, std::uint32_t maximum) noexcept {
    return upper > lower && upper - lower >= minimum && upper - lower <= maximum;
}

bool Consistent(const HookTargets& targets) noexcept {
    const auto error = TargetRva(targets, TargetKind::FlacError);
    const auto init = TargetRva(targets, TargetKind::FlacInit);
    const auto read = TargetRva(targets, TargetKind::FlacRead);
    const auto frame = TargetRva(targets, TargetKind::FlacFrame);
    const auto sniff = TargetRva(targets, TargetKind::FormatSniff);
    const auto ogg = TargetRva(targets, TargetKind::OggPageSeek);
    return Gap(error, init, 0x400, 0x800) &&
           Gap(init, read, 0x500, 0xa00) &&
           Gap(read, frame, 0x200, 0x600) &&
           Gap(frame, sniff, 0x3000, 0x10000) &&
           Gap(sniff, ogg, 0x10000, 0x40000);
}

bool DirectBranch(const Image& image,std::uint32_t at,std::uint8_t opcode,
                  std::uint32_t& target) noexcept {
    std::int32_t displacement=0;
    if(!Range(image.image_size,at,5)||image.base[at]!=opcode||
       !Read(image.base,image.image_size,at+1,displacement))return false;
    const auto destination=std::int64_t(at)+5+displacement;
    if(destination<0||destination>=image.image_size)return false;
    target=std::uint32_t(destination);return true;
}

bool PointerRva(const Image& image,std::size_t at,std::uint32_t& rva) noexcept {
    std::uint64_t pointer=0;
    if(!Read(image.base,image.available,at,pointer))return false;
    const auto base=reinterpret_cast<std::uintptr_t>(image.base);
    if(pointer<base||pointer-base>=image.image_size)return false;
    rva=std::uint32_t(pointer-base);return true;
}

DiscoveryResult UniqueVtableSlot(const Image& image,unsigned slot,std::uint32_t target,
                                 std::uint32_t& table) noexcept {
    bool found=false;table=0;const auto base=reinterpret_cast<std::uintptr_t>(image.base);
    for(std::uint16_t index=0;index<image.section_count;++index) {
        const auto section=image.sections+std::size_t(index)*kSectionSize;
        std::uint32_t virtual_size=0,virtual_address=0,raw_size=0,flags=0;
        if(!Read(image.base,image.available,section+8,virtual_size)||
           !Read(image.base,image.available,section+12,virtual_address)||
           !Read(image.base,image.available,section+16,raw_size)||
           !Read(image.base,image.available,section+36,flags))return DiscoveryResult::InvalidImage;
        if((flags&kExecutable)||virtual_address>=image.image_size)continue;
        const auto extent=std::min<std::size_t>(std::max(virtual_size,raw_size),image.image_size-virtual_address);
        const auto bytes=(std::size_t(slot)+1)*sizeof(std::uint64_t);
        if(extent<bytes)continue;
        for(std::size_t offset=0;offset+bytes<=extent;offset+=alignof(std::uint64_t)) {
            std::uint64_t pointer=0;
            if(!Read(image.base,image.available,virtual_address+offset+slot*8,pointer))
                return DiscoveryResult::InvalidImage;
            if(pointer!=base+target)continue;
            const auto candidate=virtual_address+std::uint32_t(offset);
            if(found&&table!=candidate)return DiscoveryResult::AmbiguousTarget;
            found=true;table=candidate;
        }
    }
    return found?DiscoveryResult::Found:DiscoveryResult::MissingTarget;
}

bool UniqueContextThunk(const Image& image,const std::uint8_t move[3],
                        std::uint32_t target) noexcept {
    unsigned found=0;
    for(std::uint16_t index=0;index<image.section_count;++index) {
        const auto section=image.sections+std::size_t(index)*kSectionSize;
        std::uint32_t virtual_size=0,virtual_address=0,raw_size=0,flags=0;
        if(!Read(image.base,image.available,section+8,virtual_size)||
           !Read(image.base,image.available,section+12,virtual_address)||
           !Read(image.base,image.available,section+16,raw_size)||
           !Read(image.base,image.available,section+36,flags))return false;
        if(!(flags&kExecutable)||virtual_address>=image.image_size)continue;
        const auto extent=std::min<std::size_t>(std::max(virtual_size,raw_size),image.image_size-virtual_address);
        for(std::size_t offset=0;offset+8<=extent;++offset) {
            const auto at=virtual_address+std::uint32_t(offset);
            if(std::memcmp(image.base+at,move,3)||image.base[at+3]!=0xe9)continue;
            std::uint32_t destination=0;
            if(DirectBranch(image,at+3,0xe9,destination)&&destination==target)++found;
        }
    }
    return found==1;
}

} // namespace

DiscoveryResult DiscoverHookTargets(const std::uint8_t* mapped_image,
                                    std::size_t available,
                                    HookTargets& targets) noexcept {
    targets = {};
    Image image{};
    if (!ParseImage(mapped_image, available, image))
        return DiscoveryResult::InvalidImage;
    for (std::size_t index = 0; index < std::size(kPatterns); ++index) {
        const auto result=FindAlternativeTarget(image,kPatterns[index],kCurrentPatterns[index],
                                                targets.entries[index]);
        if (result != DiscoveryResult::Found) {
            targets = {};
            return result;
        }
    }
    if (!Consistent(targets)) {
        targets = {};
        return DiscoveryResult::InconsistentLayout;
    }
    return DiscoveryResult::Found;
}

std::uint32_t TargetRva(const HookTargets& targets, TargetKind kind) noexcept {
    for (const auto& target : targets.entries)
        if (target.kind == kind) return target.rva;
    return 0;
}

DiscoveryResult DiscoverAacHookTargets(const std::uint8_t* mapped_image,
    std::size_t available,AacHookTargets& targets) noexcept {
    targets={};Image image{};
    if(!ParseImage(mapped_image,available,image))return DiscoveryResult::InvalidImage;
    // SpacReader constructor and incremental compressed-input method. Resolve
    // function starts through x64 unwind metadata, then cross-check the vtable.
    static constexpr std::uint8_t initialize[]={
        0x66,0x89,0xb7,0x38,0x01,0x00,0x00,0x88,0x9f,0x3a,0x01,0x00,0x00,
        0x40,0x88,0xb7,0x3b,0x01,0x00,0x00};
    static constexpr std::uint8_t push[]={
        0x4c,0x8b,0xea,0x48,0x8b,0xf9,0x4d,0x8b,0x38,0x4d,0x8b,0x60,0x08,
        0x4d,0x03,0xe7,0x45,0x33,0xf6,0x83,0xce,0xff,0x44,0x39,0x77,0x58};
    HookTarget ctor{},feed{};
    auto result=FindTarget(image,{TargetKind::AacInitialize,initialize,sizeof(initialize),0xc0,0x180},ctor);
    if(result!=DiscoveryResult::Found)return result;
    static constexpr std::uint8_t current_push[]={
        0x4c,0x8b,0xea,0x48,0x8b,0xf9,0x4d,0x8b,0x38,0x4d,0x8b,0x60,0x08,
        0x4d,0x03,0xe7,0x4c,0x8d,0x71,0x20,0x33,0xf6,0x39,0x77,0x58};
    result=FindAlternativeTarget(image,
        {TargetKind::AacPush,push,sizeof(push),0x400,0x650},
        {TargetKind::AacPush,current_push,sizeof(current_push),0x400,0x650},feed);
    if(result!=DiscoveryResult::Found)return result;
    // Audited constructor prefix: lea rax,[rip+vtable]; mov [rcx],rax.
    const std::uint8_t lea[]={0x48,0x8d,0x05};
    const std::uint8_t store[]={0x48,0x89,0x01};
    if(!Range(available,ctor.rva+0x14,10) ||
       std::memcmp(mapped_image+ctor.rva+0x14,lea,sizeof(lea)) ||
       std::memcmp(mapped_image+ctor.rva+0x1b,store,sizeof(store)))return DiscoveryResult::InconsistentLayout;
    std::int32_t relative=0;
    if(!Read(mapped_image,available,ctor.rva+0x17,relative))return DiscoveryResult::InvalidImage;
    const auto table=std::int64_t(ctor.rva)+0x1b+relative;
    if(table<0 || !Range(image.image_size,std::size_t(table),24))return DiscoveryResult::InconsistentLayout;
    std::uint64_t destroy_pointer=0,push_pointer=0;
    if(!Read(mapped_image,available,std::size_t(table),destroy_pointer) ||
       !Read(mapped_image,available,std::size_t(table)+16,push_pointer))return DiscoveryResult::InvalidImage;
    const auto base=reinterpret_cast<std::uintptr_t>(mapped_image);
    if(push_pointer!=base+feed.rva || destroy_pointer<base || destroy_pointer-base>=image.image_size)
        return DiscoveryResult::InconsistentLayout;
    const auto destroy=std::uint32_t(destroy_pointer-base);
    std::uint32_t begin=0,end=0;
    if(!RuntimeFunction(image,destroy,1,begin,end) || begin!=destroy || end-begin<0x20 || end-begin>0x100)
        return DiscoveryResult::InconsistentLayout;
    targets={ctor.rva,feed.rva,destroy};return DiscoveryResult::Found;
}

DiscoveryResult DiscoverDecodedOutputTarget(const std::uint8_t* mapped_image,
    std::size_t available,DecodedOutputTarget& target) noexcept {
    target={};Image image{};
    if(!ParseImage(mapped_image,available,image))return DiscoveryResult::InvalidImage;
    // Shared x64 decoder dispatcher in the supported client. It calls the
    // codec-specific virtual decoder once, then advances both the float output
    // span and compressed input span by the counts returned from that call.
    // Hooking this wrapper preserves ownership and lets the detour shorten only
    // the already-decoded output span after compressed input was consumed.
    static constexpr std::uint8_t prefix[]={
        0x4c,0x8b,0xdc,0x49,0x89,0x5b,0x18,0x49,0x89,0x73,0x20,0x57,
        0x48,0x83,0xec,0x40,0x49,0x8b,0x40,0x08,0x49,0x8b,0xf1,0x49,
        0x89,0x43,0x08,0x49,0x8b,0xd8};
    static constexpr std::uint8_t current_prefix[]={
        0x4c,0x8b,0xdc,0x49,0x89,0x5b,0x18,0x49,0x89,0x73,0x20,0x57,
        0x48,0x83,0xec,0x40,0x49,0x8b,0x40,0x08,0x49,0x8b,0xf1,0x4c,
        0x8b,0x11,0x49,0x8b,0xd8};
    static constexpr std::uint8_t decode[]={
        0x41,0xff,0xd2,0x48,0x8b,0x4c,0x24,0x50,0x48,0x29,0x4b,0x08,
        0x48,0x8d,0x04,0x8d,0x00,0x00,0x00,0x00};
    static constexpr std::uint8_t finish[]={
        0x48,0x01,0x03,0x48,0x8b,0x44,0x24,0x58,0x48,0x01,0x06,
        0x48,0x29,0x46,0x08,0x48,0x8b,0xc7};
    static constexpr std::uint8_t current_decode[]={
        0x41,0xff,0x52,0x08,0x48,0x8b,0x4c,0x24,0x50,0x48,0x29,0x4b,
        0x08,0x48,0x8d,0x04,0x8d,0x00,0x00,0x00,0x00};
    HookTarget found{};
    const Pattern legacy_pattern{TargetKind::DecodedOutput,prefix,sizeof(prefix),0x80,0xa0};
    const Pattern current_pattern{TargetKind::DecodedOutput,current_prefix,sizeof(current_prefix),0x80,0xa0};
    const auto result=FindAlternativeTarget(image,legacy_pattern,current_pattern,found);
    if(result!=DiscoveryResult::Found)return result;
    const bool current=Range(image.image_size,found.rva,sizeof(current_prefix))&&
        !std::memcmp(image.base+found.rva,current_prefix,sizeof(current_prefix));
    const auto decode_offset=current?0x4a:0x4e;
    const auto finish_offset=current?0x5f:0x62;
    const auto* decode_bytes=current?current_decode:decode;
    const auto decode_size=current?sizeof(current_decode):sizeof(decode);
    if(!Range(image.image_size,found.rva,current?sizeof(current_prefix):sizeof(prefix))||
       std::memcmp(image.base+found.rva,current?current_prefix:prefix,
                   current?sizeof(current_prefix):sizeof(prefix))||
       !Range(image.image_size,found.rva+decode_offset,decode_size)||
       std::memcmp(image.base+found.rva+decode_offset,decode_bytes,decode_size)||
       !Range(image.image_size,found.rva+finish_offset,sizeof(finish))||
       std::memcmp(image.base+found.rva+finish_offset,finish,sizeof(finish)))
        return DiscoveryResult::InconsistentLayout;
    // Validate the owning playback pump's stereo-frame accounting and direct
    // dispatcher call. Float counts are divided by two before frame accounting.
    static constexpr std::uint8_t stereo[]={0x48,0x8b,0x53,0x20,0x48,0xd1,0xea,0x48,0x8b,0x01,0xff,0x90,0xc8,0x00,0x00,0x00};
    static constexpr std::uint8_t current_stereo[]={0x48,0x8b,0x57,0x20,0x48,0xd1,0xea,0x48,0x8b,0x01,0xff,0x90,0xc8,0x00,0x00,0x00};
    HookTarget caller{};
    const auto caller_result=FindAlternativeTarget(image,
        {TargetKind::DecodedOutput,stereo,sizeof(stereo),0x600,0x800},
        {TargetKind::DecodedOutput,current_stereo,sizeof(current_stereo),0x600,0x800},caller);
    if(caller_result!=DiscoveryResult::Found)return caller_result;
    const auto call=caller.rva+(current?0x29f:0x2c9);
    const auto stereo_offset=current?0x455:0x48c;
    std::int32_t relative=0;
    std::int8_t decoder_offset=0;
    if(!Range(image.image_size,call-4,4)||
       (image.base[call-4]!=0x48&&image.base[call-4]!=0x49)||
       image.base[call-3]!=0x8b||image.base[call-2]!=0x4e||
       !Read(image.base,image.image_size,call-1,decoder_offset)||decoder_offset<=0||
       !Range(image.image_size,call,5)||image.base[call]!=0xe8||
       !Read(image.base,image.image_size,call+1,relative)||
       std::int64_t(call)+5+relative!=found.rva||
       !Range(image.image_size,caller.rva+stereo_offset,sizeof(stereo))||
       std::memcmp(image.base+caller.rva+stereo_offset,current?current_stereo:stereo,sizeof(stereo)))
        return DiscoveryResult::InconsistentLayout;
    target={found.rva,caller.rva,decoder_offset};return DiscoveryResult::Found;
}

DiscoveryResult DiscoverDecoderOwnershipLayout(const std::uint8_t* mapped_image,
    std::size_t available,DecoderOwnershipLayout& layout) noexcept {
    layout={};Image image{};
    if(!ParseImage(mapped_image,available,image))return DiscoveryResult::InvalidImage;
    HookTargets capture{};
    auto result=DiscoverHookTargets(mapped_image,available,capture);
    if(result!=DiscoveryResult::Found)return result;
    DecodedOutputTarget decoded{};
    result=DiscoverDecodedOutputTarget(mapped_image,available,decoded);
    if(result!=DiscoveryResult::Found)return result;

    // The Ogg virtual decoder owns an embedded parser. That parser supplies an
    // embedded sync object to the page wrapper, which forwards it unchanged to
    // the existing capture target. Extract both LEA displacements rather than
    // accepting a version-specific aggregate constant.
    static constexpr std::uint8_t ogg_decoder_prefix[]={
        0x48,0x8b,0xc4,0x48,0x89,0x58,0x08,0x48,0x89,0x70,0x10,0x48,0x89,
        0x78,0x20,0x4c,0x89,0x40,0x18,0x55,0x41,0x54,0x41,0x55,0x41,0x56,
        0x41,0x57,0x48,0x8b,0xec,0x48,0x81,0xec,0x80,0x00,0x00,0x00,
        0x4d,0x8b,0xe1,0x48,0x8b,0xfa,0x48,0x8b,0xf1};
    HookTarget ogg_decoder{};
    static constexpr std::uint8_t current_ogg_prefix[]={
        0x4c,0x89,0x44,0x24,0x18,0x55,0x53,0x56,0x57,0x41,0x54,0x41,0x55,
        0x41,0x56,0x41,0x57,0x48,0x8b,0xec,0x48,0x83,0xec,0x68,
        0x4d,0x8b,0xf9,0x48,0x8b,0xfa,0x48,0x8b,0xf1};
    result=FindAlternativeTarget(image,
        {TargetKind::DecodedOutput,ogg_decoder_prefix,sizeof(ogg_decoder_prefix),0x200,0x400},
        {TargetKind::DecodedOutput,current_ogg_prefix,sizeof(current_ogg_prefix),0x200,0x400},ogg_decoder);
    if(result!=DiscoveryResult::Found)return result;
    const bool current=!std::memcmp(image.base+ogg_decoder.rva,current_ogg_prefix,sizeof(current_ogg_prefix));
    std::uint32_t parser_offset=0,parser=0,sync_offset=0,wrapper=0;
    if(current) {
        // RCX is the decoder; RAX receives its embedded parser. Both the first
        // iteration and loop-back pass decoder+18h to the same parser call.
        if(!Range(image.image_size,ogg_decoder.rva+0x160,9)||
           std::memcmp(image.base+ogg_decoder.rva+0x60,"\x48\x8d\x41\x18",4)||
           std::memcmp(image.base+ogg_decoder.rva+0x77,"\x48\x8b\xc8\x48\x8d\x55\xb8",7)||
           std::memcmp(image.base+ogg_decoder.rva+0x160,"\x48\x8d\x4e\x18",4)||
           !DirectBranch(image,ogg_decoder.rva+0x7e,0xe8,parser))
            return DiscoveryResult::InconsistentLayout;
        parser_offset=image.base[ogg_decoder.rva+0x63];
    } else {
    static constexpr std::uint8_t outer_link[]={0x48,0x8d,0x55,0xb8,0x48,0x8d,0x4e};
    if(!Range(image.image_size,ogg_decoder.rva+0x178,13)||
       std::memcmp(image.base+ogg_decoder.rva+0x178,outer_link,sizeof(outer_link)))
        return DiscoveryResult::InconsistentLayout;
    parser_offset=image.base[ogg_decoder.rva+0x17f];
    if(!parser_offset||!DirectBranch(image,ogg_decoder.rva+0x180,0xe8,parser))
        return DiscoveryResult::InconsistentLayout;
    }
    std::uint32_t parser_begin=0,parser_end=0;
    if(!RuntimeFunction(image,parser,1,parser_begin,parser_end)||parser_begin!=parser||
       parser_end-parser_begin<0x300||parser_end-parser_begin>0x600)
        return DiscoveryResult::InconsistentLayout;
    if(current) {
        // R12 retains parser+380h (page output), while RCX receives parser+70h
        // (sync context). The page wrapper forwards that context unchanged.
        if(!Range(image.image_size,parser+0x49,17)||
           std::memcmp(image.base+parser+0x33,"\x4c\x8d\xa1\x80\x03\x00\x00",7)||
           std::memcmp(image.base+parser+0x4f,"\x48\x8d\x41\x70\x49\x8b\xd4\x48\x8b\xc8",10)||
           !DirectBranch(image,parser+0x59,0xe8,wrapper))return DiscoveryResult::InconsistentLayout;
        sync_offset=image.base[parser+0x52];
    } else {
    static constexpr std::uint8_t parser_link[]={
        0x48,0x8d,0x99,0x80,0x03,0x00,0x00,0x48,0x8d,0x41};
    if(!Range(image.image_size,parser+0x2c,22)||
       std::memcmp(image.base+parser+0x2c,parser_link,sizeof(parser_link))||
       std::memcmp(image.base+parser+0x37,"\x48\x8b\xd3\x48\x8b\xc8",6))
        return DiscoveryResult::InconsistentLayout;
    sync_offset=image.base[parser+0x36];
    if(!sync_offset||!DirectBranch(image,parser+0x3d,0xe8,wrapper))
        return DiscoveryResult::InconsistentLayout;
    }
    std::uint32_t wrapper_begin=0,wrapper_end=0;
    if(!RuntimeFunction(image,wrapper,1,wrapper_begin,wrapper_end)||wrapper_begin!=wrapper||
       wrapper_end-wrapper_begin<0x40||wrapper_end-wrapper_begin>0x80)
        return DiscoveryResult::InconsistentLayout;
    static constexpr std::uint8_t wrapper_prefix[]={0x48,0x89,0x5c,0x24,0x08,0x57,0x48,0x83,0xec,0x20};
    static constexpr std::uint8_t wrapper_save_context[]={0x48,0x8b,0xd9};
    static constexpr std::uint8_t wrapper_forward_context[]={0x48,0x8b,0xd7,0x48,0x8b,0xcb};
    std::uint32_t page=0;
    if(std::memcmp(image.base+wrapper,wrapper_prefix,sizeof(wrapper_prefix))||
       std::memcmp(image.base+wrapper+0x11,wrapper_save_context,sizeof(wrapper_save_context))||
       std::memcmp(image.base+wrapper+0x2b,wrapper_forward_context,sizeof(wrapper_forward_context))||
       !DirectBranch(image,wrapper+0x31,0xe8,page)||
       page!=TargetRva(capture,TargetKind::OggPageSeek))
        return DiscoveryResult::InconsistentLayout;
    std::uint32_t ogg_table=0,ogg_destroy=0;
    result=UniqueVtableSlot(image,1,ogg_decoder.rva,ogg_table);
    if(result!=DiscoveryResult::Found)return result;
    if(!PointerRva(image,ogg_table,ogg_destroy)||!ExecutableRange(image,ogg_destroy,1))
        return DiscoveryResult::InconsistentLayout;
    const auto ogg_total=std::uint32_t(parser_offset)+std::uint32_t(sync_offset);
    if(ogg_total>0x1000||ogg_total>std::uint32_t(std::numeric_limits<std::int32_t>::max()))
        return DiscoveryResult::InconsistentLayout;

    // FLAC's vtable slot zero initializes the same object whose slot one is
    // dispatched by the shared wrapper. Its callback thunks restore the client
    // data pointer into RCX before entering our existing hook targets.
    const auto flac_init=TargetRva(capture,TargetKind::FlacInit);
    std::uint32_t flac_table=0,flac_decode=0;
    result=UniqueVtableSlot(image,0,flac_init,flac_table);
    if(result!=DiscoveryResult::Found)return result;
    if(!PointerRva(image,flac_table+8,flac_decode)||!ExecutableRange(image,flac_decode,1))
        return DiscoveryResult::InconsistentLayout;
    std::uint32_t decode_begin=0,decode_end=0;
    if(!RuntimeFunction(image,flac_decode,1,decode_begin,decode_end)||decode_begin!=flac_decode||
       !Range(image.image_size,flac_init+(current?0x142:0x13c),5)||
       std::memcmp(image.base+flac_init+0x2f,"\x48\x8b\xf1",3)||
       std::memcmp(image.base+flac_init+(current?0x142:0x13c),"\x48\x89\x74\x24\x48",5))
        return DiscoveryResult::InconsistentLayout;
    static constexpr std::uint8_t r9_to_rcx[]={0x49,0x8b,0xc9};
    static constexpr std::uint8_t r8_to_rcx[]={0x49,0x8b,0xc8};
    if(!UniqueContextThunk(image,r9_to_rcx,TargetRva(capture,TargetKind::FlacRead))||
       !UniqueContextThunk(image,r9_to_rcx,TargetRva(capture,TargetKind::FlacFrame))||
       !UniqueContextThunk(image,r8_to_rcx,TargetRva(capture,TargetKind::FlacError)))
        return DiscoveryResult::InconsistentLayout;

    layout.decoded_output=decoded.rva;
    layout.ogg_capture_to_decoder=-std::int32_t(ogg_total);
    layout.flac_capture_to_decoder=0;

    // AAC's compressed SpacReader is not the object dispatched by the shared
    // decoder wrapper on the audited client. Do not infer ownership from its
    // unrelated vtable; a future relationship needs its own proven call chain.
    layout.aac_capture_to_decoder=0;layout.aac_verified=false;
    return DiscoveryResult::Found;
}

namespace {
template<std::size_t N> bool ConnectBytes(const Image& image,std::uint32_t at,
                                        const std::uint8_t (&bytes)[N]) noexcept {
    return Range(image.image_size,at,N)&&!std::memcmp(image.base+at,bytes,N);
}
bool ConnectCall(const Image& image,std::uint32_t at,std::uint32_t owner_begin,
                 std::uint32_t owner_end,std::uint32_t& target,bool require_entry=true) noexcept {
    if(at<owner_begin || at>=owner_end || owner_end-at<5 || image.base[at]!=0xe8)return false;
    std::int32_t displacement=0;
    if(!Read(image.base,image.image_size,at+1,displacement))return false;
    const auto destination=std::int64_t(at)+5+displacement;
    if(destination<0 || destination>=image.image_size)return false;
    target=std::uint32_t(destination);
    if(!require_entry)return ExecutableRange(image,target,1);
    std::uint32_t begin=0,end=0;
    return RuntimeFunction(image,target,1,begin,end)&&begin==target;
}
bool ConnectInflaterConstructor(const Image& image,std::uint32_t at) noexcept {
    // Audited leaf constructor has no .pdata entry. Its complete body only
    // installs the native vtable/sink and clears state, then returns this.
    static constexpr std::uint8_t lea[]={0x48,0x8d,0x05};
    static constexpr std::uint8_t tail[]={0x48,0x89,0x51,0x08,0x48,0x89,0x01,0x48,0x8b,0xc1,
        0x48,0xc7,0x41,0x10,0x00,0x00,0x00,0x00,0xc3};
    std::int32_t displacement=0;
    if(!ExecutableRange(image,at,26)||!ConnectBytes(image,at,lea)||!ConnectBytes(image,at+7,tail)||
       !Read(image.base,image.image_size,at+3,displacement))return false;
    const auto table=std::int64_t(at)+7+displacement;
    return table>=0&&Range(image.image_size,std::size_t(table),8);
}
bool ConnectLiteral(const Image& image,std::uint32_t at,const char* text) noexcept {
    if(!Range(image.image_size,at,7))return false;
    const auto* p=image.base+at;
    // RIP-relative LEA, any destination register; never scan raw pointer values.
    if((p[0]!=0x48&&p[0]!=0x4c)||p[1]!=0x8d||(p[2]&0xc7)!=0x05)return false;
    std::int32_t displacement=0;Read(image.base,image.image_size,at+3,displacement);
    const auto literal=std::int64_t(at)+7+displacement;
    const auto length=std::strlen(text)+1;
    return literal>=0&&Range(image.image_size,std::size_t(literal),length)&&
        !std::memcmp(image.base+literal,text,length);
}
bool ConnectHasLiteral(const Image& image,std::uint32_t begin,std::uint32_t end,const char* text) noexcept {
    for(auto at=begin;end-at>=7;++at)if(ConnectLiteral(image,at,text))return true;
    return false;
}
// This is the audited const-string adapter, not a speculative C++ JSON ABI.
// It reads size/capacity, selects SSO data, builds a borrowed pointer/length
// view, calls the lower parser, and returns AL without destroying the input.
bool ConnectStringAdapter(const Image& image,std::uint32_t wrapper) noexcept {
    static constexpr std::uint8_t prefix[]={
        0x48,0x83,0xec,0x38,0x48,0x83,0x7a,0x18,0x0f,0x48,0x8b,0xc2,0x76,0x03,
        0x48,0x8b,0x02,0x48,0x89,0x44,0x24,0x20,0x48,0x8b,0x42,0x10,0x48,0x8d,0x54,0x24,0x20,
        0x48,0x89,0x44,0x24,0x28};
    static constexpr std::uint8_t suffix[]={0x48,0x83,0xc4,0x38,0xc3};
    std::uint32_t begin=0,end=0,lower=0;
    return RuntimeFunction(image,wrapper,46,begin,end)&&begin==wrapper&&end-wrapper==46&&
        ConnectBytes(image,wrapper,prefix)&&ConnectBytes(image,wrapper+41,suffix)&&
        ConnectCall(image,wrapper+36,begin,end,lower)&&lower!=wrapper;
}

constexpr std::uint32_t kConnectCallSize = 5;
constexpr std::uint32_t kConnectLiteralInstructionSize = 7;
constexpr std::uint32_t kConnectMinimumCommandSize = 0x400;
constexpr std::uint32_t kConnectMaximumCommandSize = 0x1000;

struct ConnectCommandFunction {
    std::uint32_t begin = 0;
    std::uint32_t end = 0;
};

struct ConnectParserCalls {
    std::uint32_t decoded = 0;
    std::uint32_t plain = 0;
    std::uint32_t wrapper = 0;
};

enum class ConnectAbi : unsigned char { Legacy, Current };

DiscoveryResult FindConnectCommandFunction(const Image& image,
                                           ConnectCommandFunction& command) noexcept {
    unsigned anchors = 0;
    // Runtime entries bound every scan and establish the actual function owner.
    // No allocations, imports, storage probes or production RVAs are involved.
    for (std::size_t i = 0; i < image.exception_size / kRuntimeFunctionSize; ++i) {
        std::uint32_t begin = 0, end = 0;
        Read(image.base, image.image_size, image.exceptions + i * kRuntimeFunctionSize, begin);
        Read(image.base, image.image_size, image.exceptions + i * kRuntimeFunctionSize + 4, end);
        if (begin >= end || !ExecutableRange(image, begin, end - begin)) continue;
        for (auto at = begin; end - at >= kConnectLiteralInstructionSize; ++at) {
            if (!ConnectLiteral(image, at, "Received player command: %s")) continue;
            // Count references, including multiple references in the same owner.
            if (++anchors > 1) return DiscoveryResult::AmbiguousTarget;
            command = {begin, end};
        }
    }
    return anchors ? DiscoveryResult::Found : DiscoveryResult::MissingTarget;
}

bool VerifyConnectCommandInput(const Image& image,const ConnectCommandFunction& command,
                               ConnectAbi abi) noexcept {
    const auto owner = command.begin;
    const auto finish = command.end;
    if (finish - owner < kConnectMinimumCommandSize ||
        finish - owner > kConnectMaximumCommandSize ||
        !ConnectHasLiteral(image, owner, finish, "sent_by_device_id") ||
        !ConnectHasLiteral(image, owner, finish, "Unable to parse connect player command:\n%s"))
        return false;

    // mov rsi,rdx; mov rdi,rcx saves the input separately from the output.
    static constexpr std::uint8_t input_save[] = {0x48,0x8b,0xf2,0x48,0x8b,0xf9};
    static constexpr std::uint8_t current_input_save[] = {0x48,0x8b,0xda,0x48,0x8b,0xf1};
    // mov rcx,rdx; call compression_check; mov rdx,[rsi+20h].
    // The final load obtains the native body string from the saved input.
    static constexpr std::uint8_t input_body[] = {0x48,0x8b,0xca};
    static constexpr std::uint8_t body_load[] = {0x48,0x8b,0x56,0x20};
    static constexpr std::uint8_t current_input_body[] = {0x48,0x8b,0xcb};
    static constexpr std::uint8_t current_body_load[] = {0x48,0x8b,0x53,0x20};
    constexpr std::uint32_t kCompressionCheckOffset = 3;
    constexpr std::uint32_t kBodyLoadOffset = 8;
    constexpr std::uint32_t kBodySequenceSize = 12;
    bool input = false, body = false;
    for (auto at = owner; at < finish; ++at) {
        if ((abi==ConnectAbi::Legacy&&ConnectBytes(image,at,input_save))||
            (abi==ConnectAbi::Current&&ConnectBytes(image,at,current_input_save))) input=true;
        std::uint32_t compression_check = 0;
        const bool body_arguments=abi==ConnectAbi::Legacy?ConnectBytes(image,at,input_body):
            ConnectBytes(image,at,current_input_body);
        const bool body_result=abi==ConnectAbi::Legacy?ConnectBytes(image,at+kBodyLoadOffset,body_load):
            ConnectBytes(image,at+kBodyLoadOffset,current_body_load);
        if (finish-at>=kBodySequenceSize&&body_arguments&&
            ConnectCall(image,at+kCompressionCheckOffset,owner,finish,compression_check)&&body_result) body=true;
    }
    return input && body;
}

bool VerifyConnectParserCalls(const Image& image, const ConnectCommandFunction& command,
                              ConnectAbi abi,ConnectParserCalls& calls) noexcept {
    const auto owner = command.begin;
    const auto finish = command.end;
    // lea rdx,[rbp-78h]; lea rcx,[rsp+48h] supplies decoded string/output locals.
    static constexpr std::uint8_t decoded[] = {0x48,0x8d,0x55,0x88,0x48,0x8d,0x4c,0x24,0x48};
    static constexpr std::uint8_t current_decoded[] = {0x48,0x8d,0x55,0xd8,0x48,0x8d,0x4c,0x24,0x38};
    // Complete-command parses share [rsp+48h]; the envelope uses [rbp-30h].
    static constexpr std::uint8_t complete[] = {0x48,0x8d,0x4c,0x24,0x48};
    static constexpr std::uint8_t envelope[] = {0x48,0x8d,0x4d,0xd0};
    static constexpr std::uint8_t current_complete[] = {0x48,0x8d,0x4c,0x24,0x38};
    static constexpr std::uint8_t current_envelope[] = {0x48,0x8d,0x4d,0xf8};
    static constexpr std::uint8_t test[] = {0x84,0xc0}; // test al,al checks parser success.
    constexpr std::uint32_t kDecodedCallOffset = 9;
    constexpr std::uint32_t kDecodedTestOffset = 14;
    constexpr std::uint32_t kDecodedSequenceSize = 16;
    constexpr std::uint32_t kCompleteArgumentSize = 5;
    constexpr std::uint32_t kEnvelopeArgumentSize = 4;
    constexpr std::uint32_t kCallAndTestSize = 7;
    unsigned decoded_count = 0, complete_count = 0;
    for (auto at = owner; finish - at >= kDecodedSequenceSize; ++at) {
        std::uint32_t target = 0;
        const bool arguments=abi==ConnectAbi::Legacy?ConnectBytes(image,at,decoded):
            ConnectBytes(image,at,current_decoded);
        if (arguments &&
            ConnectCall(image, at + kDecodedCallOffset, owner, finish, target) &&
            ConnectBytes(image, at + kDecodedTestOffset, test)) {
            if (++decoded_count > 1) return false;
            calls.decoded = at + kDecodedCallOffset;
            calls.wrapper = target;
        }
    }
    if (decoded_count != 1 || !ConnectStringAdapter(image, calls.wrapper)) return false;
    unsigned envelope_count = 0, total_calls = 0;
    for (auto at = owner; finish - at >= kConnectCallSize; ++at) {
        std::uint32_t target = 0;
        if (!ConnectCall(image, at, owner, finish, target) || target != calls.wrapper) continue;
        ++total_calls;
        if (at >= owner + kCompleteArgumentSize && finish - at >= kCallAndTestSize &&
            (abi==ConnectAbi::Legacy?ConnectBytes(image,at-kCompleteArgumentSize,complete):
             ConnectBytes(image,at-kCompleteArgumentSize,current_complete)) &&
            ConnectBytes(image, at + kConnectCallSize, test)) {
            ++complete_count;
            if (at != calls.decoded) calls.plain = at;
        } else if (at >= owner + kEnvelopeArgumentSize && finish - at >= kCallAndTestSize &&
                   (abi==ConnectAbi::Legacy?ConnectBytes(image,at-kEnvelopeArgumentSize,envelope):
                    ConnectBytes(image,at-kEnvelopeArgumentSize,current_envelope)) &&
                   ConnectBytes(image, at + kConnectCallSize, test)) ++envelope_count;
    }
    return total_calls == 3 && complete_count == 2 && envelope_count == 1 &&
           calls.plain && calls.plain > calls.decoded;
}

bool VerifyConnectLegacyInflaterPipeline(const Image& image,const ConnectCommandFunction& command,
                                         const ConnectParserCalls& calls) noexcept {
    const auto owner = command.begin;
    const auto finish = command.end;
    // The decoded parse follows feed AND finalization. A feed-return observer
    // would be incomplete because the finalizer can flush additional bytes.
    // create: lea rdx,[rsp+38h]; lea rcx,[rsp+70h] passes sink/inflater locals.
    static constexpr std::uint8_t create[] = {0x48,0x8d,0x54,0x24,0x38,0x48,0x8d,0x4c,0x24,0x70};
    // feed selects the input's inline/heap data, loads its size into r8d, then
    // passes the same inflater local in rcx. finalize reuses that local.
    static constexpr std::uint8_t feed[] = {0x48,0x8d,0x55,0xa8,0x48,0x39,0x5d,0xc0,0x48,0x0f,0x47,0x55,0xa8,
        0x44,0x8b,0x45,0xb8,0x48,0x8d,0x4c,0x24,0x70};
    static constexpr std::uint8_t finalize[] = {0x48,0x8d,0x4c,0x24,0x70};
    // Offsets from create's first LEA: create[10], call[5], feed[22],
    // call[5], finalize[5], call[5], decoded arguments[9], parser call.
    constexpr std::uint32_t kConstructorCallOffset = 10;
    constexpr std::uint32_t kFeedArgumentsOffset = 15;
    constexpr std::uint32_t kFeedCallOffset = 37;
    constexpr std::uint32_t kFinalizeArgumentsOffset = 42;
    constexpr std::uint32_t kFinalizeCallOffset = 47;
    constexpr std::uint32_t kDecodedCallOffset = 61;
    if (calls.decoded < owner + kDecodedCallOffset) return false;
    const auto pipeline = calls.decoded - kDecodedCallOffset;
    std::uint32_t ctor = 0, push = 0, close = 0;
    return ConnectBytes(image, pipeline, create) &&
           ConnectBytes(image, pipeline + kFeedArgumentsOffset, feed) &&
           ConnectBytes(image, pipeline + kFinalizeArgumentsOffset, finalize) &&
           ConnectCall(image, pipeline + kConstructorCallOffset, owner, finish, ctor, false) &&
           ConnectInflaterConstructor(image, ctor) &&
           ConnectCall(image, pipeline + kFeedCallOffset, owner, finish, push) &&
           ConnectCall(image, pipeline + kFinalizeCallOffset, owner, finish, close) &&
           ctor != push && ctor != close && push != close &&
           ctor != calls.wrapper && push != calls.wrapper && close != calls.wrapper;
}
bool VerifyConnectCurrentInflaterPipeline(const Image& image,const ConnectCommandFunction& command,
                                          const ConnectParserCalls& calls) noexcept {
    const auto owner=command.begin,finish=command.end;
    // The current client builds a sink around the decoded string, moves that
    // state, feeds the selected encoded body and finalizes it before parsing the
    // sink string. The exact local relationship is required; calls alone are not
    // sufficient evidence that the parse sees complete decompressed input.
    static constexpr std::uint8_t create[]={0x48,0x8d,0x55,0xd8,0x48,0x8d,0x4c,0x24,0x60};
    static constexpr std::uint8_t move[]={0x48,0x8d,0x54,0x24,0x60,0x48,0x8d,0x4d,0xa0};
    static constexpr std::uint8_t feed[]={0x48,0x8d,0x55,0xb8,0x4c,0x39,0x6d,0xd0,
        0x48,0x0f,0x47,0x55,0xb8,0x44,0x8b,0x45,0xc8,0x48,0x8d,0x4d,0xa0};
    static constexpr std::uint8_t finalize[]={0x48,0x8d,0x4d,0xa0};
    static constexpr std::uint8_t decoded[]={0x48,0x8d,0x55,0xd8,0x48,0x8d,0x4c,0x24,0x38};
    constexpr std::uint32_t kDecodedCallOffset=72;
    if(calls.decoded<owner+kDecodedCallOffset)return false;
    const auto pipeline=calls.decoded-kDecodedCallOffset;
    std::uint32_t create_target=0,move_target=0,push=0,close=0;
    const bool create_bytes=ConnectBytes(image,pipeline,create);
    const bool create_call=ConnectCall(image,pipeline+9,owner,finish,create_target);
    const bool move_bytes=ConnectBytes(image,pipeline+14,move);
    const bool move_call=ConnectCall(image,pipeline+23,owner,finish,move_target,false)&&
        ConnectInflaterConstructor(image,move_target);
    const bool feed_bytes=ConnectBytes(image,pipeline+28,feed);
    const bool feed_call=ConnectCall(image,pipeline+49,owner,finish,push);
    const bool finalize_bytes=ConnectBytes(image,pipeline+54,finalize);
    const bool finalize_call=ConnectCall(image,pipeline+58,owner,finish,close);
    const bool decoded_bytes=ConnectBytes(image,pipeline+63,decoded);
    return create_bytes&&create_call&&move_bytes&&move_call&&feed_bytes&&feed_call&&
        finalize_bytes&&finalize_call&&decoded_bytes&&
        create_target!=move_target&&create_target!=push&&create_target!=close&&
        move_target!=push&&move_target!=close&&push!=close&&
        create_target!=calls.wrapper&&move_target!=calls.wrapper&&
        push!=calls.wrapper&&close!=calls.wrapper;
}
bool VerifyConnectLayout(const Image& image,const ConnectCommandFunction& command,
                         ConnectAbi abi,ConnectParserCalls& calls) noexcept {
    const bool input=VerifyConnectCommandInput(image,command,abi);
    const bool parser=VerifyConnectParserCalls(image,command,abi,calls);
    const bool pipeline=input&&parser&&(abi==ConnectAbi::Legacy?
        VerifyConnectLegacyInflaterPipeline(image,command,calls):
        VerifyConnectCurrentInflaterPipeline(image,command,calls));
    return input&&parser&&pipeline;
}
} // namespace

DiscoveryResult DiscoverConnectDecodeTargets(const std::uint8_t* mapped_image,
    std::size_t available, ConnectDecodeTargets& targets) noexcept {
    targets = {};
    Image image;
    if (!ParseImage(mapped_image, available, image)) return DiscoveryResult::InvalidImage;
    ConnectCommandFunction command;
    const auto result = FindConnectCommandFunction(image, command);
    if (result != DiscoveryResult::Found) return result;
    ConnectParserCalls legacy{},current{};
    const bool legacy_found=VerifyConnectLayout(image,command,ConnectAbi::Legacy,legacy);
    const bool current_found=VerifyConnectLayout(image,command,ConnectAbi::Current,current);
    if(legacy_found==current_found)return DiscoveryResult::InconsistentLayout;
    const auto& calls=legacy_found?legacy:current;
    targets = {calls.wrapper, calls.plain + kConnectCallSize, calls.decoded + kConnectCallSize};
    return DiscoveryResult::Found;
}

} // namespace spotify
