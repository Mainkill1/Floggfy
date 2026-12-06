#pragma once
#include "../tooling/hook_compatibility.h"
namespace hooks::compatibility {
// Main Spotify startup monitor only. Never called inside hooks or DllMain.
void PollHookFailures(const Snapshot&,std::uint64_t now);
}
