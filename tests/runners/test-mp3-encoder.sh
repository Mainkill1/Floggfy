#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "$0")/../.."
source tests/runners/windows-common.sh
floggfy_mp3_root=$(windows_test_dir "Floggfy-mp3-encoder-$(date +%s)-$$")
mkdir -p "$floggfy_mp3_root/missing" "$floggfy_mp3_root/incompatible"
x86_64-w64-mingw32-g++ "${windows_cxxflags[@]}" tests/windows_mp3_encoder_test.cpp \
 native/media/mp3_encoder.cpp native/media/mp3_stream.cpp native/media/compressed_buffer.cpp \
 -o "$floggfy_mp3_root/encoder-test.exe"
cp "$floggfy_mp3_root/encoder-test.exe" "$floggfy_mp3_root/missing/encoder-test.exe"
cp "$floggfy_mp3_root/encoder-test.exe" "$floggfy_mp3_root/incompatible/encoder-test.exe"
cp /mnt/c/Windows/System32/version.dll "$floggfy_mp3_root/incompatible/libmp3lame.dll"
cp "${1:-build/mp3-encoder/libmp3lame.dll}" "$floggfy_mp3_root/libmp3lame.dll"
"$floggfy_mp3_root/missing/encoder-test.exe" --missing
"$floggfy_mp3_root/incompatible/encoder-test.exe" --missing
"$floggfy_mp3_root/encoder-test.exe"
