#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "$0")/../.."
source tests/runners/windows-common.sh
storage_test_dir=$(windows_test_dir "Floggfy-storage-$(date +%s)-$$")
trap 'rm -rf -- "$storage_test_dir"' EXIT
python3 tools/embed_assets.py
x86_64-w64-mingw32-g++ "${windows_cxxflags[@]}" tests/windows_storage_settings_test.cpp \
 -lole32 -luuid -lshell32 -o "$storage_test_dir/test.exe"
"$storage_test_dir/test.exe"
for scenario in migration invalid; do
 mkdir -p "$storage_test_dir/$scenario"
 cp "$storage_test_dir/test.exe" "$storage_test_dir/$scenario/test.exe"
 "$storage_test_dir/$scenario/test.exe" "$scenario"
done
