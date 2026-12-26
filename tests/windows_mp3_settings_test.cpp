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
    assert(history::Settings{}.mp3_conversion==Mp3Conversion::Off);
    assert(history::Settings{}.mp3_quality==2);
    assert(std::string(history::default_ini).find("[MP3]\r\n")!=std::string::npos);
    assert(std::string(history::default_ini).find("Conversion=0")!=std::string::npos);
    assert(std::string(history::default_ini).find("EncoderQuality=2")!=std::string::npos);
    wchar_t module[2048];assert(GetModuleFileNameW(nullptr,module,2048));
    const std::wstring directory=std::wstring(module).substr(0,std::wstring(module).find_last_of(L'\\'));
    const auto path=directory+L"\\SpotifyHistory.ini";
    auto write=[&](const std::wstring& text) {
        DeleteFileW(path.c_str());
        assert(history::settings_file::Write(path,text,true));
    };
    for(unsigned mode=0;mode<5;++mode)for(unsigned quality=0;quality<10;++quality) {
        write(L"[MP3]\r\nConversion="+std::to_wstring(mode)+L"\r\nEncoderQuality="+std::to_wstring(quality)+L"\r\n");
        history::Settings parsed;
        assert(!history::ReadMp3Options(parsed,Snapshot(path)));
        assert(unsigned(parsed.mp3_conversion)==mode&&parsed.mp3_quality==quality);
    }
    const wchar_t* invalid_modes[]={L"",L"5",L"-1",L"01",L" 1",L"1 ",L"1; comment",L"ABR",L"1\r\nConversion=1"};
    for(const auto* mode:invalid_modes) {
        write(std::wstring(L"[MP3]\r\nConversion=")+mode+L"\r\nEncoderQuality=9\r\n");
        history::Settings parsed;
        assert(history::ReadMp3Options(parsed,Snapshot(path)));
        assert(parsed.mp3_conversion==Mp3Conversion::Off&&parsed.mp3_quality==9);
    }
    const wchar_t* invalid_qualities[]={L"",L"10",L"-1",L"02",L" 2",L"2 ",L"2; comment",L"fast",L"2\r\nEncoderQuality=2"};
    for(const auto* quality:invalid_qualities) {
        write(std::wstring(L"[MP3]\r\nConversion=4\r\nEncoderQuality=")+quality+L"\r\n");
        history::Settings parsed;
        assert(history::ReadMp3Options(parsed,Snapshot(path)));
        assert(parsed.mp3_conversion==Mp3Conversion::Cbr320&&parsed.mp3_quality==2);
    }
    write(L"[To Disk]\r\nConversion=4\r\nEncoderQuality=9\r\n");
    history::Settings missing;
    assert(history::ReadMp3Options(missing,Snapshot(path)));
    assert(missing.mp3_conversion==Mp3Conversion::Off&&missing.mp3_quality==2);
    DeleteFileW(path.c_str());
    assert(!history::ReadMp3Options(missing,Snapshot(path)));
    write(L"[To Disk]\r\nMenu=0\r\n[MP3]\r\nConversion=4\r\nEncoderQuality=9\r\n");
    history::InitSettings(nullptr);
    assert(history::FlushSettings(5000));
    assert(history::GetSettings().mp3_conversion==Mp3Conversion::Cbr320&&history::GetSettings().mp3_quality==9);
    assert(!history::Mp3EncoderAvailable()&&history::Mp3ConversionMode()==Mp3Conversion::Off);
    assert(GetPrivateProfileIntW(L"MP3",L"Conversion",99,path.c_str())==4);
    history::mp3_encoder_available.store(true);
    assert(history::Mp3ConversionMode()==Mp3Conversion::Cbr320);
    for(unsigned mode=0;mode<5;++mode) {
        const auto before=history::GetSettings();
        assert(history::SetMp3Conversion(Mp3Conversion(mode)));
        const auto after=history::GetSettings();
        assert(unsigned(history::Mp3ConversionMode())==mode&&unsigned(after.mp3_conversion)==mode);
        assert(after.capture_epoch==before.capture_epoch+1&&after.artifact_revision==before.artifact_revision+1);
        assert(after.ogg==before.ogg&&after.flac==before.flac&&after.aac==before.aac);
        assert(history::FlushSettings(5000));
        assert(GetPrivateProfileIntW(L"MP3",L"Conversion",99,path.c_str())==mode);
    }
    const auto unchanged=history::GetSettings();
    assert(history::SetMp3Conversion(Mp3Conversion::Cbr320));
    assert(history::CaptureEpoch()==unchanged.capture_epoch&&history::GetSettings().artifact_revision==unchanged.artifact_revision);
    assert(!history::SetMp3Conversion(Mp3Conversion(5)));
    assert(history::FlushSettings(5000));
    // A valid INI-only quality edit survives later menu preference writes.
    assert(WritePrivateProfileStringW(L"MP3",L"EncoderQuality",L"0",path.c_str()));
    assert(history::SetMp3Conversion(Mp3Conversion::Abr256)&&history::FlushSettings(5000));
    assert(GetPrivateProfileIntW(L"MP3",L"EncoderQuality",99,path.c_str())==0);
    assert(WritePrivateProfileStringW(L"MP3",L"EncoderQuality",L"10",path.c_str()));
    assert(history::SetMp3Conversion(Mp3Conversion::Off)&&history::FlushSettings(5000));
    assert(GetPrivateProfileIntW(L"MP3",L"EncoderQuality",99,path.c_str())==2);
    history::mp3_encoder_available.store(false);
    assert(history::SetMp3Conversion(Mp3Conversion::Cbr256)&&history::FlushSettings(5000));
    assert(history::GetSettings().mp3_conversion==Mp3Conversion::Cbr256&&history::Mp3ConversionMode()==Mp3Conversion::Off);
    assert(GetPrivateProfileIntW(L"MP3",L"Conversion",99,path.c_str())==3);
}
