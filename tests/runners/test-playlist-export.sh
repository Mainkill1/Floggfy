#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "$0")/../.."
source tests/runners/windows-common.sh
floggfy_playlist_root=$(windows_test_dir "Floggfy-playlist-export-$(date +%s)-$$")
node --test tests/playlist_export_test.js
x86_64-w64-mingw32-gcc -std=c11 -Os -DSQLITE_OMIT_LOAD_EXTENSION -DSQLITE_DQS=0 \
 -DSQLITE_UNTESTABLE -DSQLITE_OMIT_JSON -DSQLITE_OMIT_SHARED_CACHE -c native/vendor/sqlite/sqlite3.c -o "$floggfy_playlist_root/sqlite3.o"
x86_64-w64-mingw32-g++ "${windows_cxxflags[@]}" -municode -ffunction-sections -fdata-sections \
 tests/windows_playlist_export_test.cpp native/ui/playlist_store.cpp native/ui/playlist_export_protocol.cpp native/media/library_layout.cpp \
 native/media/marked_recording.cpp native/media/marked_recording_windows.cpp \
 "$floggfy_playlist_root/sqlite3.o" -Wl,--gc-sections,--wrap=sqlite3_step -lole32 -o "$floggfy_playlist_root/export-test.exe"
"$floggfy_playlist_root/export-test.exe" "$(wslpath -w "$floggfy_playlist_root/Media")"
