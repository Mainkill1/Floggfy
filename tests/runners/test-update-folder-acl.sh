#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."
source tests/runners/windows-common.sh
floggfy_acl_test_dir=$(windows_test_dir "Floggfy-update-folder-acl-test-$(date +%s)-$$")
x86_64-w64-mingw32-g++ "${windows_cxxflags[@]}" -municode \
    tests/windows_known_folder_isolation_test.cpp tests/isolated_known_folder.cpp \
    -lshell32 -lole32 -luuid -o "$floggfy_acl_test_dir/known-folder-isolation.exe"
"$floggfy_acl_test_dir/known-folder-isolation.exe"
x86_64-w64-mingw32-g++ "${windows_cxxflags[@]}" -municode \
    tests/windows_update_folder_acl_test.cpp native/tooling/update_folder_acl.cpp \
    native/tooling/legacy_update_acl.cpp -ladvapi32 -lshell32 -lole32 -luuid \
    -o "$floggfy_acl_test_dir/test.exe"
"$floggfy_acl_test_dir/test.exe"
