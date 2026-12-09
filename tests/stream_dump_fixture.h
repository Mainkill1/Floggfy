#pragma once
#include "../native/media/stream_dump.h"
#include <cassert>

inline std::wstring WaitForStreamDumpSessionFolder() {
    using namespace history::stream_dump;
    const auto deadline=GetTickCount64()+5000;
    while(Enabled()&&GetTickCount64()<deadline) {
        auto folder=SessionFolder();
        if(!folder.empty())return folder;
        Sleep(1);
    }
    assert(false&&"the dump writer must reserve a session directory");
    return {};
}
