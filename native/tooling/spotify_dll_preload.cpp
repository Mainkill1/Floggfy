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
HMODULE proxy_owner=nullptr;
Failure install_failure{"preload-install","not-installed",ERROR_NOT_READY,"not-called"};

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
        const auto error=GetLastError();
        DWORD writable = 0;
        if (VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &writable)) {
            InterlockedExchangePointer(reinterpret_cast<void* volatile*>(slot), old);
            VirtualProtect(slot, sizeof(void*), protection_value, &ignored);
        }
        SetLastError(error);
        return false;
    }
    if (previous) *previous = old;
    return true;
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

bool WaitForConfiguration() noexcept {
    if(protection.load(std::memory_order_acquire)==3)return false;
    const auto deadline = GetTickCount64() + 15000;
    while (configured.load(std::memory_order_acquire) < 0) {
        if(protection.load(std::memory_order_acquire)==3)return false;
        int expected=0;
        if (GetTickCount64() >= deadline&&
            protection.compare_exchange_strong(expected,1,std::memory_order_acq_rel)) {
            startup::HandleFailure(proxy_owner,"update protection",
                {"configuration","timeout",ERROR_TIMEOUT,"not-called"});
            protection.store(3,std::memory_order_release);
            return false;
        }
        Sleep(1);
    }
    return true;
}

void Protect(HMODULE module) noexcept {
    if (!IsSpotifyDll(module)) return;
    if(!WaitForConfiguration())return;
    int expected = 0;
    if (protection.compare_exchange_strong(expected, 1, std::memory_order_acq_rel)) {
        const bool attached = AttachAfterLoaderReturn(module);
        if (!attached && required.load(std::memory_order_acquire))
            startup::HandleFailure(proxy_owner,"update protection",LastFailure());
        protection.store(attached ? 2 : 3, std::memory_order_release);
        return;
    }
    while (protection.load(std::memory_order_acquire) == 1) Sleep(1);
    // The attaching thread completes the policy decision before publishing 3.
    // A strict failure never lets another loader caller return first.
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
    proxy_owner=owner;
    if (!owner) {install_failure={"preload-install","owner-unavailable",ERROR_INVALID_HANDLE,"not-called"};return false;}
    if (installed.load(std::memory_order_acquire)) return true;
    const auto host = GetModuleHandleW(nullptr);
    const DWORD size = MappedImageSize(host);
    const auto kernel = GetModuleHandleW(L"kernel32.dll");
    if (!host || !size || !kernel) {
        install_failure={"preload-install","host-image-or-kernel",ERROR_BAD_EXE_FORMAT,"not-called"};return false;
    }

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
    if (!apis[0].original || !apis[1].original || !apis[2].original) {
        install_failure={"preload-install","loader-export-missing",ERROR_PROC_NOT_FOUND,"not-called"};return false;
    }
    original_w.store(Function<LoadW>(apis[0].original), std::memory_order_release);
    original_ex_w.store(Function<LoadExW>(apis[1].original), std::memory_order_release);
    original_ex_a.store(Function<LoadExA>(apis[2].original), std::memory_order_release);

    auto* image = reinterpret_cast<std::uint8_t*>(host);
    ImportPatch patches[6]{};
    unsigned count = 0;
    for (const auto& api : apis) {
        const auto slots = hooks::FindImportSlots(image, size, nullptr, api.name);
        if (slots.malformed) {
            install_failure={"preload-install","malformed-imports",ERROR_BAD_EXE_FORMAT,"not-called"};goto rollback;
        }
        for (void** slot : {slots.normal, slots.delay}) {
            if (!slot) continue;
            if (*slot == api.replacement) continue;
            if (count == 6 || !WriteSlot(slot, api.replacement, &patches[count].previous)) {
                install_failure={"preload-install","import-write-failed",count==6?ERROR_INSUFFICIENT_BUFFER:GetLastError(),"not-called"};
                goto rollback;
            }
            patches[count++].slot = slot;
        }
    }
    if (!count) {install_failure={"preload-install","loader-imports-missing",ERROR_PROC_NOT_FOUND,"not-called"};return false;}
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
    if (block_required && !SpotifyDllPreloadInstalled())
        startup::HandleFailure(proxy_owner,"update protection",install_failure);
}

void BypassPendingSpotifyDllPreload() noexcept {
    if(configured.load(std::memory_order_acquire)>=0)return;
    required.store(false,std::memory_order_release);
    int pending=0;
    protection.compare_exchange_strong(pending,3,std::memory_order_acq_rel);
    configured.store(0,std::memory_order_release);
}

bool SpotifyDllPreloadInstalled() noexcept {
    return installed.load(std::memory_order_acquire);
}

bool SpotifyDllExecutableLoadComplete() noexcept {
    return protection.load(std::memory_order_acquire) >= 2;
}

} // namespace updates

