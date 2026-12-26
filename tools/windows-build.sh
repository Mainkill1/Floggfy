# Shared MinGW build inputs; source after changing to the repository root.
build_windows_minhook() {
    local object_dir=$1 source
    for source in buffer hook trampoline hde/hde64; do
        x86_64-w64-mingw32-gcc -std=c11 -O2 -Wall -Wextra -c \
            "native/vendor/minhook/src/$source.c" -o "$object_dir/minhook-${source//\//-}.o"
    done
}

build_windows_audio_objects() {
    local object_dir=$1
    shift
    x86_64-w64-mingw32-gcc -std=c11 -O2 "$@" -c native/vendor/minimp4/minimp4.c -o "$object_dir/minimp4.o"
    x86_64-w64-mingw32-gcc -std=c11 -O2 "$@" -c native/media/vorbis_headers_stb.c -o "$object_dir/vorbis.o"
    x86_64-w64-mingw32-gcc -std=c11 -O2 "$@" -c native/media/flac_decode_dr.c -o "$object_dir/flac-decode.o"
    x86_64-w64-mingw32-gcc -std=c11 -O2 -I native/vendor/libogg/include -c native/vendor/libogg/src/framing.c -o "$object_dir/ogg.o"
}

windows_cxxflags=(-std=c++17 -O2 -Wall -Wextra -Werror -static-libgcc -static-libstdc++)

quality_sources=(
    native/media/playback_quality.cpp native/media/flac_history_core.cpp native/media/compressed_buffer.cpp
    native/media/image_info.cpp native/media/ogg_tags.cpp native/media/ogg_history_core.cpp
)
recording_sources=(
    native/media/recording_file.cpp native/media/aac_container.cpp native/media/spac_stream.cpp
    native/media/mp3_stream.cpp native/media/vorbis_headers.cpp
)
