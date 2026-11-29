#include "spotify_update_discovery.h"

#include <algorithm>
#include <cstring>

namespace updates {
namespace {
constexpr std::uint32_t executable=0x20000000;
constexpr std::uint32_t readable=0x40000000;
constexpr std::uint32_t initialized_data=0x00000040;
constexpr std::size_t section_size=40;
constexpr std::size_t runtime_function_size=12;
constexpr char download_text[]="Starting download of update version %s from url %s";
constexpr char ready_text[]="Client update ready: success=%s, critical=%s, apply_update=%s, force_auto_update=%s";

template<class T> bool Read(const std::uint8_t* bytes,std::size_t size,
                            std::size_t offset,T& value) noexcept {
    if(offset>size||sizeof(T)>size-offset)return false;
    std::memcpy(&value,bytes+offset,sizeof(value));return true;
}
bool Range(std::size_t size,std::size_t offset,std::size_t length) noexcept {
    return offset<=size&&length<=size-offset;
}
struct Image {
    const std::uint8_t* base=nullptr;
    std::size_t available=0;
    std::uint32_t size=0;
    std::size_t sections=0;
    std::uint16_t section_count=0;
    std::uint32_t exceptions=0;
    std::uint32_t exception_size=0;
    std::size_t directories=0;
    std::uint32_t directory_count=0;
};
struct Section {
    std::uint32_t rva=0;
    std::size_t extent=0;
    std::uint32_t flags=0;
};
bool Parse(const std::uint8_t* base,std::size_t available,Image& image) noexcept {
    if(!base||available<0x40)return false;
    std::uint16_t dos=0,machine=0,optional_size=0,magic=0;
    std::uint32_t nt=0,signature=0,directories=0;
    if(!Read(base,available,0,dos)||dos!=0x5a4d||
       !Read(base,available,0x3c,nt)||nt>0x100000||
       !Read(base,available,nt,signature)||signature!=0x00004550||
       !Read(base,available,nt+4,machine)||machine!=0x8664||
       !Read(base,available,nt+6,image.section_count)||!image.section_count||
       !Read(base,available,nt+20,optional_size)||optional_size<240||
       !Read(base,available,nt+24,magic)||magic!=0x20b||
       !Read(base,available,nt+24+56,image.size)||!image.size||image.size>available||
       !Read(base,available,nt+24+108,directories)||directories<=3||
       !Read(base,available,nt+24+112+3*8,image.exceptions)||
       !Read(base,available,nt+24+112+3*8+4,image.exception_size))return false;
    image.sections=std::size_t(nt)+24+optional_size;
    image.directories=std::size_t(nt)+24+112;
    image.directory_count=directories;
    image.base=base;image.available=available;
    return Range(available,image.sections,std::size_t(image.section_count)*section_size)&&
        image.exception_size>=runtime_function_size&&
        image.exception_size%runtime_function_size==0&&
        Range(image.size,image.exceptions,image.exception_size);
}
bool GetSection(const Image& image,unsigned index,Section& value) noexcept {
    if(index>=image.section_count)return false;
    const auto at=image.sections+std::size_t(index)*section_size;
    std::uint32_t virtual_size=0,raw_size=0;
    if(!Read(image.base,image.available,at+8,virtual_size)||
       !Read(image.base,image.available,at+12,value.rva)||
       !Read(image.base,image.available,at+16,raw_size)||
       !Read(image.base,image.available,at+36,value.flags))return false;
    if(value.rva>=image.size){value.extent=0;return true;}
    value.extent=std::min<std::size_t>(std::max(virtual_size,raw_size),image.size-value.rva);
    return true;
}
bool ExecutableRange(const Image& image,std::uint32_t rva,std::size_t length) noexcept {
    const auto finish=std::uint64_t(rva)+length;
    for(unsigned index=0;index<image.section_count;++index) {
        Section section{};if(!GetSection(image,index,section))return false;
        if((section.flags&executable)&&rva>=section.rva&&
           finish<=std::uint64_t(section.rva)+section.extent)return true;
    }
    return false;
}
bool RuntimeFunction(const Image& image,std::uint32_t instruction,std::size_t length,
                     std::uint32_t& begin,std::uint32_t& end) noexcept {
    const auto count=image.exception_size/runtime_function_size;
    std::size_t low=0,high=count;
    while(low<high) {
        const auto middle=low+(high-low)/2;std::uint32_t candidate=0;
        if(!Read(image.base,image.available,image.exceptions+middle*runtime_function_size,candidate))return false;
        if(candidate<=instruction)low=middle+1;else high=middle;
    }
    if(!low)return false;
    const auto entry=image.exceptions+(low-1)*runtime_function_size;
    if(!Read(image.base,image.available,entry,begin)||
       !Read(image.base,image.available,entry+4,end)||begin>=end||
       instruction<begin||std::uint64_t(instruction)+length>end||
       !ExecutableRange(image,begin,end-begin))return false;
    return true;
}
DiscoveryResult FindLiteral(const Image& image,const char* text,std::size_t length,
                            std::uint32_t& literal) noexcept {
    bool found=false;
    for(unsigned index=0;index<image.section_count;++index) {
        Section section{};if(!GetSection(image,index,section))return DiscoveryResult::InvalidImage;
        if((section.flags&(initialized_data|readable))!=(initialized_data|readable)||
           (section.flags&executable)||section.extent<length)continue;
        for(std::size_t offset=0;offset+length<=section.extent;++offset) {
            if(std::memcmp(image.base+section.rva+offset,text,length))continue;
            const auto candidate=section.rva+static_cast<std::uint32_t>(offset);
            if(found&&literal!=candidate)return DiscoveryResult::AmbiguousTarget;
            found=true;literal=candidate;
        }
    }
    return found?DiscoveryResult::Found:DiscoveryResult::MissingTarget;
}
DiscoveryResult FindOwner(const Image& image,std::uint32_t literal,
                          std::uint32_t minimum_size,std::uint32_t maximum_size,
                          std::uint32_t& function) noexcept {
    bool found=false;
    for(unsigned index=0;index<image.section_count;++index) {
        Section section{};if(!GetSection(image,index,section))return DiscoveryResult::InvalidImage;
        if(!(section.flags&executable)||section.extent<7)continue;
        for(std::size_t offset=0;offset+7<=section.extent;++offset) {
            const auto at=section.rva+static_cast<std::uint32_t>(offset);
            const auto* instruction=image.base+at;
            if((instruction[0]!=0x48&&instruction[0]!=0x4c)||instruction[1]!=0x8d||
               (instruction[2]&0xc7)!=0x05)continue;
            std::int32_t displacement=0;
            if(!Read(image.base,image.available,at+3,displacement))return DiscoveryResult::InvalidImage;
            if(std::int64_t(at)+7+displacement!=literal)continue;
            std::uint32_t begin=0,end=0;
            if(!RuntimeFunction(image,at,7,begin,end))continue;
            const auto size=end-begin;
            if(size<minimum_size||size>maximum_size)continue;
            if(found&&function!=begin)return DiscoveryResult::AmbiguousTarget;
            found=true;function=begin;
        }
    }
    return found?DiscoveryResult::Found:DiscoveryResult::MissingTarget;
}
DiscoveryResult Find(const Image& image,const char* text,std::size_t length,
                     std::uint32_t minimum_size,std::uint32_t maximum_size,
                     std::uint32_t& function) noexcept {
    std::uint32_t literal=0;
    const auto literal_result=FindLiteral(image,text,length,literal);
    if(literal_result!=DiscoveryResult::Found)return literal_result;
    return FindOwner(image,literal,minimum_size,maximum_size,function);
}
}

bool MappedImportsReady(const std::uint8_t* mapped_image,std::size_t available) noexcept {
    Image image{};
    if(!Parse(mapped_image,available,image))return false;
    constexpr std::uint32_t iat_directory=12;
    if(image.directory_count<=iat_directory)return true;
    std::uint32_t rva=0,size=0;
    const auto entry=image.directories+iat_directory*8;
    if(!Read(image.base,image.available,entry,rva)||
       !Read(image.base,image.available,entry+4,size))return false;
    if(!rva&&!size)return true;
    if(!rva||!size||size%sizeof(std::uint64_t)||!Range(image.size,rva,size))return false;
    for(std::size_t offset=0;offset<size;offset+=sizeof(std::uint64_t)) {
        std::uint64_t pointer=0;
        if(!Read(image.base,image.available,std::size_t(rva)+offset,pointer))return false;
        // Raw hint/name RVAs are ordinary 32-bit values. Ordinal imports keep
        // IMAGE_ORDINAL_FLAG64 set and may legitimately remain in the table.
        if(pointer&&pointer<=UINT32_MAX)return false;
    }
    return true;
}

DiscoveryResult DiscoverTargets(const std::uint8_t* mapped_image,std::size_t available,
                                Targets& targets) noexcept {
    targets={};Image image{};
    if(!Parse(mapped_image,available,image))return DiscoveryResult::InvalidImage;
    auto result=Find(image,download_text,sizeof(download_text),0x900,0xc00,targets.download);
    if(result!=DiscoveryResult::Found){targets={};return result;}
    result=Find(image,ready_text,sizeof(ready_text),0x180,0x300,targets.ready);
    if(result!=DiscoveryResult::Found){targets={};return result;}
    if(targets.download==targets.ready){targets={};return DiscoveryResult::InconsistentLayout;}
    return DiscoveryResult::Found;
}

} // namespace updates
