// Synthetic settings only; the fixture never reads an installed client's INI.
#include "../native/tooling/history_settings.cpp"
#include <cassert>
namespace history {
void StartLogger() {}
void LogEvent(LogKind,const char*,const std::string&) {}
void QueueDiagnostic(const char*) {}
}
int main() {
    using history::Mp3Conversion;
    using history::settings_file::Snapshot;
    const Mp3Conversion stable_profiles[]={Mp3Conversion::V0,Mp3Conversion::Cbr256,Mp3Conversion::Cbr320,
        Mp3Conversion::Custom,Mp3Conversion::V1,Mp3Conversion::V2,Mp3Conversion::Abr256};
    for(unsigned ini=0;ini<std::size(stable_profiles);++ini) {
        const auto* profile=history::FindMp3Profile(ini);
        assert(profile&&profile->mode==stable_profiles[ini]&&history::FindMp3Profile(profile->mode)==profile);
    }
    const history::Settings defaults;
    assert(!defaults.mp3_enabled&&!defaults.mp3_keep_original&&!defaults.mp3_separate_directory);
    assert(defaults.mp3_conversion==Mp3Conversion::V0&&defaults.mp3_encoder.encoder_quality==2);
    assert(defaults.mp3_timing==1&&!history::Mp3RealtimeEnabled());
    assert(defaults.mp3_directory==L"{SaveDir}\\MP3");
    const std::string embedded=history::default_ini;
    for(const char* expected:{"[MP3]\r\n","[Media-Encoder]\r\n","Timing=1","Mode=0","Bitrate=192","VBRQuality=0","MinBitrate=0","MaxBitrate=0","LowpassHz=0","HighpassHz=0","Enabled=0","Quality=0","EncoderQuality=2","KeepOriginal=0","SeparateDirectory=0","OutputDirectory=\"{SaveDir}/MP3\""})
        assert(embedded.find(expected)!=std::string::npos);
    wchar_t module[2048];assert(GetModuleFileNameW(nullptr,module,2048));
    const std::wstring directory=std::wstring(module).substr(0,std::wstring(module).find_last_of(L'\\'));
    const auto path=directory+L"\\SpotifyHistory.ini";
    auto write=[&](const std::wstring& text) {
        DeleteFileW(path.c_str());
        assert(history::settings_file::Write(path,text,true));
    };
    auto canonical=[](unsigned mode,unsigned quality,unsigned enabled=1,unsigned keep=0,unsigned separate=0,const std::wstring& folder=L"\"{SaveDir}/MP3\"") {
        return L"[MP3]\r\nEnabled="+std::to_wstring(enabled)+L"\r\nQuality="+std::to_wstring(mode)+
            L"\r\nKeepOriginal="+std::to_wstring(keep)+
            L"\r\nSeparateDirectory="+std::to_wstring(separate)+L"\r\nOutputDirectory="+folder+
            L"\r\n[Media-Encoder]\r\nTiming=1\r\nMode=0\r\nBitrate=192\r\nVBRQuality=0\r\nEncoderQuality="+std::to_wstring(quality)+
            L"\r\nMinBitrate=0\r\nMaxBitrate=0\r\nLowpassHz=0\r\nHighpassHz=0\r\n";
    };
    for(const auto& profile:history::kMp3Profiles)for(unsigned quality=0;quality<10;++quality) {
        write(canonical(profile.ini,quality));
        history::Settings parsed;
        assert(!history::ReadMp3Options(parsed,Snapshot(path)));
        assert(parsed.mp3_enabled&&parsed.mp3_conversion==profile.mode&&parsed.mp3_encoder.encoder_quality==quality);
    }
    for(unsigned flags=0;flags<8;++flags) {
        write(canonical(1,2,flags&1,(flags>>1)&1,(flags>>2)&1,L"\"C:/Music 音楽/MP3\""));
        history::Settings parsed;
        assert(!history::ReadMp3Options(parsed,Snapshot(path)));
        assert(parsed.mp3_enabled==bool(flags&1)&&parsed.mp3_keep_original==bool(flags&2)&&parsed.mp3_separate_directory==bool(flags&4));
        assert(parsed.mp3_directory==L"C:/Music 音楽/MP3");
    }
    for(unsigned timing=0;timing<2;++timing) {
        auto text=canonical(0,2);
        history::settings_file::Set(text,L"Timing",std::to_wstring(timing),L"[Media-Encoder]");
        write(text);history::Settings parsed;
        assert(!history::ReadMp3Options(parsed,Snapshot(path))&&parsed.mp3_timing==timing);
    }
    for(const wchar_t* timing:{L"",L"2",L"-1",L"01",L" 1",L"1 ",L"true",L"1; comment",L"1\r\nTiming=1"}) {
        auto text=canonical(0,2);
        history::settings_file::Set(text,L"Timing",timing,L"[Media-Encoder]");
        write(text);history::Settings parsed;
        assert(history::ReadMp3Options(parsed,Snapshot(path))&&parsed.mp3_timing==1);
    }
    {
        auto text=canonical(0,2);history::settings_file::Erase(text,L"Timing",L"[Media-Encoder]");
        write(text);history::Settings parsed;parsed.mp3_timing=0;
        assert(history::ReadMp3Options(parsed,Snapshot(path))&&parsed.mp3_timing==1);
    }
    // Old release-candidate INIs migrate their implicit enable flag and retain the profile.
    for(unsigned mode=0;mode<5;++mode) {
        write(L"[MP3]\r\nConversion="+std::to_wstring(mode)+L"\r\nEncoderQuality=9\r\n");
        history::Settings parsed;
        assert(history::ReadMp3Options(parsed,Snapshot(path)));
        assert(parsed.mp3_enabled==(mode!=0)&&parsed.mp3_conversion==(mode==3?Mp3Conversion::Cbr256:mode==4?Mp3Conversion::Cbr320:Mp3Conversion::V0));
        assert(parsed.mp3_encoder.encoder_quality==9&&!parsed.mp3_keep_original&&!parsed.mp3_separate_directory);
        assert(parsed.mp3_timing==1);
    }
    for(unsigned enabled=0;enabled<2;++enabled)for(unsigned mode=0;mode<5;++mode) {
        write(L"[MP3]\r\nEnabled="+std::to_wstring(enabled)+L"\r\nConversion="+std::to_wstring(mode)+L"\r\n");
        history::Settings parsed;
        assert(history::ReadMp3Options(parsed,Snapshot(path))&&parsed.mp3_enabled==bool(enabled));
        assert(parsed.mp3_conversion==(mode==3?Mp3Conversion::Cbr256:mode==4?Mp3Conversion::Cbr320:Mp3Conversion::V0));
    }
    // A canonical profile wins over a leftover legacy conversion option.
    write(canonical(0,2,0)+L"[MP3]\r\nConversion=4\r\n");history::Settings canonical_wins;
    assert(history::ReadMp3Options(canonical_wins,Snapshot(path))&&!canonical_wins.mp3_enabled&&canonical_wins.mp3_conversion==Mp3Conversion::V0);
    const wchar_t* invalid_modes[]={L"",L"7",L"8",L"-1",L"01",L" 1",L"1 ",L"1; comment",L"ABR",L"1\r\nQuality=1"};
    for(const auto* mode:invalid_modes) {
        auto text=canonical(0,9);const auto at=text.find(L"Quality=0");text.replace(at,9,std::wstring(L"Quality=")+mode);
        write(text);history::Settings parsed;
        assert(history::ReadMp3Options(parsed,Snapshot(path)));
        assert(parsed.mp3_enabled&&parsed.mp3_conversion==Mp3Conversion::V0&&parsed.mp3_encoder.encoder_quality==9);
    }
    for(const wchar_t* key:{L"Enabled",L"KeepOriginal",L"SeparateDirectory"})for(const wchar_t* value:{L"",L"2",L"01",L" 1",L"1 ",L"true",L"1; comment"}) {
        auto text=canonical(2,2);const auto option=std::wstring(key)+L"=";const auto at=text.find(option);
        text.replace(at+option.size(),1,value);write(text);history::Settings parsed;
        assert(history::ReadMp3Options(parsed,Snapshot(path)));
        if(std::wstring(key)==L"Enabled")assert(!parsed.mp3_enabled);
        else if(std::wstring(key)==L"KeepOriginal")assert(!parsed.mp3_keep_original);
        else assert(!parsed.mp3_separate_directory);
    }
    for(const auto* quality:{L"",L"10",L"-1",L"02",L" 2",L"2 ",L"2; comment",L"fast",L"2\r\nEncoderQuality=2"}) {
        auto text=canonical(2,2);const auto at=text.find(L"EncoderQuality=2");text.replace(at,16,std::wstring(L"EncoderQuality=")+quality);
        write(text);history::Settings parsed;
        assert(history::ReadMp3Options(parsed,Snapshot(path)));
        assert(parsed.mp3_conversion==Mp3Conversion::Cbr320&&parsed.mp3_encoder.encoder_quality==2);
    }
    for(const wchar_t* folder:{L"",L"\"\"",L"C:/MP3",L"\"relative\"",L"\"{SpotDir}/MP3\"",L"\"{SaveDir}/bad?\"",L"\"C:/MP3\"\r\nOutputDirectory=\"C:/MP3\""}) {
        write(canonical(0,2,1,0,1,folder));history::Settings parsed;
        assert(history::ReadMp3Options(parsed,Snapshot(path)));
        assert(parsed.mp3_directory==defaults.mp3_directory&&parsed.mp3_separate_directory);
    }
    auto encoder_case=[&](const wchar_t* key,const wchar_t* value,history::Mp3RateControl mode=history::Mp3RateControl::Vbr) {
        auto text=canonical(3,2);
        history::settings_file::Set(text,L"Mode",std::to_wstring(unsigned(mode)),L"[Media-Encoder]");
        history::settings_file::Set(text,key,value,L"[Media-Encoder]");
        write(text);history::Settings parsed;
        const bool pending=history::ReadMp3Options(parsed,Snapshot(path));
        return std::make_pair(parsed,pending);
    };
    for(unsigned vbr=0;vbr<=9;++vbr) {
        const auto result=encoder_case(L"VBRQuality",std::to_wstring(vbr).c_str());
        assert(!result.second&&result.first.mp3_conversion==Mp3Conversion::Custom&&result.first.mp3_encoder.vbr_quality==vbr);
    }
    for(const unsigned bitrate:{96u,112u,128u,160u,192u,224u,256u,320u}) {
        const auto result=encoder_case(L"Bitrate",std::to_wstring(bitrate).c_str(),history::Mp3RateControl::Cbr);
        assert(!result.second&&result.first.mp3_encoder.mode==history::Mp3RateControl::Cbr&&result.first.mp3_encoder.bitrate==bitrate);
    }
    for(const unsigned bitrate:history::kMp3Bitrates) {
        for(const wchar_t* bound:{L"MinBitrate",L"MaxBitrate"}) {
            const auto constrained=encoder_case(bound,std::to_wstring(bitrate).c_str());
            assert(!constrained.second&&(std::wstring(bound)==L"MinBitrate"?constrained.first.mp3_encoder.min_bitrate:constrained.first.mp3_encoder.max_bitrate)==bitrate);
        }
    }
    for(const unsigned bitrate:{32u,33u,96u,145u,319u,320u}) {
        const auto result=encoder_case(L"Bitrate",std::to_wstring(bitrate).c_str(),history::Mp3RateControl::Abr);
        assert(!result.second&&result.first.mp3_encoder.bitrate==bitrate);
    }
    for(const wchar_t* bitrate:{L"0",L"31",L"32",L"33",L"40",L"48",L"56",L"64",L"80",L"97",L"319",L"321"}) {
        const auto result=encoder_case(L"Bitrate",bitrate,history::Mp3RateControl::Cbr);
        assert(result.second&&result.first.mp3_encoder.bitrate==192);
    }
    for(const wchar_t* bitrate:{L"0",L"31",L"321"}) {
        const auto result=encoder_case(L"Bitrate",bitrate,history::Mp3RateControl::Abr);
        assert(result.second&&result.first.mp3_encoder.bitrate==192);
    }
    for(const wchar_t* cutoff:{L"LowpassHz",L"HighpassHz"})for(const unsigned hz:{0u,1u,22050u}) {
        const auto result=encoder_case(cutoff,std::to_wstring(hz).c_str());
        assert(!result.second&&(std::wstring(cutoff)==L"LowpassHz"?result.first.mp3_encoder.lowpass_hz:result.first.mp3_encoder.highpass_hz)==hz);
    }
    for(const wchar_t* key:{L"Mode",L"Bitrate",L"VBRQuality",L"EncoderQuality",L"MinBitrate",L"MaxBitrate",L"LowpassHz",L"HighpassHz"})
    for(const wchar_t* invalid:{L"",L"-1",L"01",L" 1",L"1 ",L"1; comment",L"fast",L"99999999999999999999999999"}) {
        const auto result=encoder_case(key,invalid);
        assert(result.second&&result.first.mp3_encoder==history::Mp3EncodingSettings{});
    }
    for(const auto& invalid:std::initializer_list<std::pair<const wchar_t*,const wchar_t*>>{
        {L"Mode",L"3"},{L"VBRQuality",L"10"},{L"EncoderQuality",L"10"},{L"MinBitrate",L"33"},
        {L"MaxBitrate",L"319"},{L"LowpassHz",L"22051"},{L"HighpassHz",L"22051"}}) {
        const auto result=encoder_case(invalid.first,invalid.second);
        assert(result.second&&result.first.mp3_encoder==history::Mp3EncodingSettings{});
    }
    for(const wchar_t* key:{L"Mode",L"Bitrate",L"VBRQuality",L"EncoderQuality",L"MinBitrate",L"MaxBitrate",L"LowpassHz",L"HighpassHz"}) {
        auto text=canonical(3,2);text+=std::wstring(key)+L"=1\r\n";
        write(text);history::Settings parsed;
        assert(history::ReadMp3Options(parsed,Snapshot(path))&&parsed.mp3_encoder==history::Mp3EncodingSettings{});
    }
    for(const bool cutoff:{false,true}) {
        auto text=canonical(3,2);
        history::settings_file::Set(text,cutoff?L"LowpassHz":L"MinBitrate",cutoff?L"1000":L"320",L"[Media-Encoder]");
        history::settings_file::Set(text,cutoff?L"HighpassHz":L"MaxBitrate",cutoff?L"1000":L"96",L"[Media-Encoder]");
        write(text);history::Settings parsed;
        assert(history::ReadMp3Options(parsed,Snapshot(path))&&parsed.mp3_encoder==history::Mp3EncodingSettings{});
    }
    // Only an absent new option migrates the old encoder quality; malformed new values use their default.
    for(const wchar_t* new_value:{L"0",L"8",L"10"}) {
        auto text=canonical(3,2);
        history::settings_file::Set(text,L"EncoderQuality",new_value,L"[Media-Encoder]");
        text+=L"[MP3]\r\nEncoderQuality=9\r\n";write(text);history::Settings parsed;
        assert(history::ReadMp3Options(parsed,Snapshot(path)));
        assert(parsed.mp3_encoder.encoder_quality==(std::wstring(new_value)==L"10"?2u:unsigned(*new_value-L'0')));
    }
    write(L"[To Disk]\r\nConversion=4\r\nEncoderQuality=9\r\n");
    history::Settings missing;
    assert(history::ReadMp3Options(missing,Snapshot(path)));
    assert(!missing.mp3_enabled&&missing.mp3_conversion==Mp3Conversion::V0&&missing.mp3_encoder.encoder_quality==2);
    DeleteFileW(path.c_str());
    assert(!history::ReadMp3Options(missing,Snapshot(path)));
    write(L"[To Disk]\r\nMenu=0\r\n[MP3]\r\nConversion=4\r\nEncoderQuality=9\r\n; retain this comment\r\nUnknownOption=keep\r\n");
    history::InitSettings(nullptr);
    assert(history::FlushSettings(5000));
    assert(history::GetSettings().mp3_enabled&&history::GetSettings().mp3_conversion==Mp3Conversion::Cbr320&&history::GetSettings().mp3_encoder.encoder_quality==9);
    assert(!history::Mp3EncoderAvailable()&&history::Mp3ConversionMode()==Mp3Conversion::Off);
    assert(GetPrivateProfileIntW(L"MP3",L"Enabled",99,path.c_str())==1);
    assert(GetPrivateProfileIntW(L"MP3",L"Quality",99,path.c_str())==2);
    assert(!history::settings_file::Find(Snapshot(path).text,L"Conversion",L"[MP3]").present);
    assert(!history::settings_file::Find(Snapshot(path).text,L"EncoderQuality",L"[MP3]").present);
    assert(GetPrivateProfileIntW(L"Media-Encoder",L"EncoderQuality",99,path.c_str())==9);
    assert(GetPrivateProfileIntW(L"Media-Encoder",L"Timing",99,path.c_str())==1);
    history::mp3_encoder_available.store(true);
    assert(history::Mp3ConversionMode()==Mp3Conversion::Cbr320);
    assert(history::Mp3RealtimeEnabled());
    auto changed=[&](auto update) {
        const auto before=history::GetSettings();assert(update());const auto after=history::GetSettings();
        assert(after.capture_epoch==before.capture_epoch+1&&after.artifact_revision==before.artifact_revision+1);
        assert(after.ogg==before.ogg&&after.flac==before.flac&&after.aac==before.aac&&after.podcasts==before.podcasts);
        assert(history::FlushSettings(5000));
    };
    {
        const auto before=history::GetSettings();
        assert(history::SetMp3Timing(1)&&history::SetMp3Conversion(Mp3Conversion::Cbr320));
        assert(history::GetSettings().capture_epoch==before.capture_epoch&&history::GetSettings().artifact_revision==before.artifact_revision);
    }
    for(const auto& profile:history::kMp3Profiles) {
        changed([&]{return history::SetMp3Conversion(profile.mode);});
        assert(history::Mp3ConversionMode()==profile.mode&&history::GetSettings().mp3_conversion==profile.mode);
        assert(GetPrivateProfileIntW(L"MP3",L"Quality",99,path.c_str())==profile.ini);
    }
    changed([&]{return history::SetMp3Timing(0);});
    assert(!history::Mp3RealtimeEnabled()&&history::Mp3ConversionMode()==Mp3Conversion::Custom);
    assert(GetPrivateProfileIntW(L"Media-Encoder",L"Timing",99,path.c_str())==0);
    changed([&]{return history::SetMp3Enabled(false);});
    assert(history::Mp3ConversionMode()==Mp3Conversion::Off&&history::GetSettings().mp3_conversion==Mp3Conversion::Custom);
    changed([&]{return history::SetMp3Timing(1);});
    assert(!history::Mp3RealtimeEnabled());
    changed([&]{return history::SetMp3Conversion(Mp3Conversion::V0);});
    changed([&]{return history::SetMp3KeepOriginal(true);});
    changed([&]{return history::SetMp3SeparateDirectory(true);});
    changed([&]{return history::SetMp3Directory(L"C:\\Music 音楽\\MP3");});
    const auto disabled=history::GetSettings();
    assert(!disabled.mp3_enabled&&disabled.mp3_conversion==Mp3Conversion::V0&&disabled.mp3_keep_original&&disabled.mp3_separate_directory);
    assert(history::Mp3ConversionMode()==Mp3Conversion::Off);
    assert(GetPrivateProfileIntW(L"MP3",L"Enabled",99,path.c_str())==0);
    assert(GetPrivateProfileIntW(L"MP3",L"KeepOriginal",99,path.c_str())==1);
    assert(GetPrivateProfileIntW(L"MP3",L"SeparateDirectory",99,path.c_str())==1);
    const Snapshot persisted(path);history::Settings reread;
    assert(!history::ReadMp3Options(reread,persisted));
    assert(reread.mp3_directory==disabled.mp3_directory&&!reread.mp3_enabled&&reread.mp3_keep_original&&reread.mp3_separate_directory);
    assert(reread.mp3_timing==1);
    assert(history::settings_file::Find(persisted.text,L"OutputDirectory",L"[MP3]").raw_value==L"\""+disabled.mp3_directory+L"\"");
    assert(persisted.text.find(L"; retain this comment")!=std::wstring::npos&&persisted.text.find(L"UnknownOption=keep")!=std::wstring::npos);
    const auto unchanged=history::GetSettings();
    assert(history::SetMp3Enabled(false)&&history::SetMp3Conversion(Mp3Conversion::Off)&&history::SetMp3KeepOriginal(true)&&history::SetMp3Timing(1));
    assert(history::CaptureEpoch()==unchanged.capture_epoch&&history::GetSettings().artifact_revision==unchanged.artifact_revision);
    assert(history::GetSettings().mp3_conversion==unchanged.mp3_conversion);
    assert(!history::SetMp3Conversion(Mp3Conversion(1))&&!history::SetMp3Conversion(Mp3Conversion(99))&&!history::SetMp3Directory(L"")&&!history::SetMp3Directory(L"relative")&&!history::SetMp3Timing(2));
    assert(history::FlushSettings(5000));
    // INI-only encoder edits survive unrelated menu writes and are validated as a complete set.
    auto edited=Snapshot(path).text;
    for(const auto& setting:std::initializer_list<std::pair<const wchar_t*,const wchar_t*>>{
        {L"Mode",L"2"},{L"Bitrate",L"145"},{L"VBRQuality",L"5"},{L"EncoderQuality",L"0"},
        {L"MinBitrate",L"96"},{L"MaxBitrate",L"256"},{L"LowpassHz",L"18000"},{L"HighpassHz",L"100"}})
        history::settings_file::Set(edited,setting.first,setting.second,L"[Media-Encoder]");
    history::settings_file::Set(edited,L"Timing",L"0",L"[Media-Encoder]");
    assert(history::settings_file::Write(path,edited));
    changed([&]{return history::SetMp3Enabled(true);});
    history::Settings edited_settings;
    assert(!history::ReadMp3Options(edited_settings,Snapshot(path)));
    assert(edited_settings.mp3_timing==1&&history::Mp3RealtimeEnabled()); // Menu-owned Timing uses the current preference.
    const auto& encoder=edited_settings.mp3_encoder;
    assert(encoder.mode==history::Mp3RateControl::Abr&&encoder.bitrate==145&&encoder.vbr_quality==5&&encoder.encoder_quality==0);
    assert(encoder.min_bitrate==96&&encoder.max_bitrate==256&&encoder.lowpass_hz==18000&&encoder.highpass_hz==100);
    // Malformed scalar and conflicting pairs normalize before the file is committed.
    assert(WritePrivateProfileStringW(L"Media-Encoder",L"EncoderQuality",L"10",path.c_str()));
    assert(WritePrivateProfileStringW(L"Media-Encoder",L"MinBitrate",L"320",path.c_str()));
    assert(WritePrivateProfileStringW(L"Media-Encoder",L"MaxBitrate",L"96",path.c_str()));
    assert(WritePrivateProfileStringW(L"Media-Encoder",L"HighpassHz",L"18000",path.c_str()));
    changed([&]{return history::SetMp3Enabled(false);});
    history::Settings normalized;
    assert(!history::ReadMp3Options(normalized,Snapshot(path)));
    assert(normalized.mp3_encoder.encoder_quality==2&&normalized.mp3_encoder.min_bitrate==0&&normalized.mp3_encoder.max_bitrate==0);
    assert(normalized.mp3_encoder.lowpass_hz==0&&normalized.mp3_encoder.highpass_hz==0);
    assert(normalized.mp3_encoder.bitrate==145&&normalized.mp3_encoder.vbr_quality==5);
    history::mp3_encoder_available.store(false);
    changed([&]{return history::SetMp3Enabled(true);});
    assert(history::GetSettings().mp3_enabled&&history::Mp3ConversionMode()==Mp3Conversion::Off&&!history::Mp3RealtimeEnabled());
    assert(GetPrivateProfileIntW(L"MP3",L"Enabled",99,path.c_str())==1);
}
