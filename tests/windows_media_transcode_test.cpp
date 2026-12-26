// Synthetic technical signals only; no playback, downloads or external audio.
#include "../native/media/media_transcode.h"
#include "../native/media/mp3_encoder.h"
#include "../native/media/mp3_stream.h"
#include "recording_fixture.h"
#include <ogg/ogg.h>
#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>

using namespace history;
namespace {
constexpr size_t MiB=1024*1024;
struct Gate {
    size_t limit=64*MiB,reserved=0,denials=0,calls=0,cancel_after=SIZE_MAX;
    static bool Reserve(void* context,size_t bytes) {
        auto& gate=*static_cast<Gate*>(context);
        if(bytes>gate.limit-gate.reserved){++gate.denials;return false;}
        gate.reserved+=bytes;return true;
    }
    static bool Current(void* context) {auto& gate=*static_cast<Gate*>(context);return gate.calls++<gate.cancel_after;}
    Mp3TranscodeGuard Guard(){return {this,Reserve,Current};}
};
void Little(std::vector<uint8_t>& bytes,uint32_t value) {
    for(unsigned i=0;i<4;++i)bytes.push_back(uint8_t(value>>(8*i)));
}
std::vector<uint8_t> LargeCommentOgg(size_t comment_bytes) {
    ogg_stream_state stream{};assert(ogg_stream_init(&stream,42)==0);
    std::vector<uint8_t> result;ogg_int64_t packet_number=0;
    const auto packet=[&](const std::vector<uint8_t>& bytes,bool bos,bool eos,ogg_int64_t granule,bool flush) {
        ogg_packet input{};input.packet=const_cast<unsigned char*>(bytes.data());input.bytes=long(bytes.size());
        input.b_o_s=bos;input.e_o_s=eos;input.granulepos=granule;input.packetno=packet_number++;
        assert(ogg_stream_packetin(&stream,&input)==0);
        ogg_page page{};
        while((flush?ogg_stream_flush(&stream,&page):ogg_stream_pageout(&stream,&page))!=0) {
            result.insert(result.end(),page.header,page.header+page.header_len);
            result.insert(result.end(),page.body,page.body+page.body_len);
        }
    };
    packet(recording_fixture::identification(),true,false,0,true);
    std::vector<uint8_t> comments{3,'v','o','r','b','i','s'};Little(comments,0);Little(comments,1);
    const std::string key="METADATA_BLOCK_PICTURE=";Little(comments,uint32_t(key.size()+comment_bytes));
    comments.insert(comments.end(),key.begin(),key.end());comments.insert(comments.end(),comment_bytes,'A');comments.push_back(1);
    packet(comments,false,false,0,true);packet(recording_fixture::setup(),false,false,0,true);
    for(unsigned i=0;i<1380;++i)packet({0},false,i==1379,i==1379?44100:32*i,i==1379);
    ogg_stream_clear(&stream);return result;
}
std::vector<float> Signal(unsigned rate,unsigned seconds) {
    std::vector<float> samples(size_t(rate)*seconds*2);uint32_t random=8123;
    for(size_t i=0;i<samples.size();++i) {
        random=random*1664525u+1013904223u;
        const auto value=int16_t((random>>16)/2-16384);
        samples[i]=float(value)/32768;
    }
    return samples;
}
std::vector<uint8_t> FlacSignal(const std::vector<float>& pcm,unsigned rate) {
    constexpr size_t block=4096;const auto frames=pcm.size()/2;
    std::vector<uint8_t> bytes{'f','L','a','C',128,0,0,34};bytes.resize(42);
    bytes[8]=bytes[10]=uint8_t(block>>8);bytes[9]=bytes[11]=uint8_t(block);
    const auto packed=(uint64_t(rate)<<44)|(uint64_t(1)<<41)|(uint64_t(15)<<36)|frames;
    for(unsigned i=0;i<8;++i)bytes[18+i]=uint8_t(packed>>(56-8*i));
    unsigned number=0;
    for(size_t at=0;at<frames;at+=block,++number) {
        const auto count=std::min(block,frames-at);std::vector<uint8_t> frame{0xff,0xf8,0x70,0x10};
        if(number<128)frame.push_back(uint8_t(number));
        else {frame.push_back(uint8_t(0xc0|(number>>6)));frame.push_back(uint8_t(0x80|(number&63)));}
        frame.push_back(uint8_t((count-1)>>8));frame.push_back(uint8_t(count-1));
        frame.push_back(uint8_t(recording_fixture::crc(frame,8,7)));
        for(unsigned channel=0;channel<2;++channel) {
            frame.push_back(2); // Verbatim 16-bit independent-channel subframe.
            for(size_t i=0;i<count;++i) {
                const auto value=uint16_t(int16_t(pcm[(at+i)*2+channel]*32768));
                frame.push_back(uint8_t(value>>8));frame.push_back(uint8_t(value));
            }
        }
        const auto crc=recording_fixture::crc(frame,16,0x8005);
        frame.push_back(uint8_t(crc>>8));frame.push_back(uint8_t(crc));bytes.insert(bytes.end(),frame.begin(),frame.end());
    }
    return bytes;
}
std::vector<uint8_t> Direct(const std::vector<float>& pcm,unsigned rate,const Mp3EncodingSettings& settings,size_t& peak) {
    Mp3Encoder encoder;std::string error;assert(encoder.Begin(Mp3Conversion::Custom,rate,settings,error));
    peak=encoder.Capacity();
    for(size_t at=0;at<pcm.size()/2;) {
        const auto count=std::min<size_t>(4096,pcm.size()/2-at),before=encoder.OutputCapacity();
        assert(encoder.Push(pcm.data()+at*2,count*2,64*MiB,error));
        peak=std::max(peak,encoder.Capacity()+(encoder.OutputCapacity()!=before?before:0));at+=count;
    }
    std::vector<uint8_t> output;assert(encoder.Finish(pcm.size()/2,output,error));return output;
}
void Check() {
    assert(InitializeMp3Encoder(GetModuleHandleW(nullptr)));
    {
        const auto source=recording_fixture::fixture();Gate gate;std::vector<uint8_t> output;std::string error;
        assert(TranscodeMp3(source,{Codec::Flac,44100,2,16,0},16,{},output,gate.Guard(),error)==Mp3TranscodeResult::Complete);
    }
    for(unsigned rate:{44100u,48000u}) {
        const auto pcm=Signal(rate,2);const auto source=FlacSignal(pcm,rate);
        for(auto control:{Mp3RateControl::Vbr,Mp3RateControl::Cbr,Mp3RateControl::Abr}) {
            Mp3EncodingSettings settings;settings.mode=control;settings.bitrate=192;
            Gate gate;std::vector<uint8_t> output;std::string error;
            const Quality quality{Codec::Flac,rate,2,16,0};
            const auto result=TranscodeMp3(source,quality,pcm.size()/2,settings,output,gate.Guard(),error);
            if(result!=Mp3TranscodeResult::Complete)std::fprintf(stderr,"FLAC result=%u error=%s\n",unsigned(result),error.c_str());
            assert(result==Mp3TranscodeResult::Complete);
            size_t direct_peak=0;assert(output==Direct(pcm,rate,settings,direct_peak)&&"block-decoded FLAC must equal LAME fed the same exact PCM");
            assert(gate.reserved>=Mp3Encoder::InitialCapacity()-32768+output.capacity());
            auto changed=source;changed.resize(changed.size()-4);Gate invalid;
            assert(TranscodeMp3(changed,quality,pcm.size()/2,settings,output,invalid.Guard(),error)==Mp3TranscodeResult::Invalid&&output.empty());
        }
    }
    for(size_t comment:{size_t(0),size_t(2*MiB)}) {
        const auto source=comment?LargeCommentOgg(comment):recording_fixture::ogg();
        Gate gate;gate.limit=6*MiB;std::vector<uint8_t> output;std::string error;
        const auto result=TranscodeMp3(source,{Codec::Vorbis,44100,2,0,0},44100,{},output,gate.Guard(),error);
        if(result!=Mp3TranscodeResult::Complete)std::fprintf(stderr,"Ogg comments=%zu result=%u error=%s\n",comment,unsigned(result),error.c_str());
        assert(result==Mp3TranscodeResult::Complete);
        size_t direct_peak=0;assert(output==Direct(std::vector<float>(44100*2),44100,{},direct_peak));
        assert(gate.reserved<6*MiB&&"large comments are charged explicitly, without32x expansion or full-track PCM");
    }
    const auto pcm=Signal(44100,16);const auto source=FlacSignal(pcm,44100);const Quality quality{Codec::Flac,44100,2,16,0};
    std::vector<uint8_t> output;std::string error;
    Gate small;small.limit=512*1024;
    assert(TranscodeMp3(source,quality,pcm.size()/2,{},output,small.Guard(),error)==Mp3TranscodeResult::MemoryDenied&&output.empty()&&small.denials);
    Gate growth;growth.limit=3*MiB;Mp3EncodingSettings cbr;cbr.mode=Mp3RateControl::Cbr;cbr.bitrate=320;
    assert(TranscodeMp3(source,quality,pcm.size()/2,cbr,output,growth.Guard(),error)==Mp3TranscodeResult::MemoryDenied&&output.empty()&&growth.denials);
    Gate cancelled;cancelled.cancel_after=20;
    assert(TranscodeMp3(source,quality,pcm.size()/2,{},output,cancelled.Guard(),error)==Mp3TranscodeResult::Cancelled&&output.empty());
    Gate guard;
    assert(TranscodeMp3(source,{Codec::Aac,44100,2,0,0},pcm.size()/2,{},output,guard.Guard(),error)==Mp3TranscodeResult::Unsupported);
    assert(TranscodeMp3(source,{Codec::Flac,44100,1,16,0},pcm.size()/2,{},output,guard.Guard(),error)==Mp3TranscodeResult::Unsupported);
    assert(TranscodeMp3(source,quality,pcm.size()/2-1,{},output,guard.Guard(),error)==Mp3TranscodeResult::Invalid&&output.empty());
    std::puts("PASS: deferred FLAC/Ogg block decode equals direct LAME PCM, both sample rates and VBR/CBR/ABR; bounded large comments, output-growth budget denial, cancellation, invalid/unsupported inputs");
}
struct Timing {double elapsed=0,cpu=0;size_t memory=0;};
uint64_t ThreadTime() {
    FILETIME creation{},exit{},kernel{},user{};assert(GetThreadTimes(GetCurrentThread(),&creation,&exit,&kernel,&user));
    return (uint64_t(kernel.dwHighDateTime)<<32)+kernel.dwLowDateTime+(uint64_t(user.dwHighDateTime)<<32)+user.dwLowDateTime;
}
void Benchmark() {
    assert(InitializeMp3Encoder(GetModuleHandleW(nullptr)));
    const auto pcm=Signal(48000,16);const auto source=FlacSignal(pcm,48000);Mp3EncodingSettings settings;
    const auto run=[&](bool deferred) {
        LARGE_INTEGER frequency{},begin{},end{};assert(QueryPerformanceFrequency(&frequency));
        const auto before=ThreadTime();QueryPerformanceCounter(&begin);size_t memory=0;
        std::vector<uint8_t> bytes;
        if(deferred) {
            Gate gate;std::string error;
            assert(TranscodeMp3(source,{Codec::Flac,48000,2,16,0},pcm.size()/2,settings,bytes,gate.Guard(),error)==Mp3TranscodeResult::Complete);
            memory=gate.reserved;
        } else bytes=Direct(pcm,48000,settings,memory);
        QueryPerformanceCounter(&end);const auto after=ThreadTime();
        return Timing{double(end.QuadPart-begin.QuadPart)*1000/double(frequency.QuadPart),double(after-before)/10000,memory};
    };
    run(false);run(true);std::array<std::array<Timing,7>,2> times{};
    for(unsigned i=0;i<7;++i)for(unsigned step=0;step<2;++step) {const auto mode=(step+i)%2;times[mode][i]=run(mode!=0);}
    for(unsigned mode=0;mode<2;++mode) {
        std::array<double,7> elapsed{};double cpu=0;size_t memory=0;
        for(unsigned i=0;i<7;++i){elapsed[i]=times[mode][i].elapsed;cpu+=times[mode][i].cpu;memory=std::max(memory,times[mode][i].memory);}
        std::sort(elapsed.begin(),elapsed.end());
        std::printf("BENCH: %s median_elapsed_ms=%.3f mean_thread_cpu_ms=%.3f budgeted_working_peak_bytes=%zu source_bytes=%zu frames=%zu\n",
            mode?"FLAC decode + LAME":"PCM -> LAME",elapsed[3],cpu/7,memory,source.size(),pcm.size()/2);
    }
    std::puts("BENCH: same16-second deterministic stereo PCM,48kHz,V0,4096-frame blocks,7 alternating runs after warmup; source generation excluded, source ownership excluded from budgeted working-memory figures (including the conservative LAME workspace); local observations only");
}
}
int main(int argc,char** argv) {
    if(argc==2&&!std::strcmp(argv[1],"--benchmark"))Benchmark();else {assert(argc==1);Check();}
}
