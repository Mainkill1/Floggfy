#pragma once
#include <windows.h>
#include <psapi.h>
#include <algorithm>
#include <cstring>
#include <string_view>

namespace updates {
inline constexpr char original_url[] = "https://spclient.wg.spotify.com/desktop-update/v2/update";
inline constexpr char spotx_url[] = "https://spclient.wg.spotify.com/desktop-update/v7/update";
inline constexpr char loopback_url[] = "https://127.0.0.1/desktop-updates/are/not/desired/thanks";
static_assert(sizeof(original_url) == 57 && sizeof(original_url) == sizeof(loopback_url) &&
              sizeof(original_url) == sizeof(spotx_url));

// Retain the observed source URL across toggles so opting out preserves SpotX.
inline bool SetUpdateUrlRedirect(HMODULE module,bool enabled,const char** address,
                                 const char** restore_url=nullptr) {
    if(address)*address=nullptr;
    MODULEINFO info{};
    if (!module) {SetLastError(ERROR_INVALID_HANDLE);return false;}
    if (!K32GetModuleInformation(GetCurrentProcess(), module, &info, sizeof(info))) return false;
    const auto base = static_cast<char*>(info.lpBaseOfDll);
    const size_t size = info.SizeOfImage;
    if (size < sizeof(IMAGE_DOS_HEADER)) {SetLastError(ERROR_BAD_EXE_FORMAT);return false;}
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < LONG(sizeof(*dos)) ||
        size_t(dos->e_lfanew) > size || size - size_t(dos->e_lfanew) < sizeof(IMAGE_NT_HEADERS64)) {
        SetLastError(ERROR_BAD_EXE_FORMAT);return false;
    }
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
        nt->FileHeader.SizeOfOptionalHeader != sizeof(IMAGE_OPTIONAL_HEADER64)) {
        SetLastError(ERROR_BAD_EXE_FORMAT);return false;
    }
    const size_t table = size_t(dos->e_lfanew) + sizeof(*nt);
    if (nt->FileHeader.NumberOfSections > (size - table) / sizeof(IMAGE_SECTION_HEADER)) {
        SetLastError(ERROR_BAD_EXE_FORMAT);return false;
    }
    const auto* sections = reinterpret_cast<const IMAGE_SECTION_HEADER*>(base + table);

    constexpr std::string_view original(original_url, sizeof(original_url));
    constexpr std::string_view redirected(loopback_url, sizeof(loopback_url));
    constexpr std::string_view known[]={original,{spotx_url,sizeof(spotx_url)},redirected};
    char* match = nullptr;
    const char* source_url=nullptr;
    bool already_redirected = false;
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        const auto& section = sections[i];
        constexpr DWORD data = IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_MEM_READ;
        constexpr DWORD skip = IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_WRITE | IMAGE_SCN_MEM_DISCARDABLE;
        if ((section.Characteristics & data) != data || (section.Characteristics & skip) ||
            section.VirtualAddress >= size) continue;
        const auto length = std::min<size_t>(section.Misc.VirtualSize, size - section.VirtualAddress);
        auto* start = base + section.VirtualAddress;
        const auto* end = start + length;
        while (start < end) {
            MEMORY_BASIC_INFORMATION region{};
            if (!VirtualQuery(start, &region, sizeof(region))) return false;
            const auto* region_base = static_cast<const char*>(region.BaseAddress);
            const auto count = std::min<size_t>(end - start, region.RegionSize - (start - region_base));
            if (region.State == MEM_COMMIT && (region.Protect == PAGE_READONLY ||
                    region.Protect == PAGE_READWRITE || region.Protect == PAGE_WRITECOPY)) {
                const std::string_view bytes(start, count);
                for(const auto needle:known) {
                    const auto offset=bytes.find(needle);
                    if(offset==bytes.npos)continue;
                    if (match || bytes.find(needle,offset+1)!=bytes.npos) {
                        SetLastError(ERROR_DUP_NAME);return false;
                    }
                    already_redirected=needle.data()==loopback_url;
                    source_url=already_redirected?nullptr:needle.data();
                    match = start + offset;
                }
            }
            start += count;
        }
    }
    if (!match) {SetLastError(ERROR_NOT_FOUND);return false;}
    if(address)*address=match;
    if(enabled&&source_url==spotx_url&&!restore_url) {SetLastError(ERROR_INVALID_PARAMETER);return false;}
    if(restore_url&&source_url)*restore_url=source_url;
    if(enabled==already_redirected){SetLastError(ERROR_SUCCESS);return true;}

    // Change private image data; leave the file on disk untouched.
    DWORD previous = 0;
    if (!VirtualProtect(match, original.size(), PAGE_WRITECOPY, &previous)) return false;
    const auto restored=restore_url&&*restore_url==spotx_url?known[1]:original;
    const auto replacement=enabled?redirected:restored;
    std::memcpy(match,replacement.data(),replacement.size());
    DWORD ignored = 0;
    if(!VirtualProtect(match,original.size(),previous,&ignored))return false;
    SetLastError(ERROR_SUCCESS);return true;
}

inline bool UpdateUrlRedirected(const char* address) {
    if(!address)return false;
    char value[sizeof(loopback_url)]{};
    SIZE_T count = 0;
    return ReadProcessMemory(GetCurrentProcess(), address, value, sizeof(value), &count) &&
           count == sizeof(value) && std::memcmp(value, loopback_url, sizeof(value)) == 0;
}
inline const char* RedirectUpdateUrl(HMODULE module) {
    const char* address=nullptr;
    return SetUpdateUrlRedirect(module,true,&address)?address:nullptr;
}
inline bool UpdateUrlStillRedirected(const char* address) {return UpdateUrlRedirected(address);}
}
