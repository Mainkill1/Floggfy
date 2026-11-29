#include "../native/tooling/spotify_hook_discovery.h"

#include <cassert>
#include <cstdint>
#include <cstring>
#include <vector>

namespace {

template<class T>
void Put(std::vector<std::uint8_t>& image, std::size_t offset, T value) {
    assert(offset + sizeof(value) <= image.size());
    std::memcpy(image.data() + offset, &value, sizeof(value));
}

constexpr std::uint8_t decoded_output[] = {
    0x4c,0x8b,0xdc,0x49,0x89,0x5b,0x18,0x49,0x89,0x73,0x20,0x57,
    0x48,0x83,0xec,0x40,0x49,0x8b,0x40,0x08,0x49,0x8b,0xf1,0x49,
    0x89,0x43,0x08,0x49,0x8b,0xd8,
};
constexpr std::uint8_t decoded_output_decode[] = {
    0x41,0xff,0xd2,0x48,0x8b,0x4c,0x24,0x50,0x48,0x29,0x4b,0x08,
    0x48,0x8d,0x04,0x8d,0x00,0x00,0x00,0x00,
};
constexpr std::uint8_t decoded_output_finish[] = {
    0x48,0x01,0x03,0x48,0x8b,0x44,0x24,0x58,0x48,0x01,0x06,
    0x48,0x29,0x46,0x08,0x48,0x8b,0xc7,
};
constexpr std::uint8_t current_output[] = {
    0x4c,0x8b,0xdc,0x49,0x89,0x5b,0x18,0x49,0x89,0x73,0x20,0x57,
    0x48,0x83,0xec,0x40,0x49,0x8b,0x40,0x08,0x49,0x8b,0xf1,0x4c,
    0x8b,0x11,0x49,0x8b,0xd8,
};
constexpr std::uint8_t current_output_decode[] = {
    0x41,0xff,0x52,0x08,0x48,0x8b,0x4c,0x24,0x50,0x48,0x29,0x4b,
    0x08,0x48,0x8d,0x04,0x8d,0x00,0x00,0x00,0x00,
};
constexpr std::uint32_t kEntryTable=0x1000,kSectionTable=0x98+240,kEntrySize=12;
constexpr std::uint32_t kDecoder=0x4400,kCaller=0x6000;
void PutFunction(std::vector<std::uint8_t>& image,unsigned index,std::uint32_t begin,std::uint32_t end) {
    const auto entry=kEntryTable+index*kEntrySize;
    Put<std::uint32_t>(image,entry,begin);
    Put<std::uint32_t>(image,entry+4,end);
    Put<std::uint32_t>(image,entry+8,0x1800);
}
std::vector<std::uint8_t> MappedImage(bool current,bool duplicate=false,std::uint32_t shift=0) {
    std::vector<std::uint8_t> image(0x8000);
    Put<std::uint16_t>(image,0,0x5a4d);
    Put<std::uint32_t>(image,0x3c,0x80);
    Put<std::uint32_t>(image,0x80,0x00004550);
    Put<std::uint16_t>(image,0x84,0x8664);
    Put<std::uint16_t>(image,0x86,1);
    Put<std::uint16_t>(image,0x94,240);
    Put<std::uint16_t>(image,0x98,0x20b);
    Put<std::uint32_t>(image,0x98+56,static_cast<std::uint32_t>(image.size()));
    Put<std::uint32_t>(image,0x98+108,16);
    Put<std::uint32_t>(image,0x98+112+3*8,kEntryTable);
    Put<std::uint32_t>(image,0x98+112+3*8+4,(duplicate?3:2)*kEntrySize);
    Put<std::uint32_t>(image,kSectionTable+8,0x6000);
    Put<std::uint32_t>(image,kSectionTable+12,0x2000);
    Put<std::uint32_t>(image,kSectionTable+16,0x6000);
    Put<std::uint32_t>(image,kSectionTable+36,0x60000020);
    const auto add_decoder=[&](unsigned entry,std::uint32_t rva) {
        PutFunction(image,entry,rva,rva+0x8c);
        if(current) {
            std::memcpy(image.data()+rva,current_output,sizeof(current_output));
            std::memcpy(image.data()+rva+0x4a,current_output_decode,sizeof(current_output_decode));
        } else {
            std::memcpy(image.data()+rva,decoded_output,sizeof(decoded_output));
            std::memcpy(image.data()+rva+0x4e,decoded_output_decode,sizeof(decoded_output_decode));
        }
        std::memcpy(image.data()+rva+(current?0x5f:0x62),decoded_output_finish,sizeof(decoded_output_finish));
    };
    add_decoder(0,kDecoder+shift);
    if(duplicate)add_decoder(1,kDecoder+shift+0x200);
    PutFunction(image,duplicate?2:1,kCaller+shift,kCaller+shift+0x700);
    const auto call=kCaller+shift+(current?0x29f:0x2c9);
    const std::uint8_t load[]={0x49,0x8b,0x4e,0x70};
    std::memcpy(image.data()+call-4,load,sizeof(load));
    image[call]=0xe8;
    Put<std::int32_t>(image,call+1,std::int32_t(kDecoder+shift)-std::int32_t(call+5));
    const std::uint8_t stereo[]={0x48,0x8b,std::uint8_t(current?0x57:0x53),0x20,0x48,0xd1,0xea,0x48,0x8b,0x01,0xff,0x90,0xc8,0,0,0};
    std::memcpy(image.data()+kCaller+shift+(current?0x455:0x48c),stereo,sizeof(stereo));
    return image;
}
} // namespace

