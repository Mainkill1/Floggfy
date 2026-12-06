#include "../native/tooling/spotify_hook_discovery.h"

#include <cassert>
#include <cstdint>
#include <cstring>
#include <vector>

#include "fixtures/decoded_output_image.h"
using namespace hook_discovery_fixture;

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
