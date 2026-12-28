#pragma once
#include "hook_startup_batch.h"
#include "../vendor/minhook/include/MinHook.h"
#include "async_log.h"
#include <cstdio>
namespace hooks {
inline void ReportStartupHookFailure(const char* feature,const char* stage,const char* reason,
                                     MH_STATUS status=MH_UNKNOWN) noexcept {
    const auto error=GetLastError();
    char line[320];std::snprintf(line,sizeof(line),
        "feature=%.40s stage=%.32s reason=%.120s minhook=%.48s",feature,stage,reason,
        status==MH_UNKNOWN?"not-called":MH_StatusToString(status));
    try{history::LogEvent(history::LogKind::Failure,"startup-hook",line);}catch(...){}
    SetLastError(error);
}
template<std::size_t N> bool QueueStartupHooks(QueuedHookSet<N>& targets,MH_STATUS* failure=nullptr) {
    MH_STATUS first=MH_OK;
    const bool queued=targets.Queue([&](void* p){
        const auto status=MH_QueueEnableHook(p);
        if(status!=MH_OK&&first==MH_OK)first=status;
        return status==MH_OK;
    });
    if(failure)*failure=first;
    return queued;
}
template<std::size_t N,class Wait> RollbackStatus RollbackStartupHooks(QueuedHookSet<N>& targets,Wait wait,bool remove_trampolines=true) {
    return targets.Rollback(
        [](void* p){const auto s=MH_QueueDisableHook(p);return s==MH_OK||s==MH_ERROR_NOT_CREATED;},
        [](void* p){const auto s=MH_DisableHook(p);return s==MH_OK||s==MH_ERROR_DISABLED||s==MH_ERROR_NOT_CREATED;},
        wait,
        [remove_trampolines](void* p){if(!remove_trampolines)return false;const auto s=MH_RemoveHook(p);return s==MH_OK||s==MH_ERROR_NOT_CREATED;});
}
} // namespace hooks
