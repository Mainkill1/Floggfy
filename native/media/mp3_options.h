#pragma once

namespace history {
// V0 is LAME's highest quality-based VBR setting; CBR uses one bitrate.
enum class Mp3Conversion : unsigned { Off=0, V0=2, Cbr256=3, Cbr320=4, Custom=5, V1=6, V2=7, Abr256=8 };
enum class Mp3RateControl : unsigned { Vbr=0,Cbr=1,Abr=2 };
struct Mp3Profile {
    Mp3Conversion mode;
    unsigned ini;
    const wchar_t* label;
    Mp3RateControl control;
    unsigned value;
};
// Menu order is independent of persisted numbers, preserving existing INIs.
inline constexpr Mp3Profile kMp3Profiles[]={
    {Mp3Conversion::V0,0,L"VBR V0 (Best)",Mp3RateControl::Vbr,0},
    {Mp3Conversion::V1,4,L"VBR V1",Mp3RateControl::Vbr,1},
    {Mp3Conversion::V2,5,L"VBR V2",Mp3RateControl::Vbr,2},
    {Mp3Conversion::Abr256,6,L"ABR 256 kbps",Mp3RateControl::Abr,256},
    {Mp3Conversion::Cbr320,2,L"CBR 320 kbps",Mp3RateControl::Cbr,320},
    {Mp3Conversion::Cbr256,1,L"CBR 256 kbps",Mp3RateControl::Cbr,256},
    {Mp3Conversion::Custom,3,L"Custom (INI)",Mp3RateControl::Vbr,0},
};
inline const Mp3Profile* FindMp3Profile(Mp3Conversion mode) noexcept {
    for(const auto& profile:kMp3Profiles)if(profile.mode==mode)return &profile;
    return nullptr;
}
inline const Mp3Profile* FindMp3Profile(unsigned ini) noexcept {
    for(const auto& profile:kMp3Profiles)if(profile.ini==ini)return &profile;
    return nullptr;
}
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
