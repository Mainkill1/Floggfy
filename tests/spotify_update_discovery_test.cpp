#include "../native/tooling/spotify_update_discovery.h"

#include <cassert>
#include <cstdint>
#include <cstring>
#include <vector>

namespace {
constexpr std::uint32_t image_size=0x9000;
constexpr std::uint32_t text=0x1000;
constexpr std::uint32_t data=0x5000;
constexpr std::uint32_t pdata=0x7000;
constexpr char download_text[]="Starting download of update version %s from url %s";
constexpr char ready_text[]="Client update ready: success=%s, critical=%s, apply_update=%s, force_auto_update=%s";

template<class T> void Put(std::vector<std::uint8_t>& image,std::size_t at,T value) {
    std::memcpy(image.data()+at,&value,sizeof(value));
}
void Bytes(std::vector<std::uint8_t>& image,std::size_t at,const void* bytes,std::size_t size) {
    std::memcpy(image.data()+at,bytes,size);
}
void Lea(std::vector<std::uint8_t>& image,std::uint32_t at,std::uint32_t target) {
    constexpr std::uint8_t prefix[]={0x4c,0x8d,0x0d};
    Bytes(image,at,prefix,sizeof(prefix));
    Put<std::int32_t>(image,at+3,static_cast<std::int32_t>(target-(at+7)));
}
void Function(std::vector<std::uint8_t>& image,unsigned index,std::uint32_t begin,
              std::uint32_t end) {
    Put<std::uint32_t>(image,pdata+index*12,begin);
    Put<std::uint32_t>(image,pdata+index*12+4,end);
    Put<std::uint32_t>(image,pdata+index*12+8,0x7800);
}
void Imports(std::vector<std::uint8_t>& image,std::uint64_t first,
             std::uint64_t second=0) {
    constexpr std::uint32_t descriptors=0x6000,lookup=0x6100,iat=0x6200,name=0x6300;
    Put<std::uint32_t>(image,0x98+112+1*8,descriptors);
    Put<std::uint32_t>(image,0x98+112+1*8+4,40);
    Put<std::uint32_t>(image,descriptors,lookup);
    Put<std::uint32_t>(image,descriptors+12,name);
    Put<std::uint32_t>(image,descriptors+16,iat);
    Put<std::uint64_t>(image,lookup,first);
    Put<std::uint64_t>(image,lookup+8,second);
    Put<std::uint64_t>(image,iat,first);
    Put<std::uint64_t>(image,iat+8,second);
    Bytes(image,name,"fixture.dll",12);
}
void Section(std::vector<std::uint8_t>& image,std::size_t at,const char* name,
             std::uint32_t rva,std::uint32_t size,std::uint32_t flags) {
    Bytes(image,at,name,std::strlen(name));
    Put<std::uint32_t>(image,at+8,size);
    Put<std::uint32_t>(image,at+12,rva);
    Put<std::uint32_t>(image,at+16,size);
    Put<std::uint32_t>(image,at+36,flags);
}
std::vector<std::uint8_t> Image(std::uint32_t download_begin=0x1100,
                                std::uint32_t ready_begin=0x2100,
                                std::uint32_t download_size=0xa50) {
    std::vector<std::uint8_t> image(image_size);
    Put<std::uint16_t>(image,0,0x5a4d);
    Put<std::uint32_t>(image,0x3c,0x80);
    Put<std::uint32_t>(image,0x80,0x00004550);
    Put<std::uint16_t>(image,0x84,0x8664);
    Put<std::uint16_t>(image,0x86,3);
    Put<std::uint16_t>(image,0x94,240);
    Put<std::uint16_t>(image,0x98,0x20b);
    Put<std::uint32_t>(image,0x98+56,image_size);
    Put<std::uint32_t>(image,0x98+108,16);
    Put<std::uint32_t>(image,0x98+112+3*8,pdata);
    Put<std::uint32_t>(image,0x98+112+3*8+4,24);
    constexpr std::size_t sections=0x98+240;
    Section(image,sections,".text",text,0x3000,0x60000020);
    Section(image,sections+40,".rdata",data,0x1800,0x40000040);
    Section(image,sections+80,".pdata",pdata,0x1000,0x40000040);
    const auto download_end=download_begin+download_size;
    const auto ready_end=ready_begin+0x220;
    Function(image,0,download_begin,download_end);
    Function(image,1,ready_begin,ready_end);
    Bytes(image,0x5100,download_text,sizeof(download_text));
    Bytes(image,0x5200,ready_text,sizeof(ready_text));
    Lea(image,download_begin+0x300,0x5100);
    Lea(image,ready_begin+0x90,0x5200);
    return image;
}
}

