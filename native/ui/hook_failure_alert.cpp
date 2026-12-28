#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <memory>
#include "hook_failure_alert.h"
#include "../tooling/startup_failure.h"
#include "../../build/version_info.h"
namespace hooks::compatibility {
namespace {
DWORD WINAPI Show(void* value) {
    const std::unique_ptr<std::wstring> text(static_cast<std::wstring*>(value));
    MessageBoxW(nullptr,text->c_str(),L"Floggfy compatibility warning",MB_OK|MB_ICONWARNING|MB_SETFOREGROUND);
    return 0;
}
}
void PollHookFailures(const Snapshot& snapshot,std::uint64_t now) {
    if(startup::AlertLaunched())return;
    static AlertPolicy policy;
    if(!policy.Ready(snapshot,now))return;
    try {
        auto text=std::make_unique<std::wstring>(Report(snapshot,FLOGGFY_VERSION_W));
        const auto thread=CreateThread(nullptr,0,Show,text.get(),0,nullptr);
        if(thread){text.release();CloseHandle(thread);policy.MarkShown();}
    }catch(...) {/* A failed notification must never stop startup or hook retries. */}
}
}
