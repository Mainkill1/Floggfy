#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "$0")/../.."
source tests/runners/windows-common.sh
floggfy_transcode_root=$(windows_test_dir "Floggfy-media-transcode-$(date +%s)-$$")
floggfy_transcode_objects=build/media-transcode-tests
mkdir -p "$floggfy_transcode_objects"
x86_64-w64-mingw32-gcc -std=c11 -O2 -Wall -Wextra -c native/media/flac_decode_dr.c -o "$floggfy_transcode_objects/flac-decode.o"
x86_64-w64-mingw32-gcc -std=c11 -O2 -c native/media/vorbis_headers_stb.c -o "$floggfy_transcode_objects/vorbis.o"
x86_64-w64-mingw32-gcc -std=c11 -O2 -I native/vendor/libogg/include -c native/vendor/libogg/src/framing.c -o "$floggfy_transcode_objects/ogg.o"
x86_64-w64-mingw32-g++ "${windows_cxxflags[@]}" -I native/vendor/libogg/include \
    tests/windows_media_transcode_test.cpp native/media/media_transcode.cpp native/media/mp3_encoder.cpp \
    native/media/mp3_stream.cpp native/media/compressed_buffer.cpp native/media/vorbis_headers.cpp \
    "$floggfy_transcode_objects"/*.o -o "$floggfy_transcode_root/test.exe"
cp "${1:-build/lame/libmp3lame.dll}" "$floggfy_transcode_root/libmp3lame.dll"
"$floggfy_transcode_root/test.exe"
"$floggfy_transcode_root/test.exe" --benchmark
