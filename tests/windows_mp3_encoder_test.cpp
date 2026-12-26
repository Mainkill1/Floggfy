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
static std::vector<unsigned char> Encode(Mp3Conversion mode,unsigned rate,size_t chunk) {
    constexpr size_t frames=48000;
    std::vector<float> pcm(frames*2);
    uint32_t seed=8123;
    for(size_t i=0;i<frames;++i) {
        seed=seed*1664525+1013904223;
        pcm[i*2]=float(int(seed>>8)-8388608)/16777216.f;
        pcm[i*2+1]=float(std::sin(i*0.017)*0.2);
    }
    Mp3Encoder encoder;std::string error;
    assert(encoder.Begin(mode,rate,2,error));
    for(size_t at=0;at<frames;) {
        const auto take=std::min(chunk,frames-at);
        assert(encoder.Push(pcm.data()+at*2,take*2,16*1024*1024,error));at+=take;
    }
    assert(encoder.Frames()==frames);
    std::vector<unsigned char> output;
    assert(!encoder.Finish(frames+1,output,error)&&output.empty());
    assert(encoder.Finish(frames,output,error));
    Mp3Info info;assert(InspectMp3Source(output.data(),output.size(),info,error)&&info.DeclaredComplete());
    assert(info.rate==rate&&info.channels==2);
    const auto expected=mode==Mp3Conversion::Cbr256?13u:14u;
    if(mode==Mp3Conversion::Cbr256||mode==Mp3Conversion::Cbr320)
        for(size_t at=0;at<output.size();) {
            const Mp3FrameHeader header{(uint32_t(output[at])<<24)|(uint32_t(output[at+1])<<16)|
                (uint32_t(output[at+2])<<8)|output[at+3]};
            assert(!header.Error()&&header.BitrateIndex()==expected);at+=header.FrameBytes();
        }
    return output;
}
int main(int argc,char** argv) {
    const bool available=InitializeMp3Encoder(GetModuleHandleW(nullptr));
    if(argc>1&&!std::strcmp(argv[1],"--missing")) {
        assert(!available&&!Mp3EncoderAvailable());Mp3Encoder encoder;std::string error;
        assert(!encoder.Begin(Mp3Conversion::Cbr320,48000,2,error));
        std::puts("PASS: missing/incompatible optional LAME leaves conversion unavailable");return 0;
    }
    assert(available);
    for(unsigned mode=1;mode<=4;++mode)for(unsigned rate:{44100u,48000u}) {
        const auto streamed=Encode(Mp3Conversion(mode),rate,137);
        assert(streamed==Encode(Mp3Conversion(mode),rate,48000));
    }
    Mp3Encoder encoder;std::string error;float bad[]={std::numeric_limits<float>::quiet_NaN(),0};
    assert(!encoder.Begin(Mp3Conversion::Cbr320,96000,2,error));
    assert(!encoder.Begin(Mp3Conversion::Off,48000,2,error));
    assert(encoder.Begin(Mp3Conversion::Cbr320,48000,2,error));
    assert(!encoder.Push(bad,2,1024,error));
    assert(!encoder.Push(bad,1,1024,error));
    float silence[8192]{};
    assert(!encoder.Push(silence,8192,0,error));
    std::puts("PASS: four MP3 profiles, exact chunk equivalence, complete headers, PCM validation and memory limits");
}
