# Spotify DLL Pre-hook Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Attach update protection synchronously at the `Spotify.dll` load boundary in main and managed helper processes.

**Architecture:** A new loader-gate component patches only the host executable's `LoadLibrary` imports before entry. Its wrappers wait for strict update-policy configuration, attach the existing update blocker before returning a `Spotify.dll` handle, and fail closed only when blocking is required.

**Tech Stack:** C++17, Win32 PE/IAT APIs, MinHook through the existing update blocker, MinGW Windows integration tests.

**Spec:** `docs/superpowers/specs/2026-11-29-spotify-dll-prehook-design.md`

## Global Constraints

- `BlockUpdates` defaults to enabled and strict invalid values use that default.
- No on-disk `Spotify.dll` modification.
- Managed helper processes receive the same protection policy.
- Chromium-owned caller-suspended children remain unchanged.
- No GitHub mutation until the user explicitly authorizes it.

## Review Focus

- A target module loaded before policy configuration must wait without deadlocking.
- A non-Spotify DLL must return through its exact original import without invoking update attachment.
- Multiple import variants and repeated `Spotify.dll` loads must be idempotent.
- Enabled attachment failure must terminate before caller code resumes; disabled failure must pass through.
- Helper readiness must not start the main settings writer or logger.

---

### Task 1: Reproduce the pre-attachment startup race

**Files:**
- Create: `tests/windows_update_preload_host.cpp`
- Create: `tests/windows_update_preload_test.cpp`
- Modify: `tests/runners/test-native-windows.sh`

**Interfaces:**
- Consumes: existing update fixture DLL and proxy build.
- Produces: a Windows integration test whose host loads `Spotify.dll` at its first application instruction and records whether protection was active before the loader call returned.

- [ ] Write main, helper, opt-out, and enabled-failure assertions against real child processes and fixture exports.
- [ ] Run the focused Windows test and verify it fails because no pre-hook exists.
- [ ] Keep the fixture literal expectations independent of production discovery helpers.

### Task 2: Add the executable loader gate

**Files:**
- Create: `native/tooling/spotify_dll_preload.h`
- Create: `native/tooling/spotify_dll_preload.cpp`
- Modify: `native/version_proxy.cpp`
- Modify: `tests/windows_update_preload_test.cpp`

**Interfaces:**
- Produces: `bool updates::InstallSpotifyDllPreload(HMODULE owner) noexcept`, `void updates::ConfigureSpotifyDllPreload(bool required) noexcept`, and observable readiness/failure behavior used by startup.
- Consumes: `updates::Initialize(bool)`, `updates::Attach(HMODULE)`, `hooks::FindImportSlots`, and the existing import-slot writer pattern.

- [ ] Install wrappers for normal/delay imports of `LoadLibraryW`, `LoadLibraryExW`, and `LoadLibraryExA`, with rollback on partial installation.
- [ ] Gate only returned modules whose basename is exactly `Spotify.dll`.
- [ ] Wait for configuration outside loader lock, attach synchronously, and terminate on required failure.
- [ ] Run the focused test and verify main-process ordering, idempotence, opt-out, and fail-close pass.

### Task 3: Configure helpers and repair readiness semantics

**Files:**
- Modify: `native/tooling/history_settings.h`
- Modify: `native/tooling/history_settings.cpp`
- Modify: `native/version_proxy.cpp`
- Modify: `tests/windows_settings_sections_test.cpp`
- Modify: `tests/windows_startup_host.cpp`
- Modify: `tests/windows_startup_test.cpp`

**Interfaces:**
- Produces: `bool history::ReadBlockUpdatesSetting(HMODULE proxy) noexcept`, a read-only strict preference lookup with default-on behavior.
- Consumes: the loader-gate configuration API from Task 2.

- [ ] Add failing strict-setting tests for missing, valid, duplicate, malformed, and wrong-section values.
- [ ] Implement the read-only settings lookup without starting persistence or logging.
- [ ] Configure the pre-hook in both main and helper workers and signal readiness after gate configuration rather than after `Spotify.dll` attachment.
- [ ] Extend child startup coverage to prove a helper's immediate `Spotify.dll` load is protected.
- [ ] Run focused settings, update preload, and startup/child suites.

### Task 4: Regression and real-client verification

**Files:**
- Modify only if a test exposes a defect in the preceding tasks.

**Interfaces:**
- Consumes: completed loader gate and existing retained Spotify clients.
- Produces: local verification evidence; no GitHub changes.

- [ ] Run native, complete Windows, update-discovery, URL-patch, blocker, startup, and child-process suites.
- [ ] Run discovery against retained old and current `Spotify.dll` images.
- [ ] Install the local build on the test host, confirm the pre-hook is armed before `Spotify.dll` appears, and confirm the disk DLL hash remains unchanged.
- [ ] Force a local discovery failure and verify fail-close occurs before the client proceeds.
- [ ] Review the final diff and report evidence without pushing or editing the PR.

