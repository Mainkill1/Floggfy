#pragma once

namespace history {
// V0 is LAME's highest quality-based VBR setting; CBR uses one bitrate.
enum class Mp3Conversion : unsigned { Off=0, V0=2, Cbr256=3, Cbr320=4, Custom=5 };
enum class Mp3RateControl : unsigned { Vbr=0,Cbr=1,Abr=2 };
inline constexpr unsigned kMp3Bitrates[]={32,40,48,56,64,80,96,112,128,160,192,224,256,320};
inline bool IsMp3Bitrate(unsigned bitrate) noexcept {
    for(auto supported:kMp3Bitrates)if(bitrate==supported)return true;
    return false;
}
struct Mp3EncodingSettings {
    Mp3RateControl mode=Mp3RateControl::Vbr;
    unsigned bitrate=192,vbr_quality=0,encoder_quality=2,min_bitrate=0,max_bitrate=0,lowpass_hz=0,highpass_hz=0;
    bool operator==(const Mp3EncodingSettings& other) const noexcept {
        return mode==other.mode&&bitrate==other.bitrate&&vbr_quality==other.vbr_quality&&
            encoder_quality==other.encoder_quality&&min_bitrate==other.min_bitrate&&max_bitrate==other.max_bitrate&&
            lowpass_hz==other.lowpass_hz&&highpass_hz==other.highpass_hz;
    }
    bool operator!=(const Mp3EncodingSettings& other) const noexcept {return !(*this==other);}
};
}
