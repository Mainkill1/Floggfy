# Update Hook Blocker Design

## Intent

Prevent Spotify self-updates without depending on the `%LOCALAPPDATA%\Spotify\Update` directory. Spotify may delete that directory when its ACL is unusable, so filesystem denial is not a reliable blocker. Update blocking becomes the default while remaining user-toggleable.

## Goals

- Default `BlockUpdates` to enabled when the setting is absent; preserve an explicit `BlockUpdates=0`.
- Redirect the unique desktop-update URL in mapped `Spotify.dll` memory without changing the signed DLL on disk.
- Hook the update-download and update-ready functions and suppress them while blocking is enabled.
- Discover both functions from unique update-specific string references, resolve their starts through x64 `.pdata`, and reject missing or ambiguous layouts.
- Support the retained Spotify 1.3.10 and 1.3.11 clients.
- If blocking is requested but protection cannot be installed and verified, terminate Spotify without displaying an explanatory dialog.
- Add the audited Spotify 1.3.11 capture and decoded-PCM signature family while retaining the older family.

## Non-goals

The ACL decision below is superseded by the December 6 update: folder protection
now complements the hooks. It denies current-user read/write/delete on Update
and guards deletion through its parent. Opt-out removes only managed rules using
ownership recovery state under Floggfy beside Spotify.

- Do not hook the large generic function containing the string `"spawn"`; it is not proven to be updater-only.
- Do not retain the Update-folder ACL or sentinel mechanism as a fallback.
- Do not claim compatibility with untested future Spotify builds.
- Do not make current-client AAC ownership a release requirement; base Ogg/FLAC capture and decoded PCM are the compatibility gate.

## Constraints

- Use the existing MinHook lifecycle and Windows x64 calling convention.
- Both audited update targets return no consumed value at their known call sites. Detours use the observed argument registers, call through while disabled, and return without calling through while enabled.
- The URL replacement must be reversible so disabling the menu setting actually restores update behavior in the running process.
- Hook discovery must fail closed and must never choose the first of multiple qualifying targets.
- Launcher mode installs protection before releasing Spotify's entry thread. Adjacent `version.dll` mode installs on the earliest Spotify-module observation and terminates the process if validation fails.

## Approaches

1. **Selected: two internal update hooks plus reversible URL redirection.** This blocks the check-to-download path and the ready-to-apply path while keeping every target update-specific.
2. **OS process-creation hook plus URL redirection.** More independent of Spotify internals, but it cannot prove coverage of an in-process apply path.
3. **Three internal hooks including the `"spawn"` owner.** Rejected because the third owner is a generic command-processing function and could break unrelated startup behavior.

## Design

`spotify_update_discovery` locates each NUL-terminated update log string in non-executable initialized data, finds the unique RIP-relative LEA reference in executable code, and resolves the containing runtime function from `.pdata`. It validates audited function-size bounds and returns both targets only when the complete layout is unique.

`update_blocker` owns the two MinHook trampolines, the reversible mapped URL state, and an atomic enabled flag. It installs the hooks once after `Spotify.dll` appears. Enabling first establishes and verifies every layer, then publishes the enabled flag. Disabling first permits the detours to call through, restores the original URL, and reports the observed state. A failed enabled startup writes only a diagnostic log and terminates the process; it does not show a message box.

The existing folder ACL implementation and its integration tests are removed. Settings, menu state, README text, and diagnostics describe function hooks and the URL redirect instead.

Audio discovery keeps independently audited legacy and current signature families. Every family is scanned, different qualifying RVAs are ambiguous, and the retained-client test requires both capture and decoded-output discovery.

## Validation

- Synthetic malformed, missing, duplicate, and cross-family ambiguity tests.
- Reversible URL replacement test against a mapped fixture DLL.
- MinHook pass-through/blocking state test using test functions with observed calls.
- Settings tests for default-on and explicit opt-out.
- Windows compatibility probes against retained Spotify 1.3.10 and 1.3.11 DLLs, requiring update targets, base capture targets, and decoded PCM.
- Live startup with blocking enabled, confirmation that the URL remains redirected, both hooks are active, Spotify loads, and decoded PCM callbacks still occur.
