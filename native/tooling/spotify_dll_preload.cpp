#include "spotify_dll_preload.h"

#include "pe_imports.h"
#include "update_blocker.h"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <initializer_list>

namespace updates {
namespace {
using LoadW = HMODULE(WINAPI*)(LPCWSTR);
using LoadExW = HMODULE(WINAPI*)(LPCWSTR, HANDLE, DWORD);
using LoadExA = HMODULE(WINAPI*)(LPCSTR, HANDLE, DWORD);

std::atomic<LoadW> original_w{nullptr};
std::atomic<LoadExW> original_ex_w{nullptr};
std::atomic<LoadExA> original_ex_a{nullptr};
std::atomic<int> configured{-1};
std::atomic<int> protection{0}; // 0=pending, 1=attaching, 2=attached, 3=failed
std::atomic<bool> installed{false};
std::atomic<bool> required{true};

template<class T>
T Function(FARPROC value) noexcept {
    T result = nullptr;
    static_assert(sizeof(result) == sizeof(value));
    std::memcpy(&result, &value, sizeof(result));
    return result;
}

DWORD MappedImageSize(HMODULE module) noexcept {
    if (!module) return 0;
    const auto* base = reinterpret_cast<const std::uint8_t*>(module);
    IMAGE_DOS_HEADER dos{};
    std::memcpy(&dos, base, sizeof(dos));
    if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0 || dos.e_lfanew > 0x100000)
        return 0;
    IMAGE_NT_HEADERS64 nt{};
    std::memcpy(&nt, base + dos.e_lfanew, sizeof(nt));
    if (nt.Signature != IMAGE_NT_SIGNATURE || nt.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
        nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC)
        return 0;
    return nt.OptionalHeader.SizeOfImage;
}

bool WriteSlot(void** slot, void* value, void** previous) noexcept {
    if (!slot || !value) return false;
    DWORD protection_value = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &protection_value)) return false;
    const auto old = InterlockedExchangePointer(
        reinterpret_cast<void* volatile*>(slot), value);
    DWORD ignored = 0;
    if (!VirtualProtect(slot, sizeof(void*), protection_value, &ignored)) {
        DWORD writable = 0;
        if (VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &writable)) {
            InterlockedExchangePointer(reinterpret_cast<void* volatile*>(slot), old);
            VirtualProtect(slot, sizeof(void*), protection_value, &ignored);
        }
        return false;
    }
    if (previous) *previous = old;
    return true;
}

[[noreturn]] void FailClosed() noexcept {
    TerminateProcess(GetCurrentProcess(), ERROR_DLL_INIT_FAILED);
    for (;;) Sleep(INFINITE);
}

bool IsSpotifyDll(HMODULE module) noexcept {
    if (!module) return false;
    wchar_t path[32768]{};
    const DWORD length = GetModuleFileNameW(module, path, 32768);
    if (!length || length >= 32768) return false;
    const wchar_t* name = path;
    for (const wchar_t* cursor = path; *cursor; ++cursor)
        if (*cursor == L'\\' || *cursor == L'/') name = cursor + 1;
    return !_wcsicmp(name, L"Spotify.dll");
}

void WaitForConfiguration() noexcept {
    const auto deadline = GetTickCount64() + 15000;
    while (configured.load(std::memory_order_acquire) < 0) {
        if (GetTickCount64() >= deadline) FailClosed();
        Sleep(1);
    }
}

void Protect(HMODULE module) noexcept {
    if (!IsSpotifyDll(module)) return;
    WaitForConfiguration();
    int expected = 0;
    if (protection.compare_exchange_strong(expected, 1, std::memory_order_acq_rel)) {
        const bool attached = AttachAfterLoaderReturn(module);
        protection.store(attached ? 2 : 3, std::memory_order_release);
        if (!attached && required.load(std::memory_order_acquire)) FailClosed();
        return;
    }
    while (protection.load(std::memory_order_acquire) == 1) Sleep(1);
    if (protection.load(std::memory_order_acquire) != 2 &&
        required.load(std::memory_order_acquire))
        FailClosed();
}

