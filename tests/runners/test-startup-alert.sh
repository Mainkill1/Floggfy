#!/usr/bin/env bash
# Isolated child processes and real alert IPC; no live application or user dialogs.
set -euo pipefail
cd -- "$(dirname -- "$0")/../.."
source tests/runners/windows-common.sh
floggfy_alert_root=$(windows_test_dir "Floggfy-startup-alert-$(date +%s)-$$")
for variant in normal isolated; do
    floggfy_alert_flags=()
    if [[ $variant == isolated ]]; then floggfy_alert_flags+=(-DFLOGGFY_TEST_KNOWN_FOLDER=1); fi
    x86_64-w64-mingw32-g++ "${windows_cxxflags[@]}" "${floggfy_alert_flags[@]}" \
        tests/windows_startup_alert_test.cpp native/tooling/history_settings.cpp \
        -lole32 -luuid -lshell32 -o "$floggfy_alert_root/$variant.exe"
    "$floggfy_alert_root/$variant.exe"
done
