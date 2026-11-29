# Update Hook Blocker Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Replace the deletable Update-folder ACL with default-on, fail-closed update function hooks and add audited Spotify 1.3.11 audio discovery.

**Architecture:** A pure PE discoverer resolves two update-specific functions from unique string xrefs and `.pdata`. A Windows controller installs permanent MinHook detours, toggles their atomic blocking state, and reversibly replaces the mapped update URL; startup terminates silently when requested protection is unavailable.

**Tech Stack:** C++20, Win32 PE APIs, MinHook, shell/Python compatibility runners

**Spec:** `docs/superpowers/specs/2026-11-28-update-hook-blocker-design.md`

## Global Constraints

- `BlockUpdates` defaults to enabled only when the setting is absent; explicit `0` remains off.
- Never modify `Spotify.dll` on disk.
- Never hook the generic `"spawn"` owner.
- Reject missing, malformed, duplicate, or cross-family-ambiguous hook targets.
- Retained Spotify 1.3.10 and 1.3.11 must both discover update, capture, and decoded-PCM targets.
- Enabled startup failure terminates Spotify without an explanatory dialog.

## Review Focus

- A DLL containing two references to either update string must be rejected as ambiguous.
- A target string outside initialized non-executable data must not qualify.
- Disabling after enabling must restore the original URL and call both original functions.
- Explicit `BlockUpdates=0` must survive settings load and restart despite the new default.
- Any mixture of legacy/current audio anchors that resolves different functions must be rejected.

---

### Task 1: Update Function Discovery

**Files:**
- Create: `native/tooling/spotify_update_discovery.h`
- Create: `native/tooling/spotify_update_discovery.cpp`
- Create: `tests/spotify_update_discovery_test.cpp`
- Modify: `tests/windows_decoded_output_discovery_test.cpp`
- Modify: `tests/runners/test-client-compatibility.sh`

**Interfaces:**
- Produces: `updates::DiscoverTargets(const uint8_t*, size_t, Targets&) -> DiscoveryResult`, where `Targets` contains download and ready RVAs.

- [ ] **Step 1: Write synthetic discovery tests** for retained layouts, missing strings, executable strings, duplicate xrefs, malformed `.pdata`, and ambiguity.
- [ ] **Step 2: Run the focused test and verify it fails** because the discovery API is absent.
- [ ] **Step 3: Implement string-xref and `.pdata` discovery** with unique-match and function-size validation.
- [ ] **Step 4: Run the focused test and verify it passes.**
- [ ] **Step 5: Extend the retained-client probe** to print and require both update targets.
- [ ] **Step 6: Run the old/current DLL matrix and commit.**

### Task 2: Reversible Mapped URL Protection

**Files:**
- Modify: `native/tooling/update_url_patch.h`
- Modify: `tests/windows_update_url_patch_test.cpp`

**Interfaces:**
- Produces: `updates::SetUpdateUrlRedirect(HMODULE, bool, const char**) -> bool` and `updates::UpdateUrlRedirected(const char*) -> bool`.

- [ ] **Step 1: Add tests** for enable, idempotent enable, disable, idempotent disable, and rejection of missing/duplicate strings.
- [ ] **Step 2: Run the focused Windows test and verify disable fails** with the current one-way API.
- [ ] **Step 3: Implement reversible same-length mapped-image replacement** while preserving unique-match and memory-protection checks.
- [ ] **Step 4: Run the focused test and verify it passes, then commit.**

### Task 3: Function-Hook Update Controller

**Files:**
- Replace: `native/tooling/update_blocker.cpp`
- Modify: `native/tooling/update_blocker.h`
- Replace: `tests/windows_update_blocker_test.cpp`
- Modify: `native/version_proxy.cpp`
- Modify: `build-native.sh`

**Interfaces:**
- Consumes: `updates::DiscoverTargets` and reversible URL protection.
- Produces: existing `Initialize`, `SetBlocked`, `Blocked`, `Available`, and `LastError`, plus `Attach(HMODULE) -> bool`.

- [ ] **Step 1: Replace ACL tests with controller tests** proving original call-through while off, suppression while on, reversible toggling, attachment idempotence, and enabled attachment failure.
- [ ] **Step 2: Run the focused Windows test and verify it fails** against the ACL implementation.
- [ ] **Step 3: Implement the two permanent MinHook detours and atomic state controller.**
- [ ] **Step 4: Wire earliest-module attachment into startup** and silently terminate on requested attach/verification failure.
- [ ] **Step 5: Run update blocker, URL, startup, and menu tests and verify they pass, then commit.**

### Task 4: Default-On Setting and User-Facing Contract

**Files:**
- Modify: `native/tooling/history_settings.h`
- Modify: `native/tooling/history_settings.cpp`
- Modify: `tests/windows_settings_sections_test.cpp`
- Modify: `README.md`
- Modify: `docs/wiki/implementation-walkthrough.md`

**Interfaces:**
- Produces: default-on setting with explicit opt-out and documentation matching hook behavior.

- [ ] **Step 1: Change settings tests** to require default-on and explicit `0` preservation.
- [ ] **Step 2: Run the focused settings test and verify it fails** with the existing default.
- [ ] **Step 3: Change the default and parser fallback, then update documentation and diagnostics.**
- [ ] **Step 4: Run settings and menu tests and verify they pass, then commit.**

### Task 5: Spotify 1.3.11 Audio Signatures

**Files:**
- Modify: `native/tooling/spotify_hook_discovery.cpp`
- Modify: `tests/spotify_hook_discovery_test.cpp`
- Modify: `tests/windows_decoded_output_discovery_test.cpp`

**Interfaces:**
- Produces: legacy/current alternative discovery for six base capture targets and decoded dispatcher/caller.

- [ ] **Step 1: Add current-family and cross-family ambiguity tests.**
- [ ] **Step 2: Run the focused test and verify current discovery fails.**
- [ ] **Step 3: Implement audited alternative families** while scanning every family and rejecting different RVAs.
- [ ] **Step 4: Run focused tests and both retained DLL probes, requiring capture and decoded targets, then commit.**

### Task 6: Full Verification and Live Installation

**Files:**
- Modify only if verification exposes a scoped defect.

**Interfaces:**
- Consumes all preceding tasks.
- Produces a tested branch and installed candidate.

- [ ] **Step 1: Run native build, native tests, update tests, Python tests, retained-client matrix, and `git diff --check`.**
- [ ] **Step 2: Install the exact verified DLL on the WSL host without removing its backup.**
- [ ] **Step 3: Start Spotify and verify silent successful load, both update hooks active, URL redirected, and decoded PCM observed.**
- [ ] **Step 4: Review the final diff, commit any scoped correction, rerun the full verification, and update the existing PR.**
