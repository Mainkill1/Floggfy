#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "$0")/../.."
source tests/runners/windows-common.sh
floggfy_alert_root=$(windows_test_dir "Floggfy-hook-alert-$(date +%s)-$$")
x86_64-w64-mingw32-g++ "${windows_cxxflags[@]}" tests/windows_hook_failure_alert_test.cpp native/tooling/spotify_hook_discovery.cpp -o "$floggfy_alert_root/alert-test.exe"
"$floggfy_alert_root/alert-test.exe"
"$floggfy_alert_root/alert-test.exe" --bad-search
"$floggfy_alert_root/alert-test.exe" --startup-alerted
if [[ ${1:-} == --show-bad-search ]]; then
    "$floggfy_alert_root/alert-test.exe" --show-bad-search
fi
