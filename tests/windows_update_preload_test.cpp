#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdio>
#include <fstream>
#include <filesystem>
#include <iterator>
#include <string>

namespace {
DWORD Run(const std::wstring& folder, const std::wstring& arguments) {
    const auto executable = folder + L"\\Spotify.exe";
    std::wstring command = L"\"" + executable + L"\" " + arguments;
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE, 0,
                        nullptr, folder.c_str(), &startup, &process)) {
        std::fwprintf(stderr, L"CreateProcess failed for %ls: %lu\n",
                      arguments.c_str(), GetLastError());
        return 0xffffffffu;
    }
    const DWORD wait = WaitForSingleObject(process.hProcess, 15000);
    DWORD code = 0xfffffffeu;
    if (wait == WAIT_OBJECT_0) GetExitCodeProcess(process.hProcess, &code);
    else TerminateProcess(process.hProcess, ERROR_TIMEOUT);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return code;
}

bool InstallFixture(const std::wstring& folder, const wchar_t* source) {
    const auto destination = folder + L"\\Spotify.dll";
    DeleteFileW(destination.c_str());
    return CopyFileW((folder + source).c_str(), destination.c_str(), FALSE) != FALSE;
}

bool Expect(const char* scenario, DWORD actual, DWORD expected) {
    if (actual == expected) return true;
    std::fprintf(stderr, "%s exit=%lu expected=%lu\n", scenario, actual, expected);
    return false;
}
bool HasFailureRecord(const std::wstring& path) {
    std::ifstream file{std::filesystem::path(path)};
    const std::string text{std::istreambuf_iterator<char>(file),{}};
    const bool found=text.find("Z failed pid=")!=text.npos&&
        text.find("stage=url-redirect reason=redirect-failed win32_error=1168 minhook=not-called")!=text.npos;
    if(!found)std::fprintf(stderr,"missing synchronous update failure diagnostic after process termination\n");
    return found;
}
bool UseSpotXFixtureUrl(const std::wstring& folder) {
    std::fstream file{std::filesystem::path(folder+L"\\Spotify.dll"),std::ios::in|std::ios::out|std::ios::binary};
    const std::string bytes{std::istreambuf_iterator<char>(file),{}};
    const std::string needle="https://spclient.wg.spotify.com/desktop-update/v2/update";
    const auto at=bytes.find(needle);
    if(at==bytes.npos||bytes.find(needle,at+1)!=bytes.npos)return false;
    file.clear();file.seekp(at+needle.find("/v2/")+2);file.put('7');return bool(file);
}
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 2 || argc > 3) return 2;
    const std::wstring folder = argv[1];
    const bool main_only = argc == 3 && !_wcsicmp(argv[2], L"--main-only");
    const auto ini = folder + L"\\SpotifyHistory.ini";
    bool ok = true;
    if(!WritePrivateProfileStringW(L"Misc",L"StartupProtection",L"1",ini.c_str()))return 14;

    if (!InstallFixture(folder, L"\\Spotify-good.dll")) return 3;
    if (!WritePrivateProfileStringW(L"Misc", L"BlockUpdates", L"1", ini.c_str())) return 4;
    if (!main_only)
        ok = Expect("helper immediate load", Run(folder, L"--type=renderer --helper"), 0) && ok;
    ok = Expect("main immediate load", Run(folder, L"--main"), 0) && ok;
    ok = Expect("main inspection then executable load", Run(folder, L"--inspect-first"), 0) && ok;
    if (!main_only)
        ok = Expect("helper inspection then executable load",
                    Run(folder, L"--type=renderer --inspect-first"), 0) && ok;

    if(!InstallFixture(folder,L"\\Spotify-good.dll")||!UseSpotXFixtureUrl(folder))return 10;
    ok = Expect("SpotX main blocked",Run(folder,L"--main"),0) && ok;
    if(!main_only)ok = Expect("SpotX helper blocked",Run(folder,L"--type=renderer --helper"),0) && ok;
    if(!InstallFixture(folder,L"\\Spotify-good.dll"))return 11;

    if (!WritePrivateProfileStringW(L"Misc", L"BlockUpdates", L"0", ini.c_str())) return 5;
    ok = Expect("disabled pass-through", Run(folder, L"--disabled"), 0) && ok;
    if (!main_only)
        ok = Expect("helper disabled pass-through",
                    Run(folder, L"--type=renderer --disabled"), 0) && ok;

    if (!InstallFixture(folder, L"\\Spotify-bad.dll")) return 6;
    if (!WritePrivateProfileStringW(L"Misc", L"BlockUpdates", L"1", ini.c_str())) return 7;
    ok = Expect("unsupported inspection is allowed",
                Run(folder, L"--inspect-first --inspect-only"), 0) && ok;
    const auto failure_log=folder+L"\\Floggfy\\Floggfy.log";
    DeleteFileW(failure_log.c_str());
    if(!WritePrivateProfileStringW(L"Debug",L"LogLevel",L"4",ini.c_str()))return 8;
    ok = Expect("enabled URL failure", Run(folder, L"--bad-enabled"),
                ERROR_DLL_INIT_FAILED) && ok;
    ok = HasFailureRecord(failure_log) && ok;
    DeleteFileW(failure_log.c_str());
    if(!main_only) {
        if(!WritePrivateProfileStringW(L"Debug",L"LogMaxMiB",L"1",ini.c_str()))return 12;
        {std::ofstream file{std::filesystem::path(failure_log),std::ios::binary};
         const auto full=std::string(1024*1024-1,'x')+'\n';file.write(full.data(),full.size());if(!file)return 13;}
        ok = Expect("helper URL failure",Run(folder,L"--type=renderer --bad-enabled"),ERROR_DLL_INIT_FAILED) && ok;
        ok = HasFailureRecord(failure_log) && ok;
        if(std::filesystem::file_size(std::filesystem::path(failure_log))>1024*1024){
            std::fprintf(stderr,"helper failure logging must honor configured LogMaxMiB\n");ok=false;
        }
        DeleteFileW(failure_log.c_str());
    }
    if(!WritePrivateProfileStringW(L"Misc",L"StartupProtection",L"0",ini.c_str()))return 15;
    ok = Expect("bypassed main URL failure",Run(folder,L"--bad-enabled"),77) && ok;
    ok = HasFailureRecord(failure_log) && ok;
    DeleteFileW(failure_log.c_str());
    if(!main_only) {
        ok = Expect("bypassed helper URL failure",Run(folder,L"--type=renderer --bad-enabled"),77) && ok;
        ok = HasFailureRecord(failure_log) && ok;
        DeleteFileW(failure_log.c_str());
    }
    if(!WritePrivateProfileStringW(L"Debug",L"LogLevel",L"0",ini.c_str()))return 9;
    for(bool strict:{true,false}) {
        if(!WritePrivateProfileStringW(L"Misc",L"StartupProtection",strict?L"1":L"0",ini.c_str()))return 16;
        const DWORD expected=strict?ERROR_DLL_INIT_FAILED:77;
        ok = Expect("silent main failure",Run(folder,L"--bad-enabled"),expected) && ok;
        if(GetFileAttributesW(failure_log.c_str())!=INVALID_FILE_ATTRIBUTES){
            std::fprintf(stderr,"LogLevel=0 must suppress synchronous failure logging\n");ok=false;
        }
        if(!main_only) {
            ok = Expect("silent helper failure",Run(folder,L"--type=renderer --bad-enabled"),expected) && ok;
            if(GetFileAttributesW(failure_log.c_str())!=INVALID_FILE_ATTRIBUTES){
                std::fprintf(stderr,"helper LogLevel=0 must suppress synchronous failure logging\n");ok=false;
            }
        }
    }

    if (!ok) return 1;
    std::puts("PASS: main/helper stock and SpotX startup; strict/bypass failures retain reasons and honor logging preferences");
    return 0;
}

