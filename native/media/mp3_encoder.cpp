#define WIN32_LEAN_AND_MEAN
#include "mp3_encoder.h"
#include "mp3_header.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>

namespace history { namespace {
// Public libmp3lame C ABI, audited against Mainkill1/LAME ba300134.
struct lame_global_struct;
using Lame=lame_global_struct*;
struct Api {
    HMODULE module=nullptr;
    Lame (*init)()=nullptr;
    int (*close)(Lame)=nullptr;
    int (*rate)(Lame,int)=nullptr;
    int (*channels)(Lame,int)=nullptr;
    int (*quality)(Lame,int)=nullptr;
    int (*vbr)(Lame,int)=nullptr;
    int (*bitrate)(Lame,int)=nullptr;
    int (*average)(Lame,int)=nullptr;
    int (*vbr_tag)(Lame,int)=nullptr;
    int (*replay_gain)(Lame,int)=nullptr;
    void (*id3)(Lame,int)=nullptr;
    int (*params)(Lame)=nullptr;
    int (*encode)(Lame,const float*,int,unsigned char*,int)=nullptr;
    int (*flush)(Lame,unsigned char*,int)=nullptr;
    size_t (*tag)(const lame_global_struct*,unsigned char*,size_t)=nullptr;
} api;
INIT_ONCE once=INIT_ONCE_STATIC_INIT;
template<class Function> bool Resolve(HMODULE module,const char* name,Function& function) {
    auto address=GetProcAddress(module,name);
    static_assert(sizeof(function)==sizeof(address));
    std::memcpy(&function,&address,sizeof(function));return function!=nullptr;
}
BOOL CALLBACK LoadEncoder(PINIT_ONCE,void* owner,void**) {
    try {
        std::wstring path(32768,L'\0');
        const auto size=GetModuleFileNameW(static_cast<HMODULE>(owner),path.data(),DWORD(path.size()));
        if(!size||size>=path.size())return TRUE;
        path.resize(size);const auto slash=path.find_last_of(L"\\/");
        if(slash==path.npos)return TRUE;
        path.resize(slash+1);path+=L"libmp3lame.dll";
        const auto module=LoadLibraryExW(path.c_str(),nullptr,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_SYSTEM32);
        if(!module)return TRUE;
        Api loaded;
        const bool complete=
            Resolve(module,"lame_init",loaded.init)&&Resolve(module,"lame_close",loaded.close)&&
            Resolve(module,"lame_set_in_samplerate",loaded.rate)&&Resolve(module,"lame_set_num_channels",loaded.channels)&&
            Resolve(module,"lame_set_quality",loaded.quality)&&Resolve(module,"lame_set_VBR",loaded.vbr)&&
            Resolve(module,"lame_set_brate",loaded.bitrate)&&Resolve(module,"lame_set_VBR_mean_bitrate_kbps",loaded.average)&&
            Resolve(module,"lame_set_bWriteVbrTag",loaded.vbr_tag)&&Resolve(module,"lame_set_findReplayGain",loaded.replay_gain)&&
            Resolve(module,"lame_set_write_id3tag_automatic",loaded.id3)&&Resolve(module,"lame_init_params",loaded.params)&&
            Resolve(module,"lame_encode_buffer_interleaved_ieee_float",loaded.encode)&&
            Resolve(module,"lame_encode_flush",loaded.flush)&&Resolve(module,"lame_get_lametag_frame",loaded.tag);
        if(!complete){FreeLibrary(module);return TRUE;}
        // Retain this replaceable library while encoder sessions may be alive.
        loaded.module=module;api=loaded;mp3_encoder_available.store(true,std::memory_order_release);
    }catch(...) {/* Missing or unusable optional libraries leave native saving available. */}
    return TRUE;
}
constexpr size_t packet_bytes=32768,encoder_workspace=2*1024*1024;
bool Error(std::string& error,const char* detail){error=detail;return false;}
}

bool InitializeMp3Encoder(HMODULE owner) noexcept {
    InitOnceExecuteOnce(&once,LoadEncoder,owner,nullptr);return Mp3EncoderAvailable();
}
struct Mp3Encoder::State {
    Lame handle=nullptr;
    uint64_t frames=0;
    std::vector<uint8_t> bytes;
    std::array<unsigned char,packet_bytes> packet{};
    ~State(){if(handle)api.close(handle);}
    bool Append(int count,size_t budget,std::string& error) {
        if(count<0||size_t(count)>packet.size())return Error(error,"LAME encoding failed");
        if(size_t(count)>std::numeric_limits<size_t>::max()-bytes.size()-packet.size())return Error(error,"MP3 size overflow");
        const auto required=bytes.size()+size_t(count)+packet.size(); // Always retain flush headroom.
        if(required>bytes.capacity()) {
            if(required-bytes.capacity()>budget)return Error(error,"MP3 memory budget exhausted");
            auto capacity=std::max(required,bytes.capacity()*2);
            if(capacity-bytes.capacity()>budget)capacity=required;
            bytes.reserve(capacity);
        }
        bytes.insert(bytes.end(),packet.begin(),packet.begin()+count);return true;
    }
};
Mp3Encoder::Mp3Encoder()=default;
Mp3Encoder::~Mp3Encoder()=default;
bool Mp3Encoder::Begin(Mp3Conversion mode,unsigned rate,unsigned quality,std::string& error) {
    state_.reset();error.clear();
    if(!Mp3EncoderAvailable())return Error(error,"LAME DLL unavailable");
    if(unsigned(mode)<1||unsigned(mode)>4||quality>9||(rate!=44100&&rate!=48000))
        return Error(error,"Unsupported MP3 conversion settings");
    try {
        auto next=std::make_unique<State>();next->handle=api.init();
        if(!next->handle)return Error(error,"LAME initialization failed");
        const auto handle=next->handle;
        const int bitrate=mode==Mp3Conversion::Abr256||mode==Mp3Conversion::Cbr256?256:320;
        const bool abr=mode==Mp3Conversion::Abr256||mode==Mp3Conversion::Abr320;
        // vbr_off=0 and vbr_abr=3 are public enum values in lame.h.
        if(api.rate(handle,int(rate))<0||api.channels(handle,2)<0||api.quality(handle,int(quality))<0||
           api.vbr(handle,abr?3:0)<0||api.bitrate(handle,bitrate)<0||api.average(handle,bitrate)<0||
           api.vbr_tag(handle,1)<0||api.replay_gain(handle,0)<0)
            return Error(error,"LAME rejected encoder settings");
        api.id3(handle,0); // Floggfy writes its existing metadata after validation.
        if(api.params(handle)<0)return Error(error,"LAME parameter initialization failed");
        next->bytes.reserve(packet_bytes);state_=std::move(next);return true;
    }catch(...){return Error(error,"MP3 allocation failed");}
}
bool Mp3Encoder::Push(const float* stereo,size_t floats,size_t budget,std::string& error) {
    if(!state_||!stereo||floats%2)return Error(error,"Invalid stereo PCM chunk");
    for(size_t i=0;i<floats;++i)
        if(!std::isfinite(stereo[i])||std::fabs(stereo[i])>8)return Error(error,"Invalid normalized PCM sample");
    try {
        while(floats) {
            const auto frames=std::min(size_t(4096),floats/2);
            const auto before=state_->bytes.capacity();
            const int count=api.encode(state_->handle,stereo,int(frames),state_->packet.data(),int(state_->packet.size()));
            if(!state_->Append(count,budget,error)){state_.reset();return false;}
            budget-=state_->bytes.capacity()-before;
            state_->frames+=frames;stereo+=frames*2;floats-=frames*2;
        }
        return true;
    }catch(...){state_.reset();return Error(error,"MP3 allocation failed");}
}
bool Mp3Encoder::Finish(uint64_t expected_frames,std::vector<uint8_t>& output,std::string& error) {
    if(!state_||!expected_frames||state_->frames!=expected_frames)return Error(error,"Incomplete PCM recording");
    const auto failed=[&](const char* detail){state_.reset();return Error(error,detail);};
    try {
        const int count=api.flush(state_->handle,state_->packet.data(),int(state_->packet.size()));
        if(count<0||size_t(count)>state_->packet.size()||size_t(count)>state_->bytes.capacity()-state_->bytes.size())
            return failed("LAME flush failed");
        state_->bytes.insert(state_->bytes.end(),state_->packet.begin(),state_->packet.begin()+count);
        const auto count_tag=api.tag(state_->handle,state_->packet.data(),state_->packet.size());
        if(count_tag<4||count_tag>state_->packet.size()||count_tag>state_->bytes.size())return failed("LAME completion tag missing");
        const auto* p=state_->packet.data();
        const Mp3FrameHeader header{(uint32_t(p[0])<<24)|(uint32_t(p[1])<<16)|(uint32_t(p[2])<<8)|p[3]};
        if(header.Error()||header.FrameBytes()!=count_tag)return failed("Invalid LAME completion frame");
        std::copy_n(state_->packet.data(),count_tag,state_->bytes.data());
        output=std::move(state_->bytes);state_.reset();return true;
    }catch(...){return failed("MP3 finalization failed");}
}
uint64_t Mp3Encoder::Frames() const noexcept {return state_?state_->frames:0;}
size_t Mp3Encoder::Capacity() const noexcept {return state_?encoder_workspace+sizeof(State)+state_->bytes.capacity():0;}
size_t Mp3Encoder::InitialCapacity() noexcept {return encoder_workspace+sizeof(State)+packet_bytes;}
}
