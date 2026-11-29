#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdio>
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
}

int wmain(int argc, wchar_t** argv) {
    if (argc < 2 || argc > 3) return 2;
    const std::wstring folder = argv[1];
    const bool main_only = argc == 3 && !_wcsicmp(argv[2], L"--main-only");
    const auto ini = folder + L"\\SpotifyHistory.ini";
    bool ok = true;

    if (!InstallFixture(folder, L"\\Spotify-good.dll")) return 3;
    if (!WritePrivateProfileStringW(L"Misc", L"BlockUpdates", L"1", ini.c_str())) return 4;
    if (!main_only)
        ok = Expect("helper immediate load", Run(folder, L"--type=renderer --helper"), 0) && ok;
    ok = Expect("main immediate load", Run(folder, L"--main"), 0) && ok;
    ok = Expect("main inspection then executable load", Run(folder, L"--inspect-first"), 0) && ok;
    if (!main_only)
        ok = Expect("helper inspection then executable load",
                    Run(folder, L"--type=renderer --inspect-first"), 0) && ok;

    if (!WritePrivateProfileStringW(L"Misc", L"BlockUpdates", L"0", ini.c_str())) return 5;
    ok = Expect("disabled pass-through", Run(folder, L"--disabled"), 0) && ok;
    if (!main_only)
        ok = Expect("helper disabled pass-through",
                    Run(folder, L"--type=renderer --disabled"), 0) && ok;

    if (!InstallFixture(folder, L"\\Spotify-bad.dll")) return 6;
    if (!WritePrivateProfileStringW(L"Misc", L"BlockUpdates", L"1", ini.c_str())) return 7;
    ok = Expect("unsupported inspection is allowed",
                Run(folder, L"--inspect-first --inspect-only"), 0) && ok;
    ok = Expect("enabled discovery failure", Run(folder, L"--bad-enabled"),
                ERROR_DLL_INIT_FAILED) && ok;

    if (!ok) return 1;
    std::puts("PASS: main/helper executable loads are protected before return; inspection and opt-out pass through; enabled failure closes");
    return 0;
}

