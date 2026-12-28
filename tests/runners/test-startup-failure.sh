#!/usr/bin/env bash
# Isolated Windows child processes; no installed Spotify or network access.
set -euo pipefail
cd -- "$(dirname -- "$0")/../.."
source tests/runners/windows-common.sh
floggfy_startup_failure_root=$(windows_test_dir "Floggfy-startup-failure-$(date +%s)-$$")
python3 tools/embed_assets.py
x86_64-w64-mingw32-g++ "${windows_cxxflags[@]}" tests/windows_startup_failure_test.cpp \
    native/tooling/history_settings.cpp -lole32 -luuid -lshell32 \
    -o "$floggfy_startup_failure_root/startup-failure-test.exe"
"$floggfy_startup_failure_root/startup-failure-test.exe"
