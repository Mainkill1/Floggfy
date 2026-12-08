#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "$0")"
source tests/runners/windows-common.sh
mkdir -p build/reorganizer
python3 tools/embed_assets.py
x86_64-w64-mingw32-windres -I . native/floggfy_reorganizer.rc -O coff -o build/reorganizer/resources.o
build_windows_audio_objects build/reorganizer
x86_64-w64-mingw32-gcc -std=c11 -Os -DSQLITE_OMIT_LOAD_EXTENSION -DSQLITE_DQS=0 \
    -DSQLITE_UNTESTABLE -DSQLITE_OMIT_JSON -DSQLITE_OMIT_SHARED_CACHE \
    -c native/vendor/sqlite/sqlite3.c -o build/reorganizer/sqlite.o
x86_64-w64-mingw32-g++ "${windows_cxxflags[@]}" -Os -municode \
    -ffunction-sections -fdata-sections -Wl,--gc-sections,--no-insert-timestamp,--dynamicbase,--nxcompat \
    -I native/vendor/libogg/include native/floggfy_reorganizer.cpp \
    native/tooling/library_reorganizer.cpp native/tooling/reorganizer_links.cpp \
    native/tooling/reorganizer_console.cpp \
    native/media/library_layout.cpp \
    "${recording_sources[@]}" "${quality_sources[@]}" native/media/existing_quality.cpp \
    native/media/file_publication.cpp native/media/metadata_update_core.cpp \
    build/reorganizer/*.o -lole32 -luuid -lshell32 -o build/Floggfy-Reorganizer.exe
SOURCE_DATE_EPOCH=1 x86_64-w64-mingw32-strip --strip-unneeded build/Floggfy-Reorganizer.exe