int main() {
    using spotify::DiscoveryResult;
    for(bool current:{false,true}) {
        spotify::DecodedOutputTarget decoded{};
        const auto discover=[&](const auto& image) {
            return spotify::DiscoverDecodedOutputTarget(image.data(),image.size(),decoded);
        };
        auto image=MappedImage(current,false,0x140);
        assert(discover(image)==DiscoveryResult::Found);
        assert(decoded.rva==kDecoder+0x140&&decoded.caller_rva==kCaller+0x140&&decoded.decoder_offset==0x70);
        assert(discover(MappedImage(current,true))==DiscoveryResult::AmbiguousTarget);
        assert(!decoded.rva&&!decoded.caller_rva&&!decoded.decoder_offset);
        image=MappedImage(current);image[kDecoder]^=0xff;
        assert(discover(image)==DiscoveryResult::MissingTarget);
        image=MappedImage(current);Put<std::uint32_t>(image,kEntryTable,kDecoder-0x10);
        assert(discover(image)==DiscoveryResult::InconsistentLayout);
        image=MappedImage(current);image[kDecoder+(current?0x4a:0x4e)]^=0xff;
        assert(discover(image)==DiscoveryResult::InconsistentLayout);
        image=MappedImage(current);image[kDecoder+(current?0x5f:0x62)]^=0xff;
        assert(discover(image)==DiscoveryResult::InconsistentLayout);
        image=MappedImage(current);image[kCaller+(current?0x455:0x48c)]^=0xff;
        assert(discover(image)==DiscoveryResult::MissingTarget);
        image=MappedImage(current);image[kCaller+(current?0x29f:0x2c9)-4]^=0xff;
        assert(discover(image)==DiscoveryResult::InconsistentLayout);
        image=MappedImage(current);Put<std::int32_t>(image,kCaller+(current?0x29f:0x2c9)+1,0);
        assert(discover(image)==DiscoveryResult::InconsistentLayout);
        image=MappedImage(current);Put<std::uint32_t>(image,kSectionTable+36,0x40000040);
        assert(discover(image)==DiscoveryResult::MissingTarget);
        image=MappedImage(current);image.resize(image.size()-1);
        assert(discover(image)==DiscoveryResult::InvalidImage);
    }
}
