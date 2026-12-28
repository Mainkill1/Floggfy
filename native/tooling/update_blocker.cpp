#include "update_blocker.h"
#include "hook_rollback.h"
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
Failure last_failure;
const char* restore_url=nullptr;
hooks::CallbackCounter callbacks;

void __fastcall HookUpdateDownload(void* self,void* version,void* url,void* request) {
    auto callback=callbacks.Enter();
    if(blocking.load(std::memory_order_acquire))return;
    const auto original=original_download.load(std::memory_order_acquire);
    if(original)original(self,version,url,request);
}
void __fastcall HookUpdateReady(void* self,bool success,bool critical,bool apply) {
    auto callback=callbacks.Enter();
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
const char* DiscoveryReason(DiscoveryResult result) {
    switch(result) {
    case DiscoveryResult::InvalidImage:return "invalid-image";
    case DiscoveryResult::MissingTarget:return "missing-target";
    case DiscoveryResult::AmbiguousTarget:return "ambiguous-target";
    case DiscoveryResult::InconsistentLayout:return "inconsistent-layout";
    case DiscoveryResult::Found:return "none";
    }
    return "unknown";
}
bool Fail(DWORD error,const char* stage,const char* reason,const char* minhook="not-called") {
    last_error=error?error:ERROR_INVALID_DATA;
    last_failure={stage,reason,last_error,minhook};
    return false;
}
template<class T> T Function(void* value) {
    T result=nullptr;static_assert(sizeof(result)==sizeof(value));
    std::memcpy(&result,&value,sizeof(result));return result;
}
bool Apply(bool enabled) {
    if(!attached)return Fail(ERROR_NOT_READY,"initialization","hooks-not-attached");
    const char* address=nullptr;
    requested=enabled;
    if(enabled) {
        // Revalidation can run concurrently with either detour. Keep already
        // blocked callbacks suppressed throughout URL validation.
        if(!SetUpdateUrlRedirect(attached_module,true,&address,&restore_url)||
           !UpdateUrlRedirected(address)) {
            blocking.store(false,std::memory_order_release);
            available=true;return Fail(GetLastError(),"url-redirect","redirect-failed");
        }
        blocking.store(true,std::memory_order_release);
    } else {
        // Opt-out passes through even if restoration has to be retried.
        blocking.store(false,std::memory_order_release);
        if(!SetUpdateUrlRedirect(attached_module,false,&address,&restore_url)||
           UpdateUrlRedirected(address)) {
            available=true;return Fail(GetLastError(),"url-restore","restore-failed");
        }
    }
    available=true;last_error=ERROR_SUCCESS;last_failure={};return true;
}
bool SafeDisable(MH_STATUS status) {
    return status==MH_OK||status==MH_ERROR_DISABLED||status==MH_ERROR_NOT_CREATED;
}
bool SafeRemove(MH_STATUS status) {
    return status==MH_OK||status==MH_ERROR_NOT_CREATED;
}
bool RemoveHooks(void* download,void* ready) {
    blocking.store(false,std::memory_order_release);
    void* targets[]={download,ready};
    const bool released=hooks::RollbackPair(
        [&](unsigned index){return SafeDisable(MH_DisableHook(targets[index]));},
        [&]{
            for(unsigned waited=0;callbacks.Active()&&waited<5000;++waited)Sleep(1);
            return callbacks.Active()==0;
        },
        [&](unsigned index){return SafeRemove(MH_RemoveHook(targets[index]));});
    if(!released)return false;
    original_download.store(nullptr,std::memory_order_release);
    original_ready.store(nullptr,std::memory_order_release);
    return true;
}
bool AttachLocked(HMODULE spotify,bool require_imports_ready) {
    if(!initialized)return Fail(ERROR_NOT_READY,"initialization","not-initialized");
    if(attached) {
        if(spotify!=attached_module)return Fail(ERROR_ALREADY_EXISTS,"initialization","module-changed");
        return Apply(requested);
    }
    MODULEINFO info{};
    if(!spotify||!K32GetModuleInformation(GetCurrentProcess(),spotify,&info,sizeof(info)))
        return Fail(spotify?GetLastError():ERROR_INVALID_HANDLE,"image","module-information");
    // Polling can observe Spotify.dll while the Windows loader is still
    // resolving imports. A synchronous loader wrapper calls the alternate
    // entry only after LoadLibrary has returned and may legitimately observe
    // lazy import tokens that Spotify resolves later.
    if(require_imports_ready&&
       !MappedImportsReady(static_cast<const std::uint8_t*>(info.lpBaseOfDll),info.SizeOfImage))
        return Fail(ERROR_RETRY,"imports","imports-not-ready");
    Targets targets{};
    const auto result=DiscoverTargets(static_cast<const std::uint8_t*>(info.lpBaseOfDll),
                                      info.SizeOfImage,targets);
    if(result!=DiscoveryResult::Found)return Fail(Error(result),"discovery",DiscoveryReason(result));
    auto* const base=static_cast<std::uint8_t*>(info.lpBaseOfDll);
    void* const download=base+targets.download;
    void* const ready=base+targets.ready;
    auto status=MH_Initialize();
    if(status!=MH_OK&&status!=MH_ERROR_ALREADY_INITIALIZED)
        return Fail(ERROR_DLL_INIT_FAILED,"initialization","minhook",MH_StatusToString(status));
    void* raw_download=nullptr;void* raw_ready=nullptr;
    status=MH_CreateHook(download,reinterpret_cast<void*>(&HookUpdateDownload),&raw_download);
    if(status!=MH_OK)return Fail(ERROR_INVALID_FUNCTION,"hook-create","download",MH_StatusToString(status));
    status=MH_CreateHook(ready,reinterpret_cast<void*>(&HookUpdateReady),&raw_ready);
    if(status!=MH_OK){
        if(!SafeRemove(MH_RemoveHook(download))) {
            original_download.store(Function<UpdateDownload>(raw_download),std::memory_order_release);
            attached=true;attached_module=spotify;available=false;
        }
        return Fail(ERROR_INVALID_FUNCTION,"hook-create","ready",MH_StatusToString(status));
    }
    original_download.store(Function<UpdateDownload>(raw_download),std::memory_order_release);
    original_ready.store(Function<UpdateReady>(raw_ready),std::memory_order_release);
    const char* stage="hook-queue";const char* reason="download";
    status=MH_QueueEnableHook(download);
    if(status==MH_OK){reason="ready";status=MH_QueueEnableHook(ready);}
    if(status==MH_OK){stage="hook-apply";reason="queued-hooks";status=MH_ApplyQueued();}
    if(status!=MH_OK) {
        const bool removed=RemoveHooks(download,ready);
        if(!removed){attached=true;attached_module=spotify;available=false;}
        return Fail(ERROR_DLL_INIT_FAILED,stage,reason,MH_StatusToString(status));
    }
    attached=true;attached_module=spotify;
    if(!Apply(requested)) {
        const auto error=last_error;
        if(requested) {
            const char* ignored=nullptr;
            SetUpdateUrlRedirect(spotify,false,&ignored,&restore_url);
            if(RemoveHooks(download,ready)) {
                attached=false;attached_module=nullptr;available=false;
            } else available=false;
        }
        last_error=error;return false;
    }
    return true;
}
}

bool Initialize(bool enabled) {
    Lock lock;
    if(attached)return Apply(enabled);
    initialized=true;requested=enabled;available=false;
    blocking.store(false,std::memory_order_release);
    last_error=ERROR_SUCCESS;last_failure={};return true;
}
bool Attach(HMODULE spotify) {
    Lock lock;
    return AttachLocked(spotify,true);
}
bool AttachAfterLoaderReturn(HMODULE spotify) {
    Lock lock;
    return AttachLocked(spotify,false);
}
bool SetBlocked(bool value) {
    Lock lock;return Apply(value);
}
bool Blocked(){return blocking.load(std::memory_order_acquire);}
bool Available(){Lock lock;return available;}
DWORD LastError(){Lock lock;return last_error;}
Failure LastFailure(){Lock lock;return last_failure;}

} // namespace updates
