#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "../native/tooling/spotify_hook_discovery.h"
#include "../native/tooling/spotify_update_discovery.h"
#include <cassert>
#include <cstdio>
#include <cwchar>

namespace {
const char* Name(spotify::DiscoveryResult result) {
    switch(result) {
    case spotify::DiscoveryResult::Found:return "found";
    case spotify::DiscoveryResult::InvalidImage:return "invalid-image";
    case spotify::DiscoveryResult::MissingTarget:return "missing-target";
    case spotify::DiscoveryResult::AmbiguousTarget:return "ambiguous-target";
    case spotify::DiscoveryResult::InconsistentLayout:return "inconsistent-layout";
    }
    return "unknown";
}
const char* Name(updates::DiscoveryResult result) {
    switch(result) {
    case updates::DiscoveryResult::Found:return "found";
    case updates::DiscoveryResult::InvalidImage:return "invalid-image";
    case updates::DiscoveryResult::MissingTarget:return "missing-target";
    case updates::DiscoveryResult::AmbiguousTarget:return "ambiguous-target";
    case updates::DiscoveryResult::InconsistentLayout:return "inconsistent-layout";
    }
    return "unknown";
}
}

int wmain(int argc,wchar_t** argv) {
    const bool probe=argc==3&&!std::wcscmp(argv[1],L"--probe");
    if((!probe&&argc!=2)||(probe&&argc!=3)){std::puts("SKIP: decoded-output current-client discovery (no binary supplied)");return 0;}
    HMODULE module=LoadLibraryExW(argv[probe?2:1],nullptr,DONT_RESOLVE_DLL_REFERENCES);
    assert(module);auto* base=reinterpret_cast<unsigned char*>(module);
    auto* dos=reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    auto* nt=reinterpret_cast<IMAGE_NT_HEADERS64*>(base+dos->e_lfanew);
    spotify::DecodedOutputTarget decoded{};
    const auto result=spotify::DiscoverDecodedOutputTarget(base,nt->OptionalHeader.SizeOfImage,decoded);
    if(probe) {
        spotify::ConnectDecodeTargets connect{};
        updates::Targets update{};
        const auto connect_result=spotify::DiscoverConnectDecodeTargets(base,nt->OptionalHeader.SizeOfImage,connect);
        const auto update_result=updates::DiscoverTargets(base,nt->OptionalHeader.SizeOfImage,update);
        std::printf("decoded=%s decoded_rva=0x%x caller_rva=0x%x decoder_offset=%d connect=%s update=%s update_download=0x%x update_ready=0x%x\n",
            Name(result),decoded.rva,decoded.caller_rva,decoded.decoder_offset,Name(connect_result),
            Name(update_result),update.download,update.ready);
        FreeLibrary(module);return result==spotify::DiscoveryResult::Found&&
            update_result==updates::DiscoveryResult::Found?0:4;
    }
    assert(result==spotify::DiscoveryResult::Found);
    assert(decoded.rva&&decoded.caller_rva&&decoded.decoder_offset>0);
    std::printf("PASS: current-client shared decoder decoded_rva=0x%x caller_rva=0x%x decoder_offset=%d\n",
        decoded.rva,decoded.caller_rva,decoded.decoder_offset);
    FreeLibrary(module);return 0;
}
