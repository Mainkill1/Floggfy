#pragma once
#include <windows.h>
#include <cstdint>
#include "../tooling/startup_failure.h"
namespace privacy {
struct CrashStatus {
 bool requested=false;
 bool hook_active=false;
 std::uint64_t sanitized_launches=0;
 std::uint64_t launches_without_url=0;
 std::uint64_t rewrite_failures=0;
 std::uint64_t unmatched_launches=0;
 bool child_loading=false;
 std::uint64_t children_loaded=0;
 std::uint64_t child_failures=0;
 std::uint64_t unsupported_debug_launches=0;
 std::uint64_t local_dumps_blocked=0;
};
// Restart-only. Queue startup launch hooks for the child loader and Crashpad.
// The caller owns ApplyQueued.
bool PrepareCrash(bool enabled,HMODULE floggfy_module=nullptr,int child_mode=-1,bool block_local_dumps=false) noexcept;
void FinalizeCrash(bool applied) noexcept;
CrashStatus GetCrashStatus() noexcept;
startup::Failure StartupFailure() noexcept;
}
