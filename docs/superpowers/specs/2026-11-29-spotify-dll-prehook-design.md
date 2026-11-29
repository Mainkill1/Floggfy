# Spotify DLL Pre-hook Design

## Intent

Remove the unprotected startup interval between `version.dll` loading and the update blocker attaching to `Spotify.dll`. The update blocker is default-on and must cover the main Spotify process and every helper process into which Floggfy is loaded.

## Goals

- Arm a loader pre-hook before Spotify application code reaches its entry point.
- When a loader call returns `Spotify.dll`, attach the existing URL redirect and update-function detours before returning control to Spotify.
- Hold an early `Spotify.dll` load until the strict `BlockUpdates` preference is known.
- Fail closed when blocking is enabled and synchronous attachment fails.
- Apply the same policy in recursively managed Spotify helper processes.
- Signal launcher readiness once the pre-hook and preference are ready; do not wait for `Spotify.dll` while the application entry point is suspended.

## Non-goals

- Do not scan vtables or add more update-function signatures.
- Do not patch `Spotify.dll` on disk.
- Do not intercept arbitrary DLLs or change Chromium-owned suspended-process behavior.
- Do not publish or modify GitHub until explicitly authorized.

## Approach

Add a focused loader-gate component that patches the host executable's normal and delay IAT slots for `LoadLibraryW`, `LoadLibraryExW`, and `LoadLibraryExA`. Each wrapper calls the exact saved import, ignores unrelated modules, and synchronously invokes the existing `updates::Attach` when the returned module basename is `Spotify.dll`. The gate is installed from `DllMain` before the host entry point, but all settings I/O and update-hook work run outside loader lock.

The startup worker reads the strict `BlockUpdates` setting and configures the gate. If a `Spotify.dll` load reaches the wrapper first, it waits for that configuration. With blocking enabled, attachment failure terminates the process before the wrapper returns. With blocking disabled, failure remains pass-through. Launcher readiness means the loader gate is armed and configured, not that `Spotify.dll` is already present.

Helpers follow the same path. Their worker performs a read-only strict settings snapshot rather than starting the settings writer or logger, configures the gate, and then signals readiness. Because update hooks are process-local, enabled update blocking forces child injection for ordinary Spotify helper launches even when the optional general helper setting is launcher-only or off. Chromium-owned `CREATE_SUSPENDED` launches remain untouched.

## Validation

- A synthetic host loads a fixture named `Spotify.dll` immediately at entry and calls an update export immediately after `LoadLibrary` returns.
- The current code must fail the ordering assertion before implementation.
- Main and helper-mode hosts must observe the blocker active before the load call returns.
- Missing or malformed update targets must terminate only when blocking is enabled.
- Opt-out must remain pass-through.
- Existing update discovery, URL redirect, startup, and child-process suites must remain green.

