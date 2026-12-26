#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "$0")/../.."
source tests/runners/windows-common.sh
floggfy_mp3_settings_root=$(windows_test_dir "Floggfy-mp3-settings-$(date +%s)-$$")
mkdir -p build/mp3-settings "$floggfy_mp3_settings_root/settings" "$floggfy_mp3_settings_root/menu"
python3 tools/embed_assets.py
x86_64-w64-mingw32-g++ "${windows_cxxflags[@]}" tests/windows_mp3_settings_test.cpp \
    -lole32 -luuid -lshell32 -o "$floggfy_mp3_settings_root/settings/mp3-settings-test.exe"
"$floggfy_mp3_settings_root/settings/mp3-settings-test.exe"
x86_64-w64-mingw32-g++ "${windows_cxxflags[@]}" tests/windows_mp3_output_test.cpp \
    -o "$floggfy_mp3_settings_root/settings/mp3-output-test.exe"
"$floggfy_mp3_settings_root/settings/mp3-output-test.exe"
python3 tests/create_quality_fixtures.py "$floggfy_mp3_settings_root/menu"
build_windows_minhook build/mp3-settings
x86_64-w64-mingw32-gcc -std=c11 -O2 -I native/vendor/libogg/include \
    -c native/vendor/libogg/src/framing.c -o build/mp3-settings/ogg.o
x86_64-w64-mingw32-g++ "${windows_cxxflags[@]}" tests/marked_catalog_stub.cpp \
    -I native/vendor/libogg/include tests/windows_menu_quality_test.cpp native/media/library_layout.cpp \
    "${quality_sources[@]}" build/mp3-settings/ogg.o native/tooling/history_settings.cpp \
    native/tooling/async_log.cpp build/mp3-settings/minhook-*.o \
    -lole32 -luuid -lshell32 -o "$floggfy_mp3_settings_root/menu/mp3-menu-test.exe"
"$floggfy_mp3_settings_root/menu/mp3-menu-test.exe" --never-pause-hidden
"$floggfy_mp3_settings_root/menu/mp3-menu-test.exe"
