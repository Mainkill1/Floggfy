#pragma once
#include "windows_path.h"
#include <string>
#include <cstdint>
#include <cstddef>
#include "../media/recording_limits.h"
#include "../media/library_layout.h"
#include "../media/mp3_encoder.h"
#include "../ui/playlist_options.h"
namespace history {
inline constexpr unsigned kDefaultMatcherDurationMs=5;
struct Settings {
    bool downloads=true,ogg=true,flac=true,aac=false,podcasts=true,menu=true,music_folder=false;
    bool mp3_enabled=false,mp3_keep_original=false,mp3_separate_directory=false;
    Mp3Conversion mp3_conversion=Mp3Conversion::V0;
    Mp3EncodingSettings mp3_encoder;
    unsigned mp3_timing=1; // 0=post-encode after matching, 1=pre-encode Spotify PCM.
    std::wstring mp3_directory=L"{SaveDir}\\MP3";
    bool read_spotify_disk_cache=true;
    bool fetch_missing_metadata=true;
    bool fetch_missing_artwork=true;
    bool fetch_missing_lyrics=true;
    bool windows_playback_fallback=false;
    bool metadata=true,lyrics=true,update_existing_metadata=true,auto_skip_downloaded=false;
    unsigned metadata_cache_read_mib=256; // Disk read budget per cached metadata lookup.
    int never_pause=-1; // -1 hides/disables the menu item; 0=off, 1=on.
    bool track_number_in_filename=false,convert_numbered_filenames=false;
    MusicLayout music_layout=MusicLayout::Organized;
    std::wstring music_path_template;
    bool dump_streams=false; // Continuous raw input and metadata files; restart-only.
    bool save_unmatched=true; // Save complete unidentified recordings after matcher_max_queue new starts.
    unsigned matcher_max_queue=5,matcher_time_offset_ms=10000,matcher_duration_ms=kDefaultMatcherDurationMs;
    bool debug_hook_diagnostics=false; // Extra bounded activity/stall diagnostics, restart-only.
    bool debug_networking=false; // Master deep-diagnostics hook + separate log; restart-only.
    bool debug_connect=false; // Requires LogLevel=4; observes cached Connect state/local actions.
    bool block_telemetry=false; // Restart-only privacy opt-in; independent of capture/enrichment.
    bool block_event_reports=true,block_playback_reports=true,block_growth_analytics=true,block_sentry=true;
    bool block_crash_reports=true,block_internal_logging=true,block_track_errors=true,block_ai_telemetry=true;
    bool block_queued_telemetry=true;
    bool dump_telemetry=false; // Restart-only opt-in readable blocked-request log.
    bool direct_crash_dumps_to_null=true; // Local Spotify Crashpad dumps, restart-only.
    bool block_updates=true; // Update hooks, URL redirect and persistent folder permissions; independent of capture.
    bool startup_protection=true; // Stop Spotify when a required startup protection fails; INI-only.
    bool marked_when_downloaded=true; // Local saved-date index and playlist column.
    PlaylistMissingTracks playlist_missing_tracks=PlaylistMissingTracks::LocalOnly;
    bool playlist_include_unavailable=false;
    bool network_patch=false; // INI-only startup opt-in; requires a full restart.
    int capture_speed=-1; // -1 hides the menu; 0 and 1 both capture at normal speed.
    int network_kill_switch=0; // -1 hides/disables; 0=off, 1=on.
    bool network_kill_switch_telemetry_lock=true;
    int hook_all_sub_processes=1; // 0=off, 1=launcher only, 2=every load method.
    unsigned max_buffered_mib=kDefaultBufferedMiB,log_level=1,log_max_mib=5,generation=0,capture_epoch=0;
    // Scoped publication revisions exclude pacing and other playback preferences.
    uint64_t artifact_revision=0,destination_revision=0;
    std::wstring root,save_location;
    std::wstring data_root; // Fixed Floggfy runtime folder beside Spotify.exe.
    unsigned floggfy_data_location=0; // 0=Spotify, 1=music, 2=custom template.
    bool floggfy_data_location_invalid=false;
    std::wstring floggfy_log_dir=L"{SpotDir}/Floggfy";
    bool floggfy_log_dir_invalid=false;
};
void InitSettings(HMODULE proxy);
// Read only the strict startup preferences beside the supplied
// module. This does not create files, start persistence, or initialize logs.
bool ReadBlockUpdatesSetting(HMODULE proxy) noexcept;
bool ReadStartupProtectionSetting(HMODULE proxy) noexcept;
bool ReadDirectCrashDumpsToNullSetting(HMODULE proxy) noexcept;
std::size_t ReadLogMaxBytesSetting(HMODULE proxy) noexcept;
bool DirectCrashDumpsToNull();
Settings GetSettings();
bool SetDownloads(bool enabled);
bool SetOgg(bool enabled);
bool SetAAC(bool enabled);
bool SetFlac(bool enabled);
// Profile selection preserves enablement; Off disables while retaining the profile.
bool SetMp3Conversion(Mp3Conversion mode);
bool SetMp3Enabled(bool enabled);
bool SetMp3Timing(unsigned timing);
bool SetMp3KeepOriginal(bool enabled);
bool SetMp3SeparateDirectory(bool enabled);
bool SetMp3Directory(const std::wstring& directory);
bool SetPodcasts(bool enabled);
unsigned EnrichmentEnableRevision();
bool SetReadSpotifyDiskCache(bool enabled);
bool SetFetchMissingMetadata(bool enabled);
bool SetFetchMissingArtwork(bool enabled);
bool SetFetchMissingLyrics(bool enabled);
bool SetWindowsPlaybackFallback(bool enabled);
bool SetLyrics(bool enabled);
bool SetAutoSkipDownloaded(bool enabled);
bool SetNeverPause(bool enabled);
// Caller applies networking enforcement before persisting this preference.
bool SetNetworkKillSwitch(bool enabled);
// Caller applies the update hooks and URL redirect before persisting this preference.
bool SetBlockUpdates(bool enabled);
bool SetMarkedWhenDownloaded(bool enabled);
bool SetPlaylistMissingTracks(PlaylistMissingTracks);
bool SetPlaylistIncludeUnavailable(bool enabled);
// INI-only user preference; changing optional enrichment never resets capture.
bool SetUpdateExistingMetadata(bool enabled);
bool SetSaveLocation(const std::wstring& root);
bool OggEnabled();
bool FlacEnabled();
bool AACEnabled();
// Effective mode; optional encoder absence never changes the persisted preference.
Mp3Conversion Mp3ConversionMode() noexcept;
bool Mp3RealtimeEnabled() noexcept;
bool DownloadsEnabled();
unsigned CaptureEpoch();
unsigned CaptureSpeed();
bool CaptureSpeedAvailable(unsigned speed);
bool SetCaptureSpeed(unsigned speed);
bool CaptureAccelerationAvailable();
void SetCaptureAccelerationAvailable(bool available);
void PickSaveLocation(HWND owner);
void PickMp3Directory(HWND owner);
bool LoggingEnabled();
unsigned LogLevel();
std::size_t LogMaxBytes() noexcept;
bool DebugLoggingEnabled();
bool ConnectLoggingEnabled();
bool NetworkingLoggingEnabled();
bool HookDiagnosticsEnabled();
bool FlushSettings(unsigned timeout_ms);
}
