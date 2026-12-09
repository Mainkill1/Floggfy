#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "$0")/../.."
source tests/runners/windows-common.sh
runtime_test_dir=$(windows_test_dir "Floggfy-runtime-paths-$(date +%s)-$$")
trap 'rm -rf -- "$runtime_test_dir"' EXIT
python3 tools/embed_assets.py
x86_64-w64-mingw32-g++ "${windows_cxxflags[@]}" \
 tests/windows_runtime_paths_test.cpp native/tooling/history_settings.cpp native/tooling/legacy_diagnostics.cpp native/tooling/async_log.cpp \
 -lole32 -luuid -lshell32 -o "$runtime_test_dir/test.exe"
"$runtime_test_dir/test.exe"
mkdir -p "$runtime_test_dir/custom"
cp "$runtime_test_dir/test.exe" "$runtime_test_dir/custom/test.exe"
"$runtime_test_dir/custom/test.exe" custom
