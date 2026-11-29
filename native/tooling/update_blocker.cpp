#include "update_blocker.h"
#include "spotify_update_discovery.h"
#include "update_url_patch.h"
#include "../vendor/minhook/include/MinHook.h"

#include <atomic>
#include <cstring>
#include <psapi.h>

namespace updates {
namespace {
using UpdateDownload=void (__fastcall*)(void*,void*,void*,void*);
using UpdateReady=void (__fastcall*)(void*,bool,bool,bool);

SRWLOCK state_lock=SRWLOCK_INIT;
struct Lock {
    Lock(){AcquireSRWLockExclusive(&state_lock);}
    ~Lock(){ReleaseSRWLockExclusive(&state_lock);}
};
std::atomic<bool> blocking{false};
std::atomic<UpdateDownload> original_download{nullptr};
std::atomic<UpdateReady> original_ready{nullptr};
bool initialized=false,attached=false,available=false,requested=false;
HMODULE attached_module=nullptr;
DWORD last_error=ERROR_NOT_READY;

void __fastcall HookUpdateDownload(void* self,void* version,void* url,void* request) {
    if(blocking.load(std::memory_order_acquire))return;
    const auto original=original_download.load(std::memory_order_acquire);
    if(original)original(self,version,url,request);
}
void __fastcall HookUpdateReady(void* self,bool success,bool critical,bool apply) {
    if(blocking.load(std::memory_order_acquire))return;
    const auto original=original_ready.load(std::memory_order_acquire);
    if(original)original(self,success,critical,apply);
}
DWORD Error(DiscoveryResult result) {
    switch(result) {
    case DiscoveryResult::InvalidImage:return ERROR_BAD_EXE_FORMAT;
    case DiscoveryResult::MissingTarget:return ERROR_NOT_FOUND;
    case DiscoveryResult::AmbiguousTarget:return ERROR_DUP_NAME;
    case DiscoveryResult::InconsistentLayout:return ERROR_INVALID_DATA;
    case DiscoveryResult::Found:return ERROR_SUCCESS;
    }
    return ERROR_INVALID_DATA;
}
bool Fail(DWORD error) {
    last_error=error?error:ERROR_INVALID_DATA;
    return false;
}
template<class T> T Function(void* value) {
    T result=nullptr;static_assert(sizeof(result)==sizeof(value));
    std::memcpy(&result,&value,sizeof(result));return result;
}
bool Apply(bool enabled) {
    if(!attached)return Fail(ERROR_NOT_READY);
    const char* address=nullptr;
    if(enabled) {
        if(!SetUpdateUrlRedirect(attached_module,true,&address)||
           !UpdateUrlRedirected(address)) {
            available=false;return Fail(GetLastError());
        }
        blocking.store(true,std::memory_order_release);
    } else {
        blocking.store(false,std::memory_order_release);
        if(!SetUpdateUrlRedirect(attached_module,false,&address)||
           UpdateUrlRedirected(address)) {
            blocking.store(true,std::memory_order_release);
            available=false;return Fail(GetLastError());
        }
    }
    requested=enabled;available=true;last_error=ERROR_SUCCESS;return true;
}
void RemoveHooks(void* download,void* ready) {
    MH_DisableHook(download);MH_DisableHook(ready);
    MH_RemoveHook(download);MH_RemoveHook(ready);
    original_download.store(nullptr,std::memory_order_release);
    original_ready.store(nullptr,std::memory_order_release);
}
}

bool Initialize(bool enabled) {
    Lock lock;
    if(attached)return Apply(enabled);
    initialized=true;requested=enabled;available=false;
    blocking.store(false,std::memory_order_release);
    last_error=ERROR_SUCCESS;return true;
}
bool Attach(HMODULE spotify) {
    Lock lock;
    if(!initialized)return Fail(ERROR_NOT_READY);
    if(attached) {
        if(spotify!=attached_module)return Fail(ERROR_ALREADY_EXISTS);
        return Apply(requested);
    }
    MODULEINFO info{};
    if(!spotify||!K32GetModuleInformation(GetCurrentProcess(),spotify,&info,sizeof(info)))
        return Fail(GetLastError());
    // GetModuleHandle can observe Spotify.dll after mapping but before its IAT
    // has been fixed up. Do no full-image work until that load phase ends.
    if(!MappedImportsReady(static_cast<const std::uint8_t*>(info.lpBaseOfDll),info.SizeOfImage))
        return Fail(ERROR_RETRY);
    Targets targets{};
    const auto result=DiscoverTargets(static_cast<const std::uint8_t*>(info.lpBaseOfDll),
                                      info.SizeOfImage,targets);
    if(result!=DiscoveryResult::Found)return Fail(Error(result));
    if(requested) {
        const char* address=nullptr;
        if(!SetUpdateUrlRedirect(spotify,true,&address)||!UpdateUrlRedirected(address))
            return Fail(GetLastError());
    }
    auto* const base=static_cast<std::uint8_t*>(info.lpBaseOfDll);
    void* const download=base+targets.download;
    void* const ready=base+targets.ready;
    auto status=MH_Initialize();
    if(status!=MH_OK&&status!=MH_ERROR_ALREADY_INITIALIZED)return Fail(ERROR_DLL_INIT_FAILED);
    void* raw_download=nullptr;void* raw_ready=nullptr;
    status=MH_CreateHook(download,reinterpret_cast<void*>(&HookUpdateDownload),&raw_download);
    if(status!=MH_OK)return Fail(ERROR_INVALID_FUNCTION);
    status=MH_CreateHook(ready,reinterpret_cast<void*>(&HookUpdateReady),&raw_ready);
    if(status!=MH_OK){MH_RemoveHook(download);return Fail(ERROR_INVALID_FUNCTION);}
    original_download.store(Function<UpdateDownload>(raw_download),std::memory_order_release);
    original_ready.store(Function<UpdateReady>(raw_ready),std::memory_order_release);
    if(MH_QueueEnableHook(download)!=MH_OK||MH_QueueEnableHook(ready)!=MH_OK||
       MH_ApplyQueued()!=MH_OK) {
        RemoveHooks(download,ready);return Fail(ERROR_DLL_INIT_FAILED);
    }
    attached=true;attached_module=spotify;
    if(!Apply(requested))return false;
    return true;
}
bool SetBlocked(bool value) {
    Lock lock;return Apply(value);
}
bool Blocked(){return blocking.load(std::memory_order_acquire);}
bool Available(){Lock lock;return available;}
DWORD LastError(){Lock lock;return last_error;}

} // namespace updates
