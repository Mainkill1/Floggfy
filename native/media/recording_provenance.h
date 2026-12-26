#pragma once
#include "library_layout.h"
#include "mp3_options.h"
#include <string>

namespace history {
inline std::string SourceQualityDescription(const Quality& source) {
    switch(source.codec) {
        case Codec::Flac: {
            std::string text="FLAC - Lossless";
            if(source.rate) {
                text+=" - "+std::to_string(source.rate/1000);
                if(const auto remainder=source.rate%1000) {
                    auto fraction=std::to_string(1000+remainder).substr(1);
                    while(fraction.back()=='0')fraction.pop_back();
                    text+="."+fraction;
                }
                text+=" kHz";
            }
            if(source.bits)text+=" - "+std::to_string(source.bits)+"-bit";
            return text;
        }
        case Codec::Vorbis:
            // Vorbis identification headers carry a nominal VBR bitrate.
            // Measured file averages must never select these service tiers.
            switch(source.bitrate) {
                case 96000:return "OGG - Normal - VBR";
                case 160000:return "OGG - High - VBR";
                case 320000:return "OGG - Very high - VBR";
                default:return "OGG - VBR";
            }
        case Codec::Mp3:return "MP3 - Lossy";
        case Codec::Aac:return "AAC - Lossy";
    }
    return "Unknown";
}
inline std::string Mp3EncoderDescription(const Mp3EncodingSettings& settings) {
    std::string text;
    bool variable=false;
    switch(settings.mode) {
        case Mp3RateControl::Vbr:
            text="LAME VBR";variable=true;
            if(settings.vbr_quality<=9)text+=" V"+std::to_string(settings.vbr_quality);
            break;
        case Mp3RateControl::Cbr:
            text="LAME CBR";
            if(settings.bitrate>=96&&IsMp3Bitrate(settings.bitrate))
                text+=" "+std::to_string(settings.bitrate)+" kbps";
            break;
        case Mp3RateControl::Abr:
            text="LAME ABR";variable=true;
            if(settings.bitrate>=32&&settings.bitrate<=320)
                text+=" "+std::to_string(settings.bitrate)+" kbps target";
            text+=" (variable)";
            break;
        default:return "LAME";
    }
    if(settings.encoder_quality<=9&&settings.encoder_quality!=2)
        text+="; effort "+std::to_string(settings.encoder_quality);
    if(variable) {
        auto minimum=IsMp3Bitrate(settings.min_bitrate)?settings.min_bitrate:0;
        auto maximum=IsMp3Bitrate(settings.max_bitrate)?settings.max_bitrate:0;
        if(minimum&&maximum&&minimum>maximum)minimum=maximum=0;
        if(minimum&&maximum)text+="; bounds "+std::to_string(minimum)+"-"+std::to_string(maximum)+" kbps";
        else if(minimum)text+="; min "+std::to_string(minimum)+" kbps";
        else if(maximum)text+="; max "+std::to_string(maximum)+" kbps";
    }
    auto lowpass=settings.lowpass_hz<=22050?settings.lowpass_hz:0;
    auto highpass=settings.highpass_hz<=22050?settings.highpass_hz:0;
    if(lowpass&&highpass&&highpass>=lowpass)lowpass=highpass=0;
    if(lowpass)text+="; lowpass "+std::to_string(lowpass)+" Hz";
    if(highpass)text+="; highpass "+std::to_string(highpass)+" Hz";
    return text;
}
}
