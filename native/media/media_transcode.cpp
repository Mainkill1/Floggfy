#include "media_transcode.h"
#include "mp3_encoder.h"
#include "mp3_stream.h"
#include "vorbis_headers.h"
#include "recording_memory.h"
#include <algorithm>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <mutex>
#include <new>
#define DR_FLAC_NO_STDIO
#define DR_FLAC_NO_OGG
#include "../vendor/dr_flac/dr_flac.h"
#define STB_VORBIS_HEADER_ONLY
#define STB_VORBIS_NO_PULLDATA_API
#define STB_VORBIS_MAX_CHANNELS 8
#include "../vendor/stb/stb_vorbis.c"

namespace history { namespace {
constexpr size_t pcm_frames=4096,pcm_bytes=pcm_frames*2*sizeof(float);
constexpr size_t stack_workspace=64*1024,lame_packet_bytes=32768;
constexpr size_t comment_limit=16*1024*1024,setup_limit=1024*1024;
using Result=Mp3TranscodeResult;
void Error(std::string& error,const char* message) noexcept {
    try {error=message;}catch(...) {error.clear();}
}
bool AllocationError(const std::string& error) noexcept {
    return error.find("allocation")!=error.npos||error=="LAME initialization failed"||error=="MP3 memory budget exhausted";
}
struct Budget {
    const Mp3TranscodeGuard& guard;
    size_t live=stack_workspace,external=0,peak=0;
    bool denied=false,cancelled=false;
    bool Current() noexcept {
        try {if(guard.current&&!guard.current(guard.context))cancelled=true;}
        catch(...) {cancelled=true;}
        return !cancelled;
    }
    bool Admit(size_t bytes) noexcept {
        if(!Current())return false;
        if(bytes<=peak)return true;
        bool allowed=true;
        try {if(guard.reserve)allowed=guard.reserve(guard.context,bytes-peak);}
        catch(...) {allowed=false;}
        if(!allowed){denied=true;return false;}
        peak=bytes;return true;
    }
    bool External(size_t bytes) noexcept {
        if(bytes>std::numeric_limits<size_t>::max()-live){denied=true;return false;}
        if(!Admit(live+bytes))return false;
        external=bytes;return true;
    }
    struct alignas(std::max_align_t) Allocation {size_t bytes;};
    void* Allocate(size_t bytes) noexcept {
        const auto maximum=std::numeric_limits<size_t>::max();
        if(bytes>maximum-sizeof(Allocation)||bytes+sizeof(Allocation)>maximum-live||
           external>maximum-live-bytes-sizeof(Allocation)){denied=true;return nullptr;}
        const auto total=sizeof(Allocation)+bytes;
        if(!Admit(live+total+external))return nullptr;
        auto* allocation=static_cast<Allocation*>(std::malloc(total));
        if(!allocation){denied=true;return nullptr;}
        allocation->bytes=total;live+=total;return allocation+1;
    }
    void Free(void* pointer) noexcept {
        if(!pointer)return;
        auto* allocation=static_cast<Allocation*>(pointer)-1;
        live-=allocation->bytes;std::free(allocation);
    }
    static void* Malloc(size_t bytes,void* context) noexcept {return static_cast<Budget*>(context)->Allocate(bytes);}
    static void FreeCallback(void* pointer,void* context) noexcept {static_cast<Budget*>(context)->Free(pointer);}
    static void* Realloc(void* pointer,size_t bytes,void* context) noexcept {
        auto& budget=*static_cast<Budget*>(context);
        if(!bytes){budget.Free(pointer);return nullptr;}
        auto* next=budget.Allocate(bytes);if(!next)return nullptr;
        if(pointer) {
            const auto old=(static_cast<Allocation*>(pointer)-1)->bytes-sizeof(Allocation);
            std::memcpy(next,pointer,std::min(old,bytes));budget.Free(pointer);
        }
        return next;
    }
    Result Failure() const noexcept {return cancelled?Result::Cancelled:denied?Result::MemoryDenied:Result::Invalid;}
};
struct Memory {
    Budget& budget;void* value=nullptr;
    ~Memory(){budget.Free(value);}
    bool Resize(size_t bytes) noexcept {budget.Free(value);value=budget.Allocate(bytes);return value!=nullptr;}
};
struct Encoding {
    Budget& budget;Mp3Encoder encoder{};
    bool Begin(unsigned rate,const Mp3EncodingSettings& settings,std::string& error) {
        return budget.External(Mp3Encoder::InitialCapacity())&&encoder.Begin(Mp3Conversion::Custom,rate,settings,error);
    }
    bool Push(const float* samples,size_t frames,std::string& error) {
        if(!budget.Current())return false;
        const auto capacity=encoder.OutputCapacity(),size=encoder.OutputSize();
        // One <=4096-frame Push emits at most one bounded 32KiB LAME packet.
        // reserve() can briefly retain the old allocation alongside the new.
        const auto required=size+2*lame_packet_bytes;
        const auto next=required>capacity?std::max(required,capacity*2):capacity;
        const auto fixed=encoder.Capacity()-capacity;
        const auto peak=fixed+capacity+(next==capacity?0:next);
        if(!budget.External(peak))return false;
        const bool ok=encoder.Push(samples,frames*2,next-capacity,error);
        if(!ok&&AllocationError(error))budget.denied=true;
        if(!budget.External(encoder.Capacity()))return false;
        return ok;
    }
};
struct FlacDecoder {
    drflac* value=nullptr;
    ~FlacDecoder(){if(value)drflac_close(value);}
};
struct VorbisDecoder {
    stb_vorbis* value=nullptr;
    ~VorbisDecoder(){if(value){std::lock_guard<std::mutex> lock(VorbisDecoderMutex());stb_vorbis_close(value);}}
};
// Only inspect the bounded comment header here. The caller already validated
// complete packet framing; the decoder still validates its own setup/audio.
struct Comments {
    unsigned phase=0,prefix=7,number_bytes=0;
    uint32_t number=0,vendor=0,count=0;size_t skip=0;
    bool Feed(const uint8_t* bytes,size_t length) noexcept {
        while(length&&phase<3) {
            if(prefix){const auto take=std::min<size_t>(prefix,length);bytes+=take;length-=take;prefix-=unsigned(take);continue;}
            if(phase==1) {
                const auto take=std::min(skip,length);bytes+=take;length-=take;skip-=take;
                if(!skip)phase=2;
                continue;
            }
            number|=uint32_t(*bytes++)<<(8*number_bytes++);--length;
            if(number_bytes==4) {
                if(phase==0){vendor=number;if(vendor>comment_limit)return false;skip=vendor;phase=skip?1:2;}
                else {count=number;if(count>100000)return false;phase=3;}
                number=0;number_bytes=0;
            }
        }
        return true;
    }
};
Result VorbisArenaExtra(const std::vector<uint8_t>& source,size_t& extra) noexcept {
    size_t at=0,packet_bytes=0,comment_bytes=0;unsigned packet=0,pages=0;Comments comments;
    const unsigned char types[]={1,3,5};
    while(packet<3) {
        if(++pages>65536)return Result::Unsupported;
        if(at>source.size()||source.size()-at<27||std::memcmp(source.data()+at,"OggS",4)||source[at+4])return Result::Invalid;
        const size_t laces=source[at+26],header=27+laces;
        if(header>source.size()-at)return Result::Invalid;
        size_t body=0;for(size_t i=0;i<laces;++i)body+=source[at+27+i];
        if(body>source.size()-at-header)return Result::Invalid;
        size_t offset=at+header;
        for(size_t i=0;i<laces&&packet<3;++i) {
            const size_t length=source[at+27+i];
            for(size_t p=0;p<length&&packet_bytes+p<7;++p) {
                const auto expected=packet_bytes+p?uint8_t("vorbis"[packet_bytes+p-1]):types[packet];
                if(source[offset+p]!=expected)return Result::Invalid;
            }
            const size_t limit=packet==0?30:packet==1?comment_limit:setup_limit;
            if(length>limit-packet_bytes)return Result::Unsupported;
            if(packet==1&&!comments.Feed(source.data()+offset,length))return Result::Unsupported;
            packet_bytes+=length;offset+=length;
            if(length<255) {
                if(packet==0&&packet_bytes!=30)return Result::Invalid;
                if(packet==1)comment_bytes=packet_bytes;
                ++packet;packet_bytes=0;
            }
        }
        at+=header+body;
    }
    if(comments.phase!=3||comment_bytes<size_t(comments.vendor)+16||
       comments.count>(comment_bytes-size_t(comments.vendor)-16)/4)return Result::Invalid;
    // Account the copied vendor/strings, alignment and pointer array explicitly,
    // rather than multiplying a potentially artwork-heavy comment packet by32.
    extra=comment_bytes+size_t(comments.count)*16+64;return Result::Complete;
}
Result DecodeFlac(const std::vector<uint8_t>& source,const Quality& quality,uint64_t expected,
                  Encoding& encoding,Budget& budget,float* pcm,std::string& error) {
    drflac_allocation_callbacks allocation{&budget,Budget::Malloc,Budget::Realloc,Budget::FreeCallback};
    FlacDecoder decoder;
    { // Upstream lazily initializes process-wide CPU capability flags.
        static std::mutex opening;std::lock_guard<std::mutex> lock(opening);
        decoder.value=drflac_open_memory(source.data(),source.size(),&allocation);
    }
    if(!decoder.value)return budget.Failure();
    if(decoder.value->channels!=2||decoder.value->sampleRate!=quality.rate||
       (quality.bits&&decoder.value->bitsPerSample!=quality.bits)||decoder.value->totalPCMFrameCount!=expected)return Result::Invalid;
    uint64_t frames=0;
    for(;;) {
        if(!budget.Current())return Result::Cancelled;
        const auto count=drflac_read_pcm_frames_f32(decoder.value,pcm_frames,pcm);
        if(!count)break;
        if(count>expected-frames)return Result::Invalid;
        if(!encoding.Push(pcm,size_t(count),error))return budget.Failure();
        frames+=count;
    }
    return frames==expected?Result::Complete:Result::Invalid;
}
Result DecodeVorbis(const std::vector<uint8_t>& source,const Quality& quality,uint64_t expected,
                    Encoding& encoding,Budget& budget,float* pcm,std::string& error) {
    size_t comments=0;const auto analyzed=VorbisArenaExtra(source,comments);
    if(analyzed!=Result::Complete){Error(error,"Invalid or unsupported Vorbis header envelope");return analyzed;}
    Memory arena{budget};VorbisDecoder decoder;int consumed=0,code=0;
    for(size_t setup=64*1024;setup<=kVorbisArenaLimit;setup*=2) {
        if(!arena.Resize(comments+setup))return budget.Failure();
        stb_vorbis_alloc allocation{static_cast<char*>(arena.value),int(comments+setup)};
        {
            std::lock_guard<std::mutex> lock(VorbisDecoderMutex());
            decoder.value=stb_vorbis_open_pushdata(source.data(),int(std::min(source.size(),size_t(INT_MAX))),&consumed,&code,&allocation);
        }
        if(decoder.value) {
            const auto info=stb_vorbis_get_info(decoder.value);
            if(size_t(info.setup_memory_required)+info.temp_memory_required<=comments+setup)break;
            std::lock_guard<std::mutex> lock(VorbisDecoderMutex());stb_vorbis_close(decoder.value);decoder.value=nullptr;
            continue;
        }
        if(code!=VORBIS_outofmem){Error(error,"Vorbis decoder rejected source headers");return code==VORBIS_feature_not_supported||code==VORBIS_too_many_channels?Result::Unsupported:Result::Invalid;}
    }
    if(!decoder.value)return Result::Unsupported;
    const auto info=stb_vorbis_get_info(decoder.value);
    if(info.channels!=2||info.sample_rate!=quality.rate||consumed<=0||size_t(consumed)>source.size()) {Error(error,"Vorbis decoded format differs from validated source");return Result::Invalid;}
    size_t at=size_t(consumed);uint64_t frames=0;
    while(at<source.size()) {
        if(!budget.Current())return Result::Cancelled;
        int channels=0,samples=0,used=0;float** decoded=nullptr;
        {
            std::lock_guard<std::mutex> lock(VorbisDecoderMutex());
            used=stb_vorbis_decode_frame_pushdata(decoder.value,source.data()+at,
                int(std::min(source.size()-at,size_t(INT_MAX))),&channels,&decoded,&samples);
            code=stb_vorbis_get_error(decoder.value);
        }
        if(used<0||size_t(used)>source.size()-at||samples<0||code!=VORBIS__no_error) {
            char detail[160];std::snprintf(detail,sizeof(detail),"Vorbis frame decode error=%d consumed=%d samples=%d offset=%zu",code,used,samples,at);
            Error(error,detail);return Result::Invalid;
        }
        if(!used&&!samples){Error(error,"Vorbis decoder made no progress before source end");return Result::Invalid;}
        at+=size_t(used);
        if(!samples)continue;
        if(channels!=2||!decoded||!decoded[0]||!decoded[1]||uint64_t(samples)>expected-frames) {
            char detail[160];std::snprintf(detail,sizeof(detail),"Vorbis PCM mismatch channels=%d frames=%llu block=%d expected=%llu offset=%zu",channels,
                static_cast<unsigned long long>(frames),samples,static_cast<unsigned long long>(expected),at);
            Error(error,detail);return Result::Invalid;
        }
        for(size_t offset=0;offset<size_t(samples);) {
            const auto take=std::min(pcm_frames,size_t(samples)-offset);
            for(size_t i=0;i<take;++i){pcm[i*2]=decoded[0][offset+i];pcm[i*2+1]=decoded[1][offset+i];}
            if(!encoding.Push(pcm,take,error))return budget.Failure();
            frames+=take;offset+=take;
        }
    }
    if(frames!=expected) {
        char detail[160];std::snprintf(detail,sizeof(detail),"Vorbis decoded frame count %llu differs from expected %llu",static_cast<unsigned long long>(frames),static_cast<unsigned long long>(expected));
        Error(error,detail);return Result::Invalid;
    }
    return Result::Complete;
}
bool Gapless(const std::vector<uint8_t>& bytes,const Quality& quality,uint64_t expected,std::string& error) {
    Mp3Info info;
    if(!InspectMp3Source(bytes.data(),bytes.size(),info,error)||!info.DeclaredComplete()||info.rate!=quality.rate||info.channels!=2)return false;
    const size_t xing=info.audio_offset+36;if(xing+8>bytes.size())return false;
    if(std::memcmp(bytes.data()+xing,"Xing",4)&&std::memcmp(bytes.data()+xing,"Info",4))return false;
    const auto flags=(unsigned(bytes[xing+4])<<24)|(unsigned(bytes[xing+5])<<16)|(unsigned(bytes[xing+6])<<8)|bytes[xing+7];
    const size_t lame=xing+8+((flags&1)?4:0)+((flags&2)?4:0)+((flags&4)?100:0)+((flags&8)?4:0);
    if(lame+24>bytes.size()||std::memcmp(bytes.data()+lame,"LAME",4))return false;
    const auto delay=(unsigned(bytes[lame+21])<<4)|(bytes[lame+22]>>4);
    const auto padding=((unsigned(bytes[lame+22])&15)<<8)|bytes[lame+23];
    return info.samples==expected+1152+delay+padding;
}
}
Mp3TranscodeResult TranscodeMp3(const std::vector<uint8_t>& source,const Quality& quality,uint64_t expected,
    const Mp3EncodingSettings& settings,std::vector<uint8_t>& output,const Mp3TranscodeGuard& guard,std::string& error) {
    std::vector<uint8_t>().swap(output);error.clear();
    if((quality.codec!=Codec::Flac&&quality.codec!=Codec::Vorbis)||quality.channels!=2||
       (quality.rate!=44100&&quality.rate!=48000)) {Error(error,"Unsupported MP3 conversion source format");return Result::Unsupported;}
    if(source.empty()||!expected||expected>uint64_t(quality.rate)*86400) {Error(error,"Invalid conversion source size or duration");return Result::Invalid;}
    Budget budget{guard};Result result=Result::Invalid;
    try {
        if(!budget.Admit(stack_workspace))result=budget.Failure();
        else {
            Memory pcm{budget};Encoding encoding{budget};
            if(!pcm.Resize(pcm_bytes))result=budget.Failure();
            else if(!encoding.Begin(quality.rate,settings,error))result=budget.denied||budget.cancelled?budget.Failure():
                AllocationError(error)?Result::MemoryDenied:Result::Unsupported;
            else {
                auto* samples=static_cast<float*>(pcm.value);
                result=quality.codec==Codec::Flac?DecodeFlac(source,quality,expected,encoding,budget,samples,error):
                    DecodeVorbis(source,quality,expected,encoding,budget,samples,error);
                if(result==Result::Complete) {
                    if(!budget.Current())result=Result::Cancelled;
                    else if(!encoding.encoder.Finish(expected,output,error)||!Gapless(output,quality,expected,error))result=Result::Invalid;
                    else if(!budget.Current())result=Result::Cancelled;
                }
            }
        }
    }catch(const std::bad_alloc&) {result=Result::MemoryDenied;}
    catch(...) {result=Result::Invalid;}
    if(result!=Result::Complete) {
        std::vector<uint8_t>().swap(output);
        if(error.empty())Error(error,result==Result::Cancelled?"MP3 conversion cancelled":result==Result::MemoryDenied?
            "MP3 conversion memory budget exhausted":result==Result::Unsupported?"Unsupported MP3 conversion source or settings":"Invalid or incomplete conversion source");
    }
    return result;
}
}
