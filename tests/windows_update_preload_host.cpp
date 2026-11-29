#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <string>

namespace {
using UpdateDownload = void(__fastcall*)(void*, void*, void*, void*);
using Count = unsigned long long(__fastcall*)();

template<class T>
T Export(HMODULE module, const char* name) {
    const auto raw = GetProcAddress(module, name);
    T value = nullptr;
    static_assert(sizeof(value) == sizeof(raw));
    std::memcpy(&value, &raw, sizeof(value));
    return value;
}

bool HasArgument(int argc, wchar_t** argv, const wchar_t* expected) {
    for (int index = 1; index < argc; ++index)
        if (!_wcsicmp(argv[index], expected)) return true;
    return false;
}
}

int wmain(int argc, wchar_t** argv) {
    wchar_t executable[32768]{};
    const DWORD length = GetModuleFileNameW(nullptr, executable, 32768);
    if (!length || length >= 32768) return 10;
    std::wstring folder(executable, length);
    const auto slash = folder.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return 11;
    folder.resize(slash + 1);

    const auto proxy = LoadLibraryExW((folder + L"version.dll").c_str(), nullptr,
        LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!proxy) return 12;
    if (!LoadLibraryW(L"kernel32.dll")) return 15;

    const auto path = folder + L"Spotify.dll";
    if (HasArgument(argc, argv, L"--inspect-first")) {
        const auto inspection = LoadLibraryExW(path.c_str(), nullptr,
            DONT_RESOLVE_DLL_REFERENCES | LOAD_WITH_ALTERED_SEARCH_PATH);
        if (!inspection) return 17;
        const auto entry = Export<const unsigned char*>(inspection, "FixtureUpdateDownload");
        if (!entry) return 18;
        Sleep(150);
        // The fixture starts with mov, so a jump here means the temporary
        // inspection view consumed the executable load's protection.
        if (entry[0] != 0x48) return 19;
        if (!FreeLibrary(inspection)) return 22;
        const auto deadline = GetTickCount64() + 1000;
        while (GetModuleHandleW(L"Spotify.dll")) {
            if (GetTickCount64() >= deadline) return 23;
            Sleep(1);
        }
        if (HasArgument(argc, argv, L"--inspect-only")) return 0;
    }

    const auto spotify = LoadLibraryW(path.c_str());
    if (!spotify) return 13;
    if (HasArgument(argc, argv, L"--bad-enabled")) return 77;

    const auto download = Export<UpdateDownload>(spotify, "FixtureUpdateDownload");
    const auto count = Export<Count>(spotify, "FixtureDownloadCalls");
    if (!download || !count) return 14;
    download(reinterpret_cast<void*>(1), reinterpret_cast<void*>(2),
             reinterpret_cast<void*>(3), reinterpret_cast<void*>(4));
    const auto repeated = LoadLibraryW((folder + L"Spotify.dll").c_str());
    if (repeated != spotify) return 16;
    download(reinterpret_cast<void*>(1), reinterpret_cast<void*>(2),
             reinterpret_cast<void*>(3), reinterpret_cast<void*>(4));

    const bool expect_blocked = !HasArgument(argc, argv, L"--disabled");
    const auto calls = count();
    if (expect_blocked && calls != 0) return 20;
    if (!expect_blocked && calls != 2) return 21;
    return 0;
}

