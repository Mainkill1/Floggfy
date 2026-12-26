# Windows fixture setup; runners first change to the repository root.
source tools/windows-build.sh

windows_test_dir() {
    local windows_temp temp_path
    windows_temp=$(cmd.exe /c echo %TEMP% 2>/dev/null | tr -d '\r') || return
    temp_path=$(wslpath -u "$windows_temp") || return
    mkdir -p "$temp_path/$1" && printf '%s\n' "$temp_path/$1"
}

# The directory lookup fixture supplies its own existing_quality.cpp and song_destination.cpp.
capture_sources=(
    native/media/mp3_encoder.cpp
    native/media/media_transcode.cpp
    "${recording_sources[@]}" "${quality_sources[@]}" native/media/playback_quality_windows.cpp
    native/media/media_session.cpp native/media/library_layout.cpp native/media/file_publication.cpp
    native/media/metadata_update_core.cpp native/media/metadata_update_windows.cpp native/ui/recent_downloads.cpp
    native/tooling/spotify_hook_discovery.cpp native/media/playback_identity_bridge.cpp native/media/auto_skip.cpp
    native/media/decoder_ownership.cpp native/tooling/async_log.cpp
)
