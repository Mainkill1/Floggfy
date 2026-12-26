#include "../native/media/mp3_encoder.h"
#include "../native/media/mp3_stream.h"
#include "../native/media/mp3_header.h"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <vector>
using namespace history;
static std::vector<unsigned char> Encode(Mp3Conversion mode,unsigned rate,size_t chunk,const Mp3EncodingSettings& requested={}) {
    constexpr size_t frames=96000;
    std::vector<float> pcm(frames*2);
    uint32_t seed=8123;
    for(size_t i=0;i<frames;++i) {
        seed=seed*1664525+1013904223;
        // Alternate low and high complexity so VBR/ABR must adapt audio frames.
        pcm[i*2]=i>=frames/3&&i<frames*2/3?
            float(int(seed>>8)-8388608)/16777216.f:float(std::sin(i*0.037)*0.25);
        pcm[i*2+1]=float(std::sin(i*0.017)*0.2);
    }
    Mp3Encoder encoder;std::string error;
    const auto settings=Mp3SettingsFor(mode,requested);
    assert(encoder.Begin(mode,rate,requested,error));
    for(size_t at=0;at<frames;) {
        const auto take=std::min(chunk,frames-at);
        assert(encoder.Push(pcm.data()+at*2,take*2,16*1024*1024,error));at+=take;
    }
    assert(encoder.Frames()==frames);
    std::vector<unsigned char> output;
    assert(!encoder.Finish(frames+1,output,error)&&output.empty());
    if(!encoder.Finish(frames,output,error)) {
        std::fprintf(stderr,"Finish profile=%u rate=%u control=%u bitrate=%u V%u: %s\n",
            unsigned(mode),rate,unsigned(settings.mode),settings.bitrate,settings.vbr_quality,error.c_str());
        assert(false);
    }
    Mp3Info info;assert(InspectMp3Source(output.data(),output.size(),info,error)&&info.DeclaredComplete());
    assert(info.rate==rate&&info.channels==2);
    // The MPEG-1 stereo Xing/Info tag carries the exact input sample count.
    const size_t xing=info.audio_offset+4+32;
    assert(xing+8<=output.size());
    const bool cbr=settings.mode==Mp3RateControl::Cbr;
    assert(!std::memcmp(output.data()+xing,cbr?"Info":"Xing",4));
    const auto flags=(unsigned(output[xing+4])<<24)|(unsigned(output[xing+5])<<16)|
        (unsigned(output[xing+6])<<8)|output[xing+7];
    const size_t lame=xing+8+((flags&1)?4:0)+((flags&2)?4:0)+((flags&4)?100:0)+((flags&8)?4:0);
    assert(lame+24<=output.size()&&!std::memcmp(output.data()+lame,"LAME",4));
    assert((output[lame+9]&15)==(cbr?1:settings.mode==Mp3RateControl::Vbr?4:2));
    const unsigned delay=(unsigned(output[lame+21])<<4)|(output[lame+22]>>4);
    const unsigned padding=((unsigned(output[lame+22])&15)<<8)|output[lame+23];
    assert(info.samples==frames+1152+delay+padding);
    constexpr unsigned bitrates[]={0,32,40,48,56,64,80,96,112,128,160,192,224,256,320};
    unsigned bitrate_mask=0,frame_count=0;
    for(size_t at=info.audio_offset,end=at+info.audio_size;at<end;) {
        assert(end-at>=4);
        const Mp3FrameHeader header{(uint32_t(output[at])<<24)|(uint32_t(output[at+1])<<16)|
            (uint32_t(output[at+2])<<8)|output[at+3]};
        assert(!header.Error()&&header.FrameBytes()<=end-at);
        const auto bitrate=bitrates[header.BitrateIndex()];
        if(cbr)assert(bitrate==settings.bitrate);
        if(frame_count++) {
            bitrate_mask|=1u<<header.BitrateIndex(); // Exclude the completion tag frame.
            if(!cbr) {
                assert(!settings.min_bitrate||bitrate>=settings.min_bitrate);
                assert(!settings.max_bitrate||bitrate<=settings.max_bitrate);
            }
        }
        at+=header.FrameBytes();
    }
    assert(frame_count==info.frames);
    if(!cbr&&(!settings.min_bitrate||settings.min_bitrate!=settings.max_bitrate))
        assert(bitrate_mask&&(bitrate_mask&(bitrate_mask-1)));
    return output;
}
static void BuiltinProfiles() {
    constexpr struct {Mp3Conversion mode;Mp3RateControl control;unsigned value;} expected[]={
        {Mp3Conversion::V0,Mp3RateControl::Vbr,0},{Mp3Conversion::V1,Mp3RateControl::Vbr,1},
        {Mp3Conversion::V2,Mp3RateControl::Vbr,2},{Mp3Conversion::Abr256,Mp3RateControl::Abr,256},
        {Mp3Conversion::Cbr320,Mp3RateControl::Cbr,320},{Mp3Conversion::Cbr256,Mp3RateControl::Cbr,256}
    };
    for(unsigned rate:{44100u,48000u}) {
        std::vector<unsigned char> previous_vbr;
        for(const auto& preset:expected) {
            Mp3EncodingSettings settings;settings.mode=preset.control;
            if(preset.control==Mp3RateControl::Vbr)settings.vbr_quality=preset.value;
            else settings.bitrate=preset.value;
            assert(Mp3SettingsFor(preset.mode,{})==settings);
            const auto streamed=Encode(preset.mode,rate,137);
            assert(streamed==Encode(preset.mode,rate,96000));
            assert(streamed==Encode(Mp3Conversion::Custom,rate,137,settings));
            if(preset.control==Mp3RateControl::Vbr) {
                assert(previous_vbr.empty()||streamed!=previous_vbr);previous_vbr=streamed;
            }
        }
    }
}
static void CustomSettings() {
    Mp3EncodingSettings settings;
    settings.mode=Mp3RateControl::Cbr;
    for(unsigned bitrate:{96u,128u,192u,320u})for(unsigned rate:{44100u,48000u}) {
        settings.bitrate=bitrate;
        const auto streamed=Encode(Mp3Conversion::Custom,rate,137,settings);
        assert(streamed==Encode(Mp3Conversion::Custom,rate,96000,settings));
    }
    settings.mode=Mp3RateControl::Vbr;
    for(unsigned quality:{0u,1u,2u,3u,4u,5u,9u})for(unsigned rate:{44100u,48000u}) {
        settings.vbr_quality=quality;
        Encode(Mp3Conversion::Custom,rate,137,settings);
    }
    settings.mode=Mp3RateControl::Abr;
    for(unsigned bitrate:{32u,128u,145u,192u})for(unsigned rate:{44100u,48000u}) {
        settings.bitrate=bitrate;
        Encode(Mp3Conversion::Custom,rate,137,settings);
    }
    settings.mode=Mp3RateControl::Vbr;settings.vbr_quality=3;
    settings.min_bitrate=96;settings.max_bitrate=192;settings.lowpass_hz=16000;settings.highpass_hz=600;
    const auto filtered=Encode(Mp3Conversion::Custom,48000,137,settings);
    assert(filtered==Encode(Mp3Conversion::Custom,48000,96000,settings));
    settings.mode=Mp3RateControl::Abr;
    Encode(Mp3Conversion::Custom,44100,137,settings);
    // Every built-in profile discards custom controls except encoder effort.
    settings.encoder_quality=7;settings.bitrate=145;settings.vbr_quality=8;
    Mp3EncodingSettings effort;effort.encoder_quality=settings.encoder_quality;
    assert(Mp3SettingsFor(Mp3Conversion::Custom,settings)==settings);
    for(const auto& preset:kMp3Profiles) {
        if(preset.mode==Mp3Conversion::Custom)continue;
        assert(Encode(preset.mode,48000,137,settings)==Encode(preset.mode,48000,137,effort));
        const auto profile=Mp3SettingsFor(preset.mode,settings);
        assert(profile.encoder_quality==settings.encoder_quality&&!profile.min_bitrate&&!profile.max_bitrate&&
               !profile.lowpass_hz&&!profile.highpass_hz&&profile.mode==preset.control&&
               profile.vbr_quality==(preset.control==Mp3RateControl::Vbr?preset.value:0)&&
               profile.bitrate==(preset.control==Mp3RateControl::Vbr?192:preset.value));
    }
    Mp3Encoder encoder;std::string error;
    auto invalid=[&](Mp3EncodingSettings value) {
        assert(!encoder.Begin(Mp3Conversion::Custom,48000,value,error)&&!error.empty()&&!encoder.Capacity());
    };
    settings={};settings.mode=Mp3RateControl(3);invalid(settings);
    settings={};settings.bitrate=31;invalid(settings);
    settings.bitrate=321;invalid(settings);
    settings={};settings.mode=Mp3RateControl::Cbr;settings.bitrate=100;invalid(settings);
    settings={};settings.vbr_quality=10;invalid(settings);
    settings={};settings.encoder_quality=10;invalid(settings);
    settings={};settings.min_bitrate=100;invalid(settings);
    settings={};settings.max_bitrate=321;invalid(settings);
    settings={};settings.min_bitrate=192;settings.max_bitrate=96;invalid(settings);
    settings={};settings.lowpass_hz=22051;invalid(settings);
    settings={};settings.highpass_hz=22051;invalid(settings);
    settings={};settings.lowpass_hz=1000;settings.highpass_hz=1000;invalid(settings);
    settings.highpass_hz=2000;invalid(settings);
    settings={};settings.lowpass_hz=22050;
    assert(encoder.Begin(Mp3Conversion::Custom,44100,settings,error));
    for(auto bitrate:kMp3Bitrates) {
        settings={};settings.mode=Mp3RateControl::Cbr;settings.bitrate=bitrate;
        assert(encoder.Begin(Mp3Conversion::Custom,44100,settings,error)==(bitrate>=96));
    }
}
int main(int argc,char** argv) {
    const bool available=InitializeMp3Encoder(GetModuleHandleW(nullptr));
    if(argc>1&&!std::strcmp(argv[1],"--missing")) {
        assert(!available&&!Mp3EncoderAvailable());Mp3Encoder encoder;std::string error;
        assert(!encoder.Begin(Mp3Conversion::Cbr320,48000,2,error));
        std::puts("PASS: missing/incompatible optional LAME leaves conversion unavailable");return 0;
    }
    assert(available);
    BuiltinProfiles();
    CustomSettings();
    Mp3Encoder encoder;std::string error;float bad[]={std::numeric_limits<float>::quiet_NaN(),0};
    assert(!encoder.Begin(Mp3Conversion::Cbr320,96000,2,error));
    assert(!encoder.Begin(Mp3Conversion::Off,48000,2,error));
    assert(!encoder.Begin(Mp3Conversion(1),48000,2,error));
    assert(!encoder.Begin(Mp3Conversion(std::numeric_limits<unsigned>::max()),48000,2,error));
    assert(encoder.Begin(Mp3Conversion::Cbr320,48000,0,error));
    assert(encoder.Begin(Mp3Conversion::Cbr320,48000,9,error));
    assert(!encoder.Begin(Mp3Conversion::Cbr320,48000,10,error));
    assert(encoder.Begin(Mp3Conversion::Cbr320,48000,2,error));
    assert(!encoder.Push(bad,2,1024,error));
    assert(!encoder.Push(bad,1,1024,error));
    float silence[8192]{};
    assert(!encoder.Push(silence,8192,0,error));
    std::puts("PASS: V0/V1/V2, ABR256, CBR320/256 and isolated Custom settings; real rate-control tags, bitrate bounds, filters, preserved sample rates, exact gapless duration and chunk equivalence, invalid settings, PCM validation and memory limits");
}
