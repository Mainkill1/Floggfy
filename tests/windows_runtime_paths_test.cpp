#include "../native/tooling/history_settings.h"
#include "../native/tooling/legacy_diagnostics.h"
#include "../native/tooling/async_log.h"
#include "../native/tooling/runtime_paths.h"
#include "../native/media/stream_dump.h"
#include <cassert>
#include <filesystem>
#include <fstream>
namespace fs=std::filesystem;
static void Write(const fs::path& path,const char* bytes){std::ofstream out(path);out<<bytes;}
static std::string Read(const fs::path& path){std::ifstream in(path);return {std::istreambuf_iterator<char>(in),{}};}
int main(int argc,char**) {
    wchar_t module[32768]{};assert(GetModuleFileNameW(nullptr,module,32768));
    const auto beside=fs::path(module).parent_path();
    const auto ini=beside/L"SpotifyHistory.ini";
    const auto music=beside/L"music";
    const auto dumps=music/L"DumpStreams";
    const auto session=dumps/L"2026-01-01_00-00-00.000Z";
    const auto mixed=dumps/L"2026-01-02_00-00-00.000Z";
    fs::create_directories(session);
    fs::create_directory(mixed);
    const char* journal="{\"kind\":\"session_start\",\"utc_ms\":1767225600000,\"schema\":1,\"input_order\":\"callback-completion\"}\n";
    Write(session/L"session.jsonl",journal);
    Write(session/L"2026-01-01_00-00-00.000Z-stream-1.bin","old diagnostics");
    Write(mixed/L"session.jsonl",journal);
    Write(mixed/L"keep.ogg","unrelated audio in a timestamped folder");
    Write(dumps/L"flat.flac","audio in a custom DumpStreams layout");
    Write(music/L"song.flac","audio stays unchanged");
    Write(music/L"Floggfy-user.mp3","user audio stays unchanged");
    Write(music/L"Floggfy.log","old log\n");
    assert(WritePrivateProfileStringW(L"To Disk",L"Save Location",music.c_str(),ini.c_str()));
    assert(WritePrivateProfileStringW(L"Debug",L"LogLevel",L"4",ini.c_str()));
    assert(WritePrivateProfileStringW(L"Debug",L"DebugNetworking",L"1",ini.c_str()));
    assert(WritePrivateProfileStringW(L"Debug",L"DebugHookDiagnostics",L"1",ini.c_str()));
    if(argc>1) {
        assert(WritePrivateProfileStringW(L"Storage",L"FloggfyDataLocation",L"2",ini.c_str()));
        const auto custom=L"\""+(beside/L"external state").wstring()+L"\"";
        assert(WritePrivateProfileStringW(L"Storage",L"FloggfyLogDir",custom.c_str(),ini.c_str()));
    }
    history::InitSettings(GetModuleHandleW(nullptr));
    // Settings initialization runs before the launcher can resume Spotify.
    assert(Read(music/L"Floggfy.log")=="old log\n");
    assert(Read(session/L"session.jsonl")==journal);
    const auto settings=history::GetSettings();
    assert(settings.root==music.wstring());
    assert(settings.data_root==(beside/L"Floggfy").wstring());
    const fs::path data=history::FloggfyDataRoot(settings,settings.root),logs=history::LogDirectory(settings);
    history::StartLegacyDiagnosticsMigration(settings.root,data.native(),logs.native());
    for(unsigned i=0;i<500&&fs::exists(session);++i)Sleep(10);
    assert(Read(logs/L"Floggfy.log")=="old log\n");
    assert(Read(data/L"DumpStreams"/session.filename()/L"2026-01-01_00-00-00.000Z-stream-1.bin")=="old diagnostics");
    assert(!fs::exists(session)&&!fs::exists(music/L"Floggfy.log"));
    assert(Read(dumps/L"flat.flac")=="audio in a custom DumpStreams layout");
    assert(Read(mixed/L"keep.ogg")=="unrelated audio in a timestamped folder");
    history::LogEvent(history::LogKind::Warning,"runtime-test","activity lane");
    history::LogEvent(history::LogKind::Diagnostic,"runtime-test","diagnostic lane");
    history::QueueNetworkingDiagnostic("runtime networking lane");
    history::QueueHookDiagnostic("runtime hook lane");
    for(unsigned i=0;i<500;++i) {
        if(fs::exists(logs/L"Floggfy-hook-diagnostics.log")&&fs::exists(logs/L"Floggfy-networking.log")&&
           fs::exists(logs/L"Floggfy-diagnostics.log"))break;
        Sleep(10);
    }
    for(const auto* log:{L"Floggfy.log",L"Floggfy-diagnostics.log",L"Floggfy-networking.log",L"Floggfy-hook-diagnostics.log"}) {
        assert(fs::exists(logs/log));assert(!fs::exists(music/log));
    }
    assert(history::stream_dump::Start(data.native()));
    assert(fs::path(history::stream_dump::SessionFolder()).parent_path()==data/L"DumpStreams");
    assert(history::stream_dump::Stop());
    if(argc>1) {
        // An unusable configured folder keeps useful diagnostics locally.
        const auto retained=logs.parent_path()/L"retained-logs";
        fs::rename(logs,retained);Write(logs,"blocks directory creation");
        history::LogEvent(history::LogKind::Warning,"runtime-test","local storage fallback");
        const auto fallback=fs::path(settings.data_root)/L"Floggfy.log";
        for(unsigned i=0;i<500&&Read(fallback).find("local storage fallback")==std::string::npos;++i)Sleep(10);
        assert(Read(fallback).find("local storage fallback")!=std::string::npos);
        fs::remove(logs);fs::rename(retained,logs);
    }
    assert(Read(music/L"song.flac")=="audio stays unchanged");
    assert(Read(music/L"Floggfy-user.mp3")=="user audio stays unchanged");
    const auto another=beside/L"another-library";fs::create_directory(another);
    assert(history::SetSaveLocation(another.wstring()));
    assert(history::GetSettings().data_root==settings.data_root);
    // Existing destinations are preserved and the old evidence stays recoverable.
    Write(music/L"Floggfy.log","collision evidence");
    assert(!history::MigrateLegacyDiagnostics(music.wstring(),data.native(),logs.native()));
    assert(Read(music/L"Floggfy.log")=="collision evidence");
    // A user folder named like a log must not be moved into runtime storage.
    const auto unrelated=music/L"Floggfy-telemetry.log";
    fs::create_directory(unrelated);
    Write(unrelated/L"keep.txt","user data");
    assert(!history::MigrateLegacyDiagnostics(music.wstring(),data.native(),logs.native()));
    assert(Read(unrelated/L"keep.txt")=="user data");
    assert(!fs::exists(logs/L"Floggfy-telemetry.log"));
    assert(history::FlushSettings(5000));
}