int main() {
    updates::Targets targets{};
    auto image=Image();
    assert(updates::MappedImportsReady(image.data(),image.size()));

    // A mapped DLL becomes visible before named and ordinal imports have been
    // replaced in each descriptor's FirstThunk table. Both forms must wait.
    Imports(image,0x6400);
    assert(!updates::MappedImportsReady(image.data(),image.size()));
    Put<std::uint64_t>(image,0x6200,
        reinterpret_cast<std::uintptr_t>(image.data())+0x5300);
    assert(updates::MappedImportsReady(image.data(),image.size()));

    image=Image();
    Imports(image,UINT64_C(0x80000000000001f8));
    assert(!updates::MappedImportsReady(image.data(),image.size()));
    Put<std::uint64_t>(image,0x6200,
        reinterpret_cast<std::uintptr_t>(image.data())+0x5400);
    assert(updates::MappedImportsReady(image.data(),image.size()));

    image=Image();
    Imports(image,0x6400,UINT64_C(0x8000000000000068));
    Put<std::uint64_t>(image,0x6200,
        reinterpret_cast<std::uintptr_t>(image.data())+0x5300);
    assert(!updates::MappedImportsReady(image.data(),image.size()));
    Put<std::uint64_t>(image,0x6208,
        reinterpret_cast<std::uintptr_t>(image.data())+0x5400);
    assert(updates::MappedImportsReady(image.data(),image.size()));

    image=Image();
    Imports(image,UINT64_C(0x80000000000001f8));
    Put<std::uint32_t>(image,0x6000,0); // No OriginalFirstThunk fallback.
    assert(!updates::MappedImportsReady(image.data(),image.size()));

    image=Image();
    assert(updates::DiscoverTargets(image.data(),image.size(),targets)==updates::DiscoveryResult::Found);
    assert(targets.download==0x1100&&targets.ready==0x2100);

    image=Image(0x1200,0x2300);
    assert(updates::DiscoverTargets(image.data(),image.size(),targets)==updates::DiscoveryResult::Found);
    assert(targets.download==0x1200&&targets.ready==0x2300);

    // The audited 1.2.97 and 1.3.1 download routines have larger frames.
    for (const std::uint32_t size : {0xd68u, 0xd67u}) {
        image=Image(0x1100,0x2100,size);
        assert(updates::DiscoverTargets(image.data(),image.size(),targets)==updates::DiscoveryResult::Found);
        assert(targets.download==0x1100&&targets.ready==0x2100);
    }
    image=Image(0x1100,0x2100,0xe50);
    assert(updates::DiscoverTargets(image.data(),image.size(),targets)==updates::DiscoveryResult::InconsistentLayout);

    image=Image();
    std::memset(image.data()+0x5200,0,sizeof(ready_text));
    assert(updates::DiscoverTargets(image.data(),image.size(),targets)==updates::DiscoveryResult::MissingTarget);

    image=Image();
    std::memset(image.data()+0x5100,0,sizeof(download_text));
    Bytes(image,0x1800,download_text,sizeof(download_text));
    Lea(image,0x1500,0x1800);
    assert(updates::DiscoverTargets(image.data(),image.size(),targets)==updates::DiscoveryResult::MissingTarget);

    image=Image();
    Function(image,2,0x3000,0x3a50);
    Put<std::uint32_t>(image,0x98+112+3*8+4,36);
    Lea(image,0x3300,0x5100);
    assert(updates::DiscoverTargets(image.data(),image.size(),targets)==updates::DiscoveryResult::AmbiguousTarget);

    image=Image();
    Lea(image,0x1100+0x500,0x5100);
    assert(updates::DiscoverTargets(image.data(),image.size(),targets)==updates::DiscoveryResult::AmbiguousTarget);

    image=Image();
    Function(image,2,0x3000,0x3100);
    Put<std::uint32_t>(image,0x98+112+3*8+4,36);
    Lea(image,0x3050,0x5100);
    assert(updates::DiscoverTargets(image.data(),image.size(),targets)==updates::DiscoveryResult::AmbiguousTarget);

    image=Image();
    Bytes(image,0x5300,download_text,sizeof(download_text));
    assert(updates::DiscoverTargets(image.data(),image.size(),targets)==updates::DiscoveryResult::AmbiguousTarget);

    image=Image();
    Put<std::uint32_t>(image,0x98+112+3*8+4,25);
    assert(updates::DiscoverTargets(image.data(),image.size(),targets)==updates::DiscoveryResult::InvalidImage);

    image=Image();
    Function(image,1,0x1200,0x1800);
    Function(image,2,0x2100,0x2320);
    Put<std::uint32_t>(image,0x98+112+3*8+4,36);
    assert(updates::DiscoverTargets(image.data(),image.size(),targets)==updates::DiscoveryResult::InconsistentLayout);
}
