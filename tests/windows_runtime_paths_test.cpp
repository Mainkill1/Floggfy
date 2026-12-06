#include "../native/tooling/history_settings.h"
#include "../native/tooling/runtime_paths.h"
#include "../native/tooling/async_log.h"
#include "../native/media/stream_dump.h"
#include <cassert>
#include <fstream>
namespace fs=std::filesystem;
static void Write(const fs::path& path,const char* bytes){std::ofstream out(path);out<<bytes;}
static std::string Read(const fs::path& path){std::ifstream in(path);return {std::istreambuf_iterator<char>(in),{}};}
int main() {
    wchar_t module[32768]{};assert(GetModuleFileNameW(nullptr,module,32768));
    const auto beside=fs::path(module).parent_path();
    const auto ini=beside/L"SpotifyHistory.ini";
    const auto music=beside/L"music";
    fs::create_directories(music/L"DumpStreams"/L"old-session");
    Write(music/L"song.flac","audio stays unchanged");
    Write(music/L"Floggfy-user.mp3","user audio stays unchanged");
    Write(music/L"Floggfy.log","old log\n");
    Write(music/L"DumpStreams"/L"old-session"/L"stream.bin","old diagnostics");
    assert(WritePrivateProfileStringW(L"To Disk",L"Save Location",music.c_str(),ini.c_str()));
    assert(WritePrivateProfileStringW(L"Debug",L"LogLevel",L"4",ini.c_str()));
    assert(WritePrivateProfileStringW(L"Debug",L"DebugNetworking",L"1",ini.c_str()));
    assert(WritePrivateProfileStringW(L"Debug",L"DebugHookDiagnostics",L"1",ini.c_str()));
    history::InitSettings(GetModuleHandleW(nullptr));
    const auto settings=history::GetSettings();
    assert(settings.root==music.wstring());
    assert(settings.data_root==(beside/L"Floggfy").wstring());
    const fs::path data=settings.data_root;
    assert(Read(data/L"Floggfy.log")=="old log\n");
    assert(Read(data/L"DumpStreams"/L"old-session"/L"stream.bin")=="old diagnostics");
    assert(!fs::exists(music/L"DumpStreams")&&!fs::exists(music/L"Floggfy.log"));
    history::LogEvent(history::LogKind::Warning,"runtime-test","activity lane");
    history::LogEvent(history::LogKind::Diagnostic,"runtime-test","diagnostic lane");
    history::QueueNetworkingDiagnostic("runtime networking lane");
    history::QueueHookDiagnostic("runtime hook lane");
    for(unsigned i=0;i<500;++i) {
        if(fs::exists(data/L"Floggfy-hook-diagnostics.log")&&fs::exists(data/L"Floggfy-networking.log")&&
           fs::exists(data/L"Floggfy-diagnostics.log"))break;
        Sleep(10);
    }
    for(const auto* log:{L"Floggfy.log",L"Floggfy-diagnostics.log",L"Floggfy-networking.log",L"Floggfy-hook-diagnostics.log"}) {
        assert(fs::exists(data/log));assert(!fs::exists(music/log));
    }
    assert(history::stream_dump::Start(settings.data_root));
    assert(fs::path(history::stream_dump::SessionFolder()).parent_path()==data/L"DumpStreams");
    assert(history::stream_dump::Stop());
    assert(Read(music/L"song.flac")=="audio stays unchanged");
    assert(Read(music/L"Floggfy-user.mp3")=="user audio stays unchanged");
    const auto another=beside/L"another-library";fs::create_directory(another);
    assert(history::SetSaveLocation(another.wstring()));
    assert(history::GetSettings().data_root==settings.data_root);
    // Existing destinations are preserved and the old evidence stays recoverable.
    Write(music/L"Floggfy.log","collision evidence");
    assert(!history::MigrateLegacyDiagnostics(music.wstring(),settings.data_root));
    assert(Read(music/L"Floggfy.log")=="collision evidence");
    // A user folder named like a log must not be moved into runtime storage.
    const auto unrelated=music/L"Floggfy-telemetry.log";
    fs::create_directory(unrelated);
    Write(unrelated/L"keep.txt","user data");
    assert(!history::MigrateLegacyDiagnostics(music.wstring(),settings.data_root));
    assert(Read(unrelated/L"keep.txt")=="user data");
    assert(!fs::exists(data/L"Floggfy-telemetry.log"));
    assert(history::FlushSettings(5000));
}
