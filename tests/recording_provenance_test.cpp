#include "../native/media/recording_provenance.h"
#include <cstdio>
#include <cstdlib>

using namespace history;
static void Expect(const std::string& actual,const char* expected) {
    if(actual==expected)return;
    std::fprintf(stderr,"expected: %s\nactual:   %s\n",expected,actual.c_str());
    std::exit(1);
}
static void SourceDescriptionsKeepCodecFacts() {
    Expect(SourceQualityDescription({Codec::Flac,44100,2,24,0}),"FLAC - Lossless - 44.1 kHz - 24-bit");
    Expect(SourceQualityDescription({Codec::Flac,44100,2,16,0}),"FLAC - Lossless - 44.1 kHz - 16-bit");
    Expect(SourceQualityDescription({Codec::Flac,48000,2,24,0}),"FLAC - Lossless - 48 kHz - 24-bit");
    Expect(SourceQualityDescription({Codec::Flac,11025,1,16,0}),"FLAC - Lossless - 11.025 kHz - 16-bit");
    Expect(SourceQualityDescription({Codec::Flac,88200,2,24,0}),"FLAC - Lossless - 88.2 kHz - 24-bit");
    Expect(SourceQualityDescription({Codec::Flac,192000,2,24,0}),"FLAC - Lossless - 192 kHz - 24-bit");
    Expect(SourceQualityDescription({Codec::Flac,0,0,0,0}),"FLAC - Lossless");
    Expect(SourceQualityDescription({Codec::Flac,44100,0,0,0}),"FLAC - Lossless - 44.1 kHz");
    Expect(SourceQualityDescription({Codec::Flac,0,0,24,0}),"FLAC - Lossless - 24-bit");
    Expect(SourceQualityDescription({Codec::Vorbis,44100,2,0,96000}),"OGG - Normal - VBR");
    Expect(SourceQualityDescription({Codec::Vorbis,44100,2,24,160000}),"OGG - High - VBR");
    Expect(SourceQualityDescription({Codec::Vorbis,48000,2,0,320000}),"OGG - Very high - VBR");
    Expect(SourceQualityDescription({Codec::Vorbis,44100,2,0,160001}),"OGG - VBR");
    Expect(SourceQualityDescription({Codec::Vorbis,44100,2,0,128000}),"OGG - VBR");
    Expect(SourceQualityDescription({}),"OGG - VBR");
    Expect(SourceQualityDescription({Codec::Mp3,44100,2,24,320000}),"MP3 - Lossy");
    Expect(SourceQualityDescription({Codec::Aac,48000,2,24,160000}),"AAC - Lossy");
    Expect(SourceQualityDescription({static_cast<Codec>(99),0,0,0,0}),"Unknown");
}
static void EncoderDescriptionsKeepRateControl() {
    Mp3EncodingSettings encoding;
    Expect(Mp3EncoderDescription(encoding),"LAME VBR V0");
    encoding.vbr_quality=5;encoding.bitrate=320;
    Expect(Mp3EncoderDescription(encoding),"LAME VBR V5");
    encoding.mode=Mp3RateControl::Cbr;encoding.bitrate=96;
    Expect(Mp3EncoderDescription(encoding),"LAME CBR 96 kbps");
    encoding.bitrate=320;
    Expect(Mp3EncoderDescription(encoding),"LAME CBR 320 kbps");
    encoding.mode=Mp3RateControl::Abr;encoding.bitrate=160;
    Expect(Mp3EncoderDescription(encoding),"LAME ABR 160 kbps target (variable)");
    encoding.bitrate=145;
    Expect(Mp3EncoderDescription(encoding),"LAME ABR 145 kbps target (variable)");
    encoding={};encoding.encoder_quality=0;
    Expect(Mp3EncoderDescription(encoding),"LAME VBR V0; effort 0");
    encoding.encoder_quality=9;
    Expect(Mp3EncoderDescription(encoding),"LAME VBR V0; effort 9");
}
static void EncoderDescriptionsIncludeAppliedTuning() {
    Mp3EncodingSettings encoding;
    encoding.vbr_quality=5;encoding.encoder_quality=0;
    encoding.min_bitrate=96;encoding.max_bitrate=256;
    encoding.lowpass_hz=18000;encoding.highpass_hz=100;
    Expect(Mp3EncoderDescription(encoding),
        "LAME VBR V5; effort 0; bounds 96-256 kbps; lowpass 18000 Hz; highpass 100 Hz");
    encoding={};encoding.min_bitrate=32;
    Expect(Mp3EncoderDescription(encoding),"LAME VBR V0; min 32 kbps");
    encoding.min_bitrate=0;encoding.max_bitrate=320;
    Expect(Mp3EncoderDescription(encoding),"LAME VBR V0; max 320 kbps");
    encoding.mode=Mp3RateControl::Abr;encoding.bitrate=160;encoding.min_bitrate=96;encoding.max_bitrate=192;
    Expect(Mp3EncoderDescription(encoding),"LAME ABR 160 kbps target (variable); bounds 96-192 kbps");
    encoding.mode=Mp3RateControl::Cbr;encoding.bitrate=256;
    Expect(Mp3EncoderDescription(encoding),"LAME CBR 256 kbps");
    encoding.lowpass_hz=20000;encoding.highpass_hz=80;
    Expect(Mp3EncoderDescription(encoding),"LAME CBR 256 kbps; lowpass 20000 Hz; highpass 80 Hz");
}
static void UnknownSettingsDoNotInventAppliedValues() {
    Mp3EncodingSettings encoding;
    encoding.vbr_quality=99;encoding.encoder_quality=99;
    encoding.min_bitrate=320;encoding.max_bitrate=96;
    encoding.lowpass_hz=1000;encoding.highpass_hz=1000;
    Expect(Mp3EncoderDescription(encoding),"LAME VBR");
    encoding={};encoding.min_bitrate=33;encoding.max_bitrate=319;
    encoding.lowpass_hz=22051;encoding.highpass_hz=22051;
    Expect(Mp3EncoderDescription(encoding),"LAME VBR V0");
    encoding={};encoding.mode=Mp3RateControl::Cbr;encoding.bitrate=0;
    Expect(Mp3EncoderDescription(encoding),"LAME CBR");
    encoding.mode=Mp3RateControl::Abr;
    Expect(Mp3EncoderDescription(encoding),"LAME ABR (variable)");
    encoding={};encoding.mode=static_cast<Mp3RateControl>(99);
    Expect(Mp3EncoderDescription(encoding),"LAME");
}
int main() {
    SourceDescriptionsKeepCodecFacts();EncoderDescriptionsKeepRateControl();
    EncoderDescriptionsIncludeAppliedTuning();UnknownSettingsDoNotInventAppliedValues();
    std::puts("PASS: source provenance distinguishes nominal VBR tiers, lossless precision and explicit LAME rate control");
}
