#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <string>
namespace {
const std::wstring simulated_share=L"\\\\?\\UNC\\floggfy-test\\share";
bool simulate_share=false;
std::wstring simulated_share_directory;
DWORD StorageAttributes(LPCWSTR path) {
    if(simulate_share&&std::wstring(path).rfind(simulated_share,0)==0) {
        SetLastError(std::wstring(path)==simulated_share?ERROR_BAD_NETPATH:ERROR_PATH_NOT_FOUND);
        return INVALID_FILE_ATTRIBUTES;
    }
    return GetFileAttributesW(path);
}
HANDLE StorageOpen(LPCWSTR path,DWORD access,DWORD sharing,LPSECURITY_ATTRIBUTES security,
                   DWORD creation,DWORD attributes,HANDLE template_file) {
    if(simulate_share&&path==simulated_share)path=simulated_share_directory.c_str();
    return CreateFileW(path,access,sharing,security,creation,attributes,template_file);
}
BOOL StorageCreateDirectory(LPCWSTR path,LPSECURITY_ATTRIBUTES security) {
    if(simulate_share&&std::wstring(path)==simulated_share+L"\\Floggfy")return TRUE;
    return CreateDirectoryW(path,security);
}
}
#define GetFileAttributesW StorageAttributes
#define CreateDirectoryW StorageCreateDirectory
#define CreateFileW StorageOpen
#include "../native/tooling/history_settings.cpp"
#undef GetFileAttributesW
#undef CreateDirectoryW
#undef CreateFileW
#include <cassert>
#include <filesystem>
namespace history {
void StartLogger() {}
void LogEvent(LogKind,const char*,const std::string&) {}
void QueueDiagnostic(const char*) {}
}
namespace fs=std::filesystem;
int main(int argc,char** argv) {
    using namespace history;
    wchar_t module[32768]{};assert(GetModuleFileNameW(nullptr,module,32768));
    const auto beside=fs::path(module).parent_path(),music=beside/L"music";
    fs::create_directories(music);
    if(argc>1) {
        std::wstring original;for(const char* ch=default_ini;*ch;++ch)original+=wchar_t(*ch);
        const bool invalid=std::string(argv[1])=="invalid";
        if(invalid) {
            const auto position=original.find(L"FloggfyDataLocation=0");assert(position!=original.npos);
            original.replace(position,21,L"FloggfyDataLocation=3");
        } else {
            const auto begin=original.find(L"[Storage]"),end=original.find(L"[Telemetry]",begin);
            assert(begin!=original.npos&&end!=original.npos);original.erase(begin,end-begin);
        }
        const auto path=beside/L"SpotifyHistory.ini";assert(settings_file::Write(path,original,true));
        InitSettings(GetModuleHandleW(nullptr));assert(FlushSettings(5000));
        std::wstring persisted;bool unicode=false;assert(settings_file::Read(path,persisted,unicode));
        const auto value=settings_file::Find(persisted,L"FloggfyDataLocation",L"[Storage]");
        assert(value.present&&value.value==(invalid?L"3":L"0"));
        assert(CatalogDatabasePath(GetSettings(),music.native()).empty()==invalid);
        assert(settings_file::Find(persisted,L"FloggfyLogDir",L"[Storage]").present);
        std::puts("PASS: missing storage defaults persist and malformed selectors remain intact");return 0;
    }
    Settings defaults;defaults.data_root=(beside/L"Floggfy").native();defaults.root=music.native();
    assert(CatalogDatabasePath(defaults,music.native())==MarkedCatalogPath(defaults.data_root,music.native()));
    assert(LogDirectory(defaults)==defaults.data_root);
    assert(SetEnvironmentVariableW(L"FLOGGFY_STORAGE_TEST",beside.c_str()));
    const auto ini=beside/L"SpotifyHistory.ini";
    assert(settings_file::Write(ini,L"[To Disk]\r\nSave Location="+music.native()+
        L"\r\n[Storage]\r\nFloggfyDataLocation=2\r\n"
        L"FloggfyLogDir=\"%FLOGGFY_STORAGE_TEST%/state with spaces\"\r\n"
        L"[Debug]\r\nLogMaxMiB=1\r\n",true));
    InitSettings(GetModuleHandleW(nullptr));
    const auto configured=GetSettings();
    assert(configured.log_max_mib==1&&LogMaxBytes()==1024u*1024);
    assert(FlushSettings(5000));
    assert(WritePrivateProfileStringW(L"Debug",L"LogMaxMiB",L"8",ini.c_str()));
    assert(WritePrivateProfileStringW(L"Storage",L"FloggfyDataLocation",L"1",ini.c_str()));
    assert(WritePrivateProfileStringW(L"Storage",L"FloggfyLogDir",L"\"{SaveDir}/edited state\"",ini.c_str()));
    const auto selected=beside/L"state with spaces";
    assert(FloggfyDataRoot(configured,music.native())==selected);
    assert(CatalogDatabasePath(configured,music.native())==MarkedCatalogPath(selected.native(),music.native()));
    assert(fs::path(LogDirectory(configured))==selected);
    assert(configured.data_root==defaults.data_root&&!fs::exists(selected));
    assert(configured.floggfy_log_dir.find(L"%FLOGGFY_STORAGE_TEST%")!=std::wstring::npos);
    assert(SetSaveLocation((beside/L"another").native()));
    const auto changed=GetSettings();
    assert(changed.floggfy_data_location==2&&changed.floggfy_log_dir==configured.floggfy_log_dir);
    assert(CatalogDatabasePath(changed,changed.root)!=CatalogDatabasePath(configured,configured.root));
    assert(FlushSettings(5000));
    std::wstring text;bool unicode=false;assert(settings_file::Read(ini,text,unicode));
    assert(settings_file::Find(text,L"FloggfyDataLocation",L"[Storage]").raw_value==L"1");
    assert(settings_file::Find(text,L"FloggfyLogDir",L"[Storage]").raw_value==L"\"{SaveDir}/edited state\"");
    assert(settings_file::Find(text,L"LogMaxMiB",L"[Debug]").value==L"8");
    for(const auto& fixture:std::array<std::pair<std::wstring,unsigned>,7>{{
        {L"",5},{L"LogMaxMiB=1\n",1},{L"LogMaxMiB=1024\n",1024},{L"LogMaxMiB=0\n",5},
        {L"LogMaxMiB=1025\n",5},{L"LogMaxMiB=bad\n",5},{L"LogMaxMiB=8\nLogMaxMiB=1\n",5}}}) {
        Settings limit;ReadLogMaxMiB(limit,L"[Debug]\n"+fixture.first);assert(limit.log_max_mib==fixture.second);
    }
    for(const auto* value:{L"",L"3",L"-1",L"2\nFloggfyDataLocation=0"}) {
        auto invalid=defaults;
        ReadStorageOptions(invalid,L"[Storage]\nFloggfyDataLocation="+std::wstring(value)+L"\n");
        assert(CatalogDatabasePath(invalid,music.native()).empty()&&"invalid selector must not create a default catalog");
    }
    for(unsigned mode:{0u,1u,2u}) {
        auto s=defaults;s.floggfy_data_location=mode;
        s.floggfy_log_dir=L"{SpotDir}/Floggfy";
        const auto expected=mode==1?music/L"Floggfy":fs::path(defaults.data_root);
        assert(FloggfyDataRoot(s,music.native())==expected);
        if(mode!=1)assert(CatalogDatabasePath(s,music.native())==CatalogDatabasePath(defaults,music.native()));
        s.floggfy_log_dir=L"{SaveDir}\\Floggfy";
        if(mode==2)assert(FloggfyDataRoot(s,music.native())==music/L"Floggfy");
    }
    for(const auto* value:{L"relative/file",L"\"C:relative\"",L"\"%FLOGGFY_UNDEFINED_TEST%/state\"",L"\"{Unknown}/state\"",L"\"\\\\server\"",L"\"\""}) {
        auto invalid=defaults;
        ReadStorageOptions(invalid,L"[Storage]\nFloggfyDataLocation=2\nFloggfyLogDir="+std::wstring(value)+L"\n");
        assert(CatalogDatabasePath(invalid,music.native()).empty());
    }
    auto unc=defaults;
    ReadStorageOptions(unc,L"[Storage]\nFloggfyDataLocation=2\nFloggfyLogDir=\"//server/share/state\"\n");
    assert(FloggfyDataRoot(unc,music.native())==fs::path(L"\\\\server\\share\\state"));
    auto duplicate=defaults;
    ReadStorageOptions(duplicate,L"[Storage]\nFloggfyDataLocation=2\nFloggfyLogDir=\"C:/first\"\nFloggfyLogDir=\"C:/second\"\n");
    assert(CatalogDatabasePath(duplicate,music.native()).empty());
    simulated_share_directory=WindowsPath(music.native());
    simulate_share=true;
    const std::wstring share=L"\\\\floggfy-test\\share";
    assert(SetSaveLocation(share)&&GetSettings().root==share);
    assert(EnsureDirectory(share));
    assert(EnsureDirectory(L"\\\\floggfy-test\\share\\Floggfy")&&"create a child when UNC root attributes are unavailable");
    simulate_share=false;
    std::puts("PASS: numbered storage modes, both tokens/slashes, lexical-only startup, invalid templates, persistence and library isolation");
}
