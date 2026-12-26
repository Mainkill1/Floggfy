// Decode an original technical test tone with the Windows OS MP3 decoder.
#define WIN32_LEAN_AND_MEAN
#include "../native/media/mp3_encoder.h"
#include "../native/media/mp3_stream.h"
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <stdexcept>

namespace {
constexpr unsigned rate=48000,channels=2;
constexpr size_t frames=rate*2,max_alignment=2304;
constexpr double pi=3.14159265358979323846;
struct Gap:std::runtime_error {using std::runtime_error::runtime_error;};
void Require(bool valid,const char* message) {if(!valid)throw std::runtime_error(message);}
void Check(HRESULT result,const char* operation) {
    if(SUCCEEDED(result))return;
    char message[160];std::snprintf(message,sizeof(message),"%s: HRESULT 0x%08lx",operation,static_cast<unsigned long>(result));
    if(result==MF_E_TOPO_CODEC_NOT_FOUND||result==REGDB_E_CLASSNOTREG)throw Gap(message);
    throw std::runtime_error(message);
}
template<class T> struct Com {
    T* value=nullptr;
    ~Com(){if(value)value->Release();}
    T** Out(){if(value)value->Release();value=nullptr;return &value;}
    T* operator->() const {return value;}
};
template<class T> bool Resolve(HMODULE module,const char* name,T& function) {
    auto address=GetProcAddress(module,name);
    static_assert(sizeof(function)==sizeof(address));
    std::memcpy(&function,&address,sizeof(function));return function!=nullptr;
}
struct MediaFoundation {
    HMODULE platform=nullptr,readwrite=nullptr;
    decltype(&MFStartup) startup=nullptr;
    decltype(&MFShutdown) shutdown=nullptr;
    decltype(&MFCreateMediaType) create_type=nullptr;
    decltype(&MFCreateSourceReaderFromURL) create_reader=nullptr;
    bool started=false;
    ~MediaFoundation() {
        if(started)shutdown();
        if(readwrite)FreeLibrary(readwrite);
        if(platform)FreeLibrary(platform);
    }
    void Start() {
        platform=LoadLibraryExW(L"mfplat.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
        readwrite=LoadLibraryExW(L"mfreadwrite.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
        if(!platform||!readwrite||!Resolve(platform,"MFStartup",startup)||!Resolve(platform,"MFShutdown",shutdown)||
           !Resolve(platform,"MFCreateMediaType",create_type)||!Resolve(readwrite,"MFCreateSourceReaderFromURL",create_reader))
            throw Gap("Windows Media Foundation is unavailable");
        const auto result=startup(MF_VERSION,MFSTARTUP_FULL);
        if(FAILED(result))throw Gap("Windows Media Foundation could not start");
        started=true;
    }
};
struct TemporaryMp3 {
    std::wstring path;
    TemporaryMp3(unsigned profile,unsigned quality,const std::vector<std::uint8_t>& bytes) {
        wchar_t temporary[MAX_PATH];const auto length=GetTempPathW(MAX_PATH,temporary);
        Require(length&&length<MAX_PATH,"Windows TEMP is unavailable");
        path=std::wstring(temporary)+L"Floggfy-mp3-decode-"+std::to_wstring(GetCurrentProcessId())+L"-"+
            std::to_wstring(profile)+L"-q"+std::to_wstring(quality)+L".mp3";
        const auto file=CreateFileW(path.c_str(),GENERIC_WRITE,0,nullptr,CREATE_ALWAYS,FILE_ATTRIBUTE_TEMPORARY,nullptr);
        Require(file!=INVALID_HANDLE_VALUE,"Could not create synthetic MP3 in Windows TEMP");
        DWORD written=0;const bool ok=WriteFile(file,bytes.data(),DWORD(bytes.size()),&written,nullptr)&&written==bytes.size();
        CloseHandle(file);Require(ok,"Could not write synthetic MP3");
    }
    ~TemporaryMp3(){DeleteFileW(path.c_str());}
};
std::vector<std::int16_t> Decode(MediaFoundation& mf,const std::wstring& path) {
    Com<IMFSourceReader> reader;
    Check(mf.create_reader(path.c_str(),nullptr,reader.Out()),"Open synthetic MP3");
    Check(reader->SetStreamSelection(DWORD(MF_SOURCE_READER_ALL_STREAMS),FALSE),"Deselect streams");
    Check(reader->SetStreamSelection(DWORD(MF_SOURCE_READER_FIRST_AUDIO_STREAM),TRUE),"Select audio stream");
    Com<IMFMediaType> type;
    Check(mf.create_type(type.Out()),"Create PCM media type");
    Check(type->SetGUID(MF_MT_MAJOR_TYPE,MFMediaType_Audio),"Set audio type");
    Check(type->SetGUID(MF_MT_SUBTYPE,MFAudioFormat_PCM),"Set PCM format");
    Check(type->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS,channels),"Set stereo output");
    Check(type->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND,rate),"Set PCM sample rate");
    Check(type->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE,16),"Set PCM depth");
    Check(type->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT,channels*2),"Set PCM alignment");
    Check(type->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND,rate*channels*2),"Set PCM byte rate");
    Check(reader->SetCurrentMediaType(DWORD(MF_SOURCE_READER_FIRST_AUDIO_STREAM),nullptr,type.value),"Select decoded PCM format");
    const size_t maximum_samples=(frames+max_alignment*2)*channels;
    std::vector<std::int16_t> decoded;decoded.reserve(maximum_samples);
    for(unsigned reads=0;reads<1000;++reads) {
        DWORD flags=0;Com<IMFSample> sample;
        Check(reader->ReadSample(DWORD(MF_SOURCE_READER_FIRST_AUDIO_STREAM),0,nullptr,&flags,nullptr,sample.Out()),"Decode MP3 sample");
        Require(!(flags&MF_SOURCE_READERF_ERROR),"Windows decoder reported a stream error");
        if(sample.value) {
            Com<IMFMediaBuffer> buffer;Check(sample->ConvertToContiguousBuffer(buffer.Out()),"Read decoded PCM buffer");
            DWORD length=0;Check(buffer->GetCurrentLength(&length),"Read decoded PCM byte count");
            Require(length%(channels*sizeof(std::int16_t))==0,"Decoded PCM has an incomplete stereo frame");
            const auto count=length/sizeof(std::int16_t);
            Require(count<=maximum_samples-decoded.size(),"Decoded PCM exceeded the bounded fixture buffer");
            BYTE* data=nullptr;Check(buffer->Lock(&data,nullptr,nullptr),"Lock decoded PCM");
            const auto before=decoded.size();decoded.resize(before+count);
            std::memcpy(decoded.data()+before,data,length);
            Check(buffer->Unlock(),"Unlock decoded PCM");
        }
        if(flags&MF_SOURCE_READERF_ENDOFSTREAM)return decoded;
    }
    throw std::runtime_error("Windows decoder did not reach the end of the synthetic MP3");
}
double Correlation(const std::vector<float>& source,const std::vector<std::int16_t>& decoded,
                   int lag,unsigned channel,size_t first,size_t count) {
    double xy=0,xx=0,yy=0;
    for(size_t i=first;i<first+count;++i) {
        const auto x=double(source[i*channels+channel]);
        const auto y=double(decoded[size_t(int(i)+lag)*channels+channel])/32768;
        xy+=x*y;xx+=x*x;yy+=y*y;
    }
    return xx&&yy?xy/std::sqrt(xx*yy):0;
}
void Verify(unsigned profile,unsigned quality,const std::vector<float>& source,const std::vector<std::int16_t>& decoded,
            const std::vector<std::uint8_t>& bytes,bool attenuated=false) {
    history::Mp3Info info;std::string error;
    if(!history::InspectMp3Source(bytes.data(),bytes.size(),info,error))throw std::runtime_error(error);
    Require(info.DeclaredComplete()&&info.rate==rate&&info.channels==channels,"Encoded MP3 framing is incomplete");
    // This fixture is MPEG-1 stereo: its Xing/Info fields follow 32 side-info bytes.
    const size_t xing=info.audio_offset+4+32;
    Require(xing+8<=bytes.size(),"Missing MP3 completion tag");
    Require(!std::memcmp(bytes.data()+xing,"Xing",4)||!std::memcmp(bytes.data()+xing,"Info",4),"Missing Xing/Info header");
    const auto flags=(unsigned(bytes[xing+4])<<24)|(unsigned(bytes[xing+5])<<16)|(unsigned(bytes[xing+6])<<8)|bytes[xing+7];
    const size_t lame=xing+8+((flags&1)?4:0)+((flags&2)?4:0)+((flags&4)?100:0)+((flags&8)?4:0);
    Require(lame+24<=bytes.size()&&!std::memcmp(bytes.data()+lame,"LAME",4),"Missing LAME encoder delay/padding");
    const unsigned delay=(unsigned(bytes[lame+21])<<4)|(bytes[lame+22]>>4);
    const unsigned padding=((unsigned(bytes[lame+22])&15)<<8)|bytes[lame+23];
    Require(info.samples>=1152+delay+padding,"Invalid LAME delay/padding bounds");
    const auto gapless_frames=info.samples-1152-delay-padding;
    Require(gapless_frames==frames,"LAME gapless duration does not equal the complete two-second input");
    const auto decoded_frames=decoded.size()/channels;
    // Windows can retain encoder padding and decode the CBR Info frame. Bound
    // its output by exact gapless input and the actual encoded MPEG sample count.
    Require(decoded_frames>=gapless_frames&&decoded_frames<=info.samples,"Decoded duration is outside the encoded gapless/framing bounds");
    std::printf("profile=%u quality=%u encoded_samples=%llu gapless_samples=%llu delay=%u padding=%u\n",profile,quality,
                static_cast<unsigned long long>(info.samples),static_cast<unsigned long long>(gapless_frames),delay,padding);
    if(attenuated) {
        const size_t first=max_alignment*2,last=std::min(frames,decoded_frames)-max_alignment*2;
        for(unsigned channel=0;channel<channels;++channel) {
            double squares=0;
            for(size_t i=first;i<last;++i) {
                const auto value=double(decoded[i*channels+channel])/32768;squares+=value*value;
            }
            const auto rms=std::sqrt(squares/double(last-first));
            Require(rms<0.01,"Requested filter did not attenuate the out-of-band test tone");
            std::printf("profile=%u channel=%u filtered RMS=%.6f\n",profile,channel,rms);
        }
        return;
    }
    int best_lag=0;double best=-1;
    for(int lag=-int(max_alignment);lag<=int(max_alignment);++lag) {
        const auto correlation=Correlation(source,decoded,lag,0,max_alignment,4096);
        if(correlation>best){best=correlation;best_lag=lag;}
    }
    const size_t first=max_alignment*2,last=std::min(frames,decoded_frames)-max_alignment*2;
    for(unsigned channel=0;channel<channels;++channel) {
        double squares=0,first_crossing=0,last_crossing=0;unsigned crossings=0;
        for(size_t i=first;i<last;++i) {
            const double current=double(decoded[i*channels+channel])/32768;
            const double previous=double(decoded[(i-1)*channels+channel])/32768;
            squares+=current*current;
            if(previous<=0&&current>0) {
                const auto crossing=double(i-1)-previous/(current-previous);
                if(!crossings)first_crossing=crossing;
                last_crossing=crossing;++crossings;
            }
        }
        Require(crossings>2,"Decoded tone has too few zero crossings");
        const auto frequency=(crossings-1)*rate/(last_crossing-first_crossing);
        const auto rms=std::sqrt(squares/double(last-first));
        const auto expected_rms=(channel==0?0.35:0.20)/std::sqrt(2.0);
        const auto correlation=Correlation(source,decoded,best_lag,channel,first,last-first);
        Require(std::abs(frequency-1000)<2,"Decoded test tone frequency changed");
        Require(std::abs(rms/expected_rms-1)<0.08,"Decoded channel level changed");
        Require(correlation>0.995,"Decoded waveform correlation is too low");
        std::printf("profile=%u quality=%u channel=%u frames=%zu frequency=%.2f Hz RMS=%.4f correlation=%.6f alignment=%d\n",
                    profile,quality,channel,decoded_frames,frequency,rms,correlation,best_lag);
    }
}
}
int main() {
    const auto com=CoInitializeEx(nullptr,COINIT_MULTITHREADED);
    if(FAILED(com)){std::fprintf(stderr,"GAP: Windows COM could not initialize\n");return 77;}
    int result=0;
    try {
        MediaFoundation mf;mf.Start();
        Require(history::InitializeMp3Encoder(GetModuleHandleW(nullptr)),"Optional libmp3lame.dll is missing or invalid beside this test executable");
        std::vector<float> source(frames*channels);
        for(size_t i=0;i<frames;++i) {
            source[i*channels]=float(0.35*std::sin(2*pi*1000*double(i)/rate));
            source[i*channels+1]=float(0.20*std::sin(2*pi*1000*double(i)/rate+0.4));
        }
        struct Case {
            const char* name;
            history::Mp3Conversion profile;
            history::Mp3EncodingSettings settings;
            bool attenuated=false;
        };
        std::vector<Case> cases{{"V0",history::Mp3Conversion::V0,{}},
            {"V1",history::Mp3Conversion::V1,{}},{"V2",history::Mp3Conversion::V2,{}},
            {"ABR 256",history::Mp3Conversion::Abr256,{}},
            {"CBR 256",history::Mp3Conversion::Cbr256,{}},{"CBR 320",history::Mp3Conversion::Cbr320,{}}};
        history::Mp3EncodingSettings settings;settings.mode=history::Mp3RateControl::Cbr;
        settings.bitrate=96;cases.push_back({"custom CBR 96",history::Mp3Conversion::Custom,settings});
        settings.bitrate=192;cases.push_back({"custom CBR 192",history::Mp3Conversion::Custom,settings});
        settings.mode=history::Mp3RateControl::Vbr;settings.vbr_quality=5;
        cases.push_back({"custom VBR V5",history::Mp3Conversion::Custom,settings});
        settings.mode=history::Mp3RateControl::Abr;settings.bitrate=128;
        cases.push_back({"custom ABR 128",history::Mp3Conversion::Custom,settings});
        settings.mode=history::Mp3RateControl::Vbr;settings.vbr_quality=3;
        settings.min_bitrate=96;settings.max_bitrate=192;settings.lowpass_hz=16000;settings.highpass_hz=600;
        cases.push_back({"custom bounded VBR with passband filters",history::Mp3Conversion::Custom,settings});
        settings={};settings.mode=history::Mp3RateControl::Cbr;settings.bitrate=192;settings.lowpass_hz=500;
        cases.push_back({"custom lowpass 500 Hz rejects 1000 Hz",history::Mp3Conversion::Custom,settings,true});
        settings.lowpass_hz=0;settings.highpass_hz=3000;
        cases.push_back({"custom highpass 3000 Hz rejects 1000 Hz",history::Mp3Conversion::Custom,settings,true});
        for(const auto& test:cases) {
            std::printf("case=%s\n",test.name);
            history::Mp3Encoder encoder;std::string error;
            if(!encoder.Begin(test.profile,rate,test.settings,error))throw std::runtime_error(error);
            for(size_t at=0;at<frames;) {
                const auto take=std::min<size_t>(137,frames-at);
                if(!encoder.Push(source.data()+at*channels,take*channels,16*1024*1024,error))throw std::runtime_error(error);
                at+=take;
            }
            std::vector<std::uint8_t> bytes;
            if(!encoder.Finish(frames,bytes,error))throw std::runtime_error(error);
            TemporaryMp3 file(unsigned(test.profile),test.settings.encoder_quality,bytes);
            Verify(unsigned(test.profile),test.settings.encoder_quality,source,Decode(mf,file.path),bytes,test.attenuated);
        }
        std::puts("PASS: Windows Media Foundation decodes built-in and custom VBR/CBR/ABR with correct duration, stereo levels, frequency, waveform and requested filter attenuation");
    }catch(const Gap& error){std::fprintf(stderr,"GAP: Media Foundation MP3 decode unavailable: %s\n",error.what());result=77;}
    catch(const std::exception& error){std::fprintf(stderr,"FAIL: MP3 audio decode: %s\n",error.what());result=1;}
    CoUninitialize();return result;
}
