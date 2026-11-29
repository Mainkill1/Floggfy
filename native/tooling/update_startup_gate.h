#pragma once

#include <windows.h>

namespace updates {
enum class StartupAction { Wait,Ready,Terminate };

inline bool AttachmentFailureRetryable(DWORD error) noexcept {
    switch(error) {
    case ERROR_RETRY:
    case ERROR_NOT_READY:
    case ERROR_NOT_ENOUGH_MEMORY:
    case ERROR_ACCESS_DENIED:
    case ERROR_DLL_INIT_FAILED:
    case ERROR_INVALID_FUNCTION:
        return true;
    default:
        return false;
    }
}

class StartupGate {
public:
    explicit StartupGate(bool required) noexcept : required_(required) {}

    StartupAction Observe(bool module_seen,bool attached,DWORD error,
                          ULONGLONG now) noexcept {
        if(done_)return StartupAction::Wait;
        if(!required_||attached) {
            done_=true;return StartupAction::Ready;
        }
        if(!module_seen)return StartupAction::Wait;
        if(!seen_) {seen_=true;first_seen_=now;}
        if(!AttachmentFailureRetryable(error)||now-first_seen_>=2000) {
            done_=true;return StartupAction::Terminate;
        }
        return StartupAction::Wait;
    }

private:
    bool required_=false,seen_=false,done_=false;
    ULONGLONG first_seen_=0;
};
}