constexpr DWORD inspection_load = DONT_RESOLVE_DLL_REFERENCES |
    LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_DATAFILE_EXCLUSIVE |
    LOAD_LIBRARY_AS_IMAGE_RESOURCE;

HMODULE WINAPI HookLoadLibraryW(LPCWSTR path) {
    const auto original = original_w.load(std::memory_order_acquire);
    const auto module = original ? original(path) : nullptr;
    Protect(module);
    return module;
}

HMODULE WINAPI HookLoadLibraryExW(LPCWSTR path, HANDLE file, DWORD flags) {
    const auto original = original_ex_w.load(std::memory_order_acquire);
    const auto module = original ? original(path, file, flags) : nullptr;
    // Spotify inspects the image before unloading it and loading it for
    // execution. Windows can reuse the same address for the second mapping.
    if (!(flags & inspection_load)) Protect(module);
    return module;
}

HMODULE WINAPI HookLoadLibraryExA(LPCSTR path, HANDLE file, DWORD flags) {
    const auto original = original_ex_a.load(std::memory_order_acquire);
    const auto module = original ? original(path, file, flags) : nullptr;
    if (!(flags & inspection_load)) Protect(module);
    return module;
}

struct ImportPatch {
    void** slot = nullptr;
    void* previous = nullptr;
};
}

bool InstallSpotifyDllPreload(HMODULE owner) noexcept {
    if (!owner) return false;
    if (installed.load(std::memory_order_acquire)) return true;
    const auto host = GetModuleHandleW(nullptr);
    const DWORD size = MappedImageSize(host);
    const auto kernel = GetModuleHandleW(L"kernel32.dll");
    if (!host || !size || !kernel) return false;

    struct Api {
        const char* name;
        void* replacement;
        FARPROC original;
    } apis[] = {
        {"LoadLibraryW", reinterpret_cast<void*>(&HookLoadLibraryW),
         GetProcAddress(kernel, "LoadLibraryW")},
        {"LoadLibraryExW", reinterpret_cast<void*>(&HookLoadLibraryExW),
         GetProcAddress(kernel, "LoadLibraryExW")},
        {"LoadLibraryExA", reinterpret_cast<void*>(&HookLoadLibraryExA),
         GetProcAddress(kernel, "LoadLibraryExA")},
    };
    if (!apis[0].original || !apis[1].original || !apis[2].original) return false;
    original_w.store(Function<LoadW>(apis[0].original), std::memory_order_release);
    original_ex_w.store(Function<LoadExW>(apis[1].original), std::memory_order_release);
    original_ex_a.store(Function<LoadExA>(apis[2].original), std::memory_order_release);

    auto* image = reinterpret_cast<std::uint8_t*>(host);
    ImportPatch patches[6]{};
    unsigned count = 0;
    for (const auto& api : apis) {
        const auto slots = hooks::FindImportSlots(image, size, nullptr, api.name);
        if (slots.malformed) goto rollback;
        for (void** slot : {slots.normal, slots.delay}) {
            if (!slot) continue;
            if (*slot == api.replacement) continue;
            if (count == 6 || !WriteSlot(slot, api.replacement, &patches[count].previous))
                goto rollback;
            patches[count++].slot = slot;
        }
    }
    if (!count) return false;
    installed.store(true, std::memory_order_release);
    return true;

rollback:
    while (count) {
        --count;
        WriteSlot(patches[count].slot, patches[count].previous, nullptr);
    }
    return false;
}

void ConfigureSpotifyDllPreload(bool block_required) noexcept {
    required.store(block_required, std::memory_order_release);
    configured.store(block_required ? 1 : 0, std::memory_order_release);
    if (block_required && !SpotifyDllPreloadInstalled()) FailClosed();
}

bool SpotifyDllPreloadInstalled() noexcept {
    return installed.load(std::memory_order_acquire);
}

bool SpotifyDllExecutableLoadComplete() noexcept {
    return protection.load(std::memory_order_acquire) >= 2;
}

} // namespace updates

