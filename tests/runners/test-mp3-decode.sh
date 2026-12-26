#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "$0")/../.."
source tests/runners/windows-common.sh
floggfy_mp3_decode_root=$(windows_test_dir "Floggfy-mp3-decode-$(date +%s)-$$")
x86_64-w64-mingw32-g++ "${windows_cxxflags[@]}" tests/windows_mp3_decode_test.cpp \
    native/media/mp3_encoder.cpp native/media/mp3_stream.cpp native/media/compressed_buffer.cpp \
    -lole32 -lmfuuid -o "$floggfy_mp3_decode_root/mp3-decode-test.exe"
cp "${1:-build/mp3-encoder/libmp3lame.dll}" "$floggfy_mp3_decode_root/libmp3lame.dll"
"$floggfy_mp3_decode_root/mp3-decode-test.exe"
