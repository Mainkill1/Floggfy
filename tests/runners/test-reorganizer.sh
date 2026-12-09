#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "$0")/../.."
source tests/runners/windows-common.sh
floggfy_reorganizer_tests=$(windows_test_dir "Floggfy-reorganizer-$(date +%s)-$$")
mkdir -p build/reorganizer-tests
build_windows_audio_objects build/reorganizer-tests
x86_64-w64-mingw32-gcc -std=c11 -Os -DSQLITE_OMIT_LOAD_EXTENSION -DSQLITE_DQS=0 \
    -c native/vendor/sqlite/sqlite3.c -o build/reorganizer-tests/sqlite.o
x86_64-w64-mingw32-g++ "${windows_cxxflags[@]}" -DFLOGGFY_REORGANIZER_TEST -DFLOGGFY_PUBLICATION_TEST -municode -I native/vendor/libogg/include \
    tests/reorganizer/library_test.cpp native/reorganizer/library.cpp native/reorganizer/links.cpp \
    "${recording_sources[@]}" "${quality_sources[@]}" native/media/library_layout.cpp native/media/existing_quality.cpp \
    native/media/file_publication.cpp native/media/metadata_update_core.cpp build/reorganizer-tests/*.o \
    -lole32 -luuid -lshell32 -o "$floggfy_reorganizer_tests/reorganizer-test.exe"
"$floggfy_reorganizer_tests/reorganizer-test.exe" "$(wslpath -w "$floggfy_reorganizer_tests/Library")"
x86_64-w64-mingw32-g++ "${windows_cxxflags[@]}" -municode \
    tests/reorganizer/links_test.cpp native/reorganizer/links.cpp \
    build/reorganizer-tests/sqlite.o -lole32 -luuid -lshell32 -o "$floggfy_reorganizer_tests/links-test.exe"
for mode in 0 1 2; do
    mkdir -p "$floggfy_reorganizer_tests/mode-$mode"
    cp "$floggfy_reorganizer_tests/links-test.exe" "$floggfy_reorganizer_tests/mode-$mode/test.exe"
    "$floggfy_reorganizer_tests/mode-$mode/test.exe" "$(wslpath -w "$floggfy_reorganizer_tests/mode-$mode/Library")" "$mode"
done
x86_64-w64-mingw32-g++ "${windows_cxxflags[@]}" -municode \
    tests/reorganizer/console_test.cpp native/media/library_layout.cpp \
    -lole32 -luuid -lshell32 -o "$floggfy_reorganizer_tests/console-test.exe"
python3 - "$(wslpath -w "$floggfy_reorganizer_tests/console-test.exe")" \
    "$(wslpath -w "$floggfy_reorganizer_tests")" "$(wslpath -w "$floggfy_reorganizer_tests/console-test.log")" \
    "$floggfy_reorganizer_tests/console-test.log" <<'PYTEST'
import pathlib
import subprocess
import sys
with subprocess.Popen(["/mnt/c/Windows/System32/conhost.exe", "--headless", *sys.argv[1:4]],
                      stdin=subprocess.PIPE, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL) as host:
    try:
        host.wait(timeout=55)
    except subprocess.TimeoutExpired:
        host.terminate()
        raise
result = pathlib.Path(sys.argv[4]).read_text(encoding="utf-8")
print(result, end="")
if not result.startswith("PASS:"):
    raise SystemExit(1)
PYTEST
