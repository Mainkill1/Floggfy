## -- All Settings --


Floggfy is configured through Spotify's **To Disk** menu and the
`SpotifyHistory.ini` configuration file located beside `Spotify.exe`.

- The configuration file is created automatically if missing.
- Menu changes apply immediately unless otherwise noted and are saved to the INI.
- Manual INI changes require a full Spotify restart.
- Keep your INI when upgrading. Supported legacy settings migrate automatically.
- Settings marked **INI only** are not exposed in the Spotify menu.

Unless otherwise specified, `0` disables a setting and `1` enables it.

### [To Disk] — Recording and Library Settings

| Setting | Default | Accepted Values | Description | Menu |
|---|---|---|---|---|
| `Downloads` | `1` | 0, 1 | Enables recording and saving completed playback. | Downloads |
| `Menu` | `1` | 0, 1 | Enables the To Disk menu. Disabling it does not disable configured recording. | INI only |
| `Save Location` | Blank | Absolute path | Sets the recording library. Blank uses the Windows Music folder under `Spotify`. Environment variables are supported. | Misc |
| `MusicLayout` | `0` | 0–4 | Controls music folder organization and filenames. | INI only |
| `MusicPathTemplate` | See below | Quoted template | Defines custom music paths when `MusicLayout=4`. | INI only |
| `Ogg` | `1` | 0, 1 | Allows native Ogg Vorbis recordings. | Allowed Formats |
| `Flac` | `1` | 0, 1 | Allows native lossless FLAC recordings. Requires lossless playback in Spotify. | Allowed Formats |
| `Aac` | `0` | 0, 1 | Allows native AAC recordings saved in M4A containers. | Allowed Formats |
| `Podcasts` | `1` | 0, 1 | Enables recording complete podcast episodes. | Allowed Formats |
| `Metadata` | `1` | 0, 1 | Enables metadata enrichment. Disabling it preserves playback tracking and available basic recording tags. | INI only |
| `Lyrics` | `1` | 0, 1 | Includes available lyrics in saved recordings. Requires metadata enrichment. | Allowed Formats → Include Lyrics |
| `NeverPause` | `-1` | -1, 0, 1 | Automatically resumes paused local playback, including manual pauses. | Never Pause |
| `AutoSkipDownloaded` | `0` | 0, 1 | Automatically skips recordings already downloaded when applicable. | Misc |
| `CaptureSpeed` | `-1` | -1, 0, 1, 2, 4, 8, 10 | Controls accelerated recording when supported by the installed Spotify version. | Capture Speed |

Audio is retained in its native compressed format without transcoding.
Podcasts may use MP3, Ogg, FLAC or enabled AAC formats and retain their
show-based directory structure.

#### Music Layouts

`MusicLayout` controls how music is organized relative to Save Location.

| Value | Layout | Example |
|---|---|---|
| `0` | Organized by category | `Music\Artists\Artist\Album\Title.flac` |
| `1` | Artist and album | `Artist\Album\Title.flac` |
| `2` | Flat — title | `Title.flac` |
| `3` | Flat — album artist and title | `Artist - Title.flac` |
| `4` | Custom template | Defined by `MusicPathTemplate` |

The organized layout separates artists, compilations, soundtracks and
various-artist albums. When saving within the Windows Music folder, the
additional `Music` directory is omitted.

Existing matching recordings can be reused. Floggfy-owned recordings can
receive verified quality upgrades, including higher-bitrate Ogg and
Ogg-to-FLAC. Changing the layout does not automatically reorganize the library.

#### Custom Path Templates

Enable a custom layout with `MusicLayout=4`.

```ini
MusicLayout=4
MusicPathTemplate="{AlbumArtist}/{Year} - {Album}/{TrackNumber} - {Title}"
```

Example output: `Artist\2024 - Album\03 - Title.flac`

| Token | Description | Missing Value |
|---|---|---|
| `{AlbumArtist}` | Album artist | Track artist or Unknown Artist |
| `{Artist}` | Performing artist or contributing artists | Unknown Artist |
| `{Album}` | Album title | Unknown Album |
| `{Year}` | Release year | Unknown Year |
| `{TrackNumber}` | Track number, padded to at least two digits | 00 |
| `{DiscNumber}` | Disc number, padded to at least two digits | 00 |
| `{Title}` | Track title | Untitled |

Templates support `/` or `\` as directory separators. The recording's
extension is appended automatically.

Templates are limited to 1,024 characters and 16 path components.
Absolute paths, directory traversal and unsupported tokens are rejected.
Invalid or empty custom templates fall back to the organized layout.

Custom templates control their own numbering and ignore the automatic
filename-numbering options.

See [custom path templates](AUDIO-HISTORY.md#custom-path-and-filename-templates)
for additional details.

#### Playback Controls

| Value | CaptureSpeed | NeverPause |
|---|---|---|
| `-1` | Hidden; normal 1x recording | Hidden and disabled |
| `0` | Visible; normal 1x recording | Visible and disabled |
| `1` | Visible; normal 1x recording | Visible and enabled |
| `2` | 2x recording | — |
| `4` | 4x recording | — |
| `8` | 8x recording | — |
| `10` | 10x recording | — |

Accelerated recording depends on client compatibility. Faster capture
can cause choppy playback, inaccurate progress indicators, throttling
or account restrictions.

### [Fallbacks] — Metadata and Playback Compatibility

All five settings are available under **To Disk → Fallbacks**.

| Setting | Default | Accepted Values | Description |
|---|---|---|---|
| `ReadSpotifyDiskCache` | `1` | 0, 1 | Searches Spotify's local disk cache for missing metadata. |
| `FetchMissingMetadata` | `1` | 0, 1 | Requests missing track and album information from Spotify. |
| `FetchMissingArtwork` | `1` | 0, 1 | Allows additional artwork retrieval, including requests that may use the network. |
| `FetchMissingLyrics` | `1` | 0, 1 | Requests missing lyrics when metadata and Include Lyrics are enabled. |
| `WindowsPlaybackFallback` | `0` | 0, 1 | Uses the Windows media-session interface when native Spotify playback tracking is unavailable. |

Metadata collection prioritizes available local information before
requesting missing fields.

Artwork retrieval uses Spotify's native image service and exact image
references where supported, followed by cached artwork and permitted
online requests. Bundled WebP decoding and PNG writing do not require
additional installed image codecs.

Disabling a fallback does not discard information that is already available.

### [Playlist] — Playlist Extraction

All settings in this section are available under
**To Disk → Playlist Extractor**.

| Setting | Default | Accepted Values | Description |
|---|---|---|---|
| `MissingTracks` | `0` | 0, 1, 2 | Determines how tracks without local recordings are represented in exported playlists. |
| `IncludeUnavailable` | `0` | 0, 1 | Includes identifiable tracks Spotify reports as unavailable, subject to the selected missing-track policy. |

#### Missing-Track Policies

| Value | Menu Option | Behavior |
|---|---|---|
| `0` | Local Files Only | Includes only tracks with existing local recordings. |
| `1` | Include Future File Paths | Includes expected local paths for recordings not yet downloaded. |
| `2` | Include Spotify URIs | Uses Spotify track or episode URIs when local recordings are missing. |

Playlists are exported as UTF-8 M3U8 files under `Save Location\PlayLists`.

- Original playlist order and duplicate entries are preserved.
- Playlist URI and UTC export date are retained in header comments.
- Playlists with the same sanitized filename overwrite the same destination.
- Completed recordings automatically populate matching saved playlists.
- Quality and format upgrades update existing playlist paths.
- Live playlist details remain separate from the original extracted order.
- Statistics sync when playback starts from a playlist in every storage mode.
  Shared databases retain a separate current view for each client; cached views
  expire after seven days and are fetched again as needed.
- Re-extract a playlist to apply changes to its source order or extraction policy.

**Rebuild Playlists** refreshes existing exports using the Saved database.
Run **Marked DB Rebuild** after moving or adding recordings outside Floggfy.

Playlist extraction and rebuilding do not modify audio or recording metadata.

### [Misc] — Library Management and System Behavior

| Setting | Default | Accepted Values | Description | Menu |
|---|---|---|---|---|
| `StartupProtection` | `1` | 0, 1 | Alerts, logs and stops Spotify if a required startup protection fails. `0` logs and continues without popups for compatibility with other mods; the failed protection remains unavailable. | INI only |
| `BlockUpdates` | `1` | 0, 1 | Blocks supported Spotify update mechanisms and applies persistent Update-folder protection. | INI only |
| `MarkedWhenDownloaded` | `1` | 0, 1 | Displays recording save dates in supported Spotify playlist layouts. | Misc |
| `NetworkPatch` | `0` | 0, 1 | Enables a compatibility workaround for incorrect Windows Internet connectivity detection. | INI only |
| `NetworkKillSwitch` | `0` | -1, 0, 1 | Controls networking restrictions in supported Spotify processes. | Misc |
| `NetworkKillSwitchTelemetryLock` | `1` | 0, 1 | Forces supported telemetry blocking while the Network Kill Switch is active, preserving configured telemetry preferences. | INI only |
| `HookAllSubProcesses` | `1` | 0, 1, 2 | Controls Floggfy loading into supported Spotify child processes. | INI only |
| `UpdateExistingMetadata` | `1` | 0, 1 | Fills missing metadata, lyrics and improved artwork in existing Floggfy-owned recordings. | INI only |
| `TrackNumberInFilename` | `0` | 0, 1 | Adds track-number prefixes to non-template music filenames. | INI only |
| `ConvertNumberedFilenames` | `0` | 0, 1 | Removes recognized legacy track-number prefixes. Requires `TrackNumberInFilename=0`. | INI only |

`StartupProtection` accepts only an exact `0` or `1` in `[Misc]`. Missing,
malformed or repeated entries use `1`. This startup setting is independent of
Downloads; bypass mode keeps failed protections unavailable.
Early startup failures are written beside Spotify in `Floggfy/Floggfy.log`,
including when another data folder is configured. `LogLevel=0` still disables logging.
With `StartupProtection=1`, the alert identifies the failed protection and remains visible after Spotify stops.

#### Saved Dates and Library Indexing

**Marked When Downloaded** displays the recording's `HISTORY_SAVED_UTC`
date in supported Spotify playlist layouts.

Click the Saved column to cycle between newest first, oldest first and
original playlist order. Unmarked songs remain at the bottom when sorting
by saved date. With shuffle disabled, playback follows the Saved order.

**Marked DB Rebuild** starts or cancels a background library scan.

- Imports existing recording identities and saved dates.
- Uses file creation dates for missing dates when Downloads, Metadata and
  UpdateExistingMetadata are enabled.
- Preserves existing saved dates.
- Excludes diagnostic and unmatched recordings.
- Refreshes generated playlists after a successful complete scan.

Disabling Marked When Downloaded hides the column but does not disable
indexing of new recordings needed for playlist synchronization.

#### Update Protection

`BlockUpdates=1` combines update hooks, update URL redirection and
persistent Windows folder permissions.

Folder protection applies to `%LOCALAPPDATA%\Spotify\Update`, including
a parent-folder deletion guard intended to prevent Spotify from deleting
and recreating the protected directory.

The parent guard also prevents bypassing deletion permissions on other
immediate children. Ordinary file deletion remains available through each
file's own permissions.

To update Spotify:

1. Fully exit Spotify.
2. Set `BlockUpdates=0`.
3. Launch Spotify through the installed Floggfy loading method to remove
   its managed restrictions.
4. Verify folder access has been restored, then update Spotify.
5. Set `BlockUpdates=1` and restart through Floggfy to restore protection.

> **Important:** Before uninstalling Floggfy, disable update protection
> and verify that its managed permissions have been removed. Retain the
> recovery state until cleanup succeeds. Removing Floggfy's binaries
> alone does not remove persistent Windows permissions.

#### Network Kill Switch

| Value | Behavior |
|---|---|
| `-1` | Hidden and disabled |
| `0` | Visible and disabled |
| `1` | Visible and enabled |

The Network Kill Switch restricts covered IPv4 and IPv6 Winsock
operations in processes that load Floggfy.

When `NetworkKillSwitchTelemetryLock=1`, changing the switch through
the menu restarts Spotify. Reconnecting includes cleanup of known
pending tracking queues before networking resumes.

This feature is not a system firewall. Unhooked processes, already
queued I/O, direct native I/O and cached RIO paths may remain outside
its coverage.

#### Child-Process Coverage

| HookAllSubProcesses | Behavior |
|---|---|
| `0` | Disables additional child-process loading. |
| `1` | Enables supported child-process loading in launcher mode. |
| `2` | Enables supported child-process loading for all installation methods, including `version.dll`. |

Chromium-managed suspended sandbox processes remain unchanged.

### [Matcher] — Recording Identification

These advanced settings control how captured audio is correlated with
playback information. All require an INI edit and restart.

| Setting | Default | Accepted Values | Description |
|---|---|---|---|
| `MaxMatchQueue` | `5` | 1–100 | Number of subsequent media starts before an unmatched stream is retired. |
| `TimeOffsetToleranceMs` | `10000` | 0–120000 ms | Permitted timing difference when correlating captured audio with playback. |
| `DurationToleranceMs` | `5` | 0–2000 ms | Permitted duration difference during matching. |
| `SaveUnmatched` | `1` | 0, 1 | Saves complete, validated streams that cannot be identified. |

Exact playback identifiers can match outside the normal timing window.

With `WindowsPlaybackFallback`, `TimeOffsetToleranceMs=100` is a trial start
window to verify against matcher logs. `DurationToleranceMs=5` controls duration
differences independently.

Unmatched recordings are saved under `Save Location\Unmatched`.
Incomplete or corrupt streams are discarded regardless of the
SaveUnmatched setting.

Increasing matching tolerances can accommodate timing discrepancies
but may increase the possibility of ambiguous matches.

### [History] — Resource Limits

Both settings are INI only.

| Setting | Default | Accepted Values | Description |
|---|---|---|---|
| `MaxBufferedMiB` | `1024` | 8–1024 MiB | Sets the memory budget for capture and publication. |
| `MetadataCacheReadMiB` | `256` | 1–4096 MiB | Limits disk reads per cached metadata lookup. |

Metadata cache searches run in the background without a fixed time
cutoff. The recording-buffer budget is not a limit on total Spotify
process memory usage. An existing explicit `MaxBufferedMiB=512` stays in effect.

### [Storage] — Floggfy Data Folder

These INI-only settings select where Floggfy stores Saved databases, logs,
and raw stream dumps. Restart Spotify after editing them.

| Setting | Default | Accepted Values | Description |
|---|---|---|---|
| `FloggfyDataLocation` | `0` | 0, 1, 2 | `0` uses the `Floggfy` folder beside `Spotify.exe`. `1` uses `Save Location\Floggfy`. `2` uses `FloggfyLogDir`. |
| `FloggfyLogDir` | `"{SpotDir}/Floggfy"` | Quoted absolute path or template | Selects the data folder when `FloggfyDataLocation=2`. |

`{SpotDir}` expands to the folder containing `Spotify.exe` and `{SaveDir}`
expands to the music Save Location. Windows environment variables expand too.
Both slash styles work. For example, `"{SaveDir}/Floggfy"` is equivalent to mode 1.

### [Telemetry] — Privacy Controls

Telemetry blocking is independent of recording and metadata settings.
All options are INI only and require restarting Spotify.

Category switches default to enabled, but normally have no blocking
effect until `BlockTelemetry=1`.

| Setting | Default | Accepted Values | Description |
|---|---|---|---|
| `BlockTelemetry` | `0` | 0, 1 | Master switch for supported telemetry blocking. |
| `BlockEventReports` | `1` | 0, 1 | Blocks known Gabo event-reporting requests. |
| `BlockPlaybackReports` | `1` | 0, 1 | Blocks known playback statistics and media-event reporting. |
| `BlockGrowthAnalytics` | `1` | 0, 1 | Blocks known growth analytics requests. |
| `BlockSentry` | `1` | 0, 1 | Blocks recognized Sentry error reporting. |
| `BlockCrashReports` | `1` | 0, 1 | Blocks supported crash-report uploads and upload configuration. |
| `BlockInternalLogging` | `1` | 0, 1 | Blocks known internal Cosmos logging requests. |
| `BlockTrackErrors` | `1` | 0, 1 | Blocks recognized track-error reports. |
| `BlockAITelemetry` | `1` | 0, 1 | Blocks known AI-related telemetry destinations. |
| `BlockQueuedTelemetry` | `1` | 0, 1 | Removes known pending tracking files at startup and normal exit and filters their recognized destinations. |
| `DumpTelemetry` | `0` | 0, 1 | Logs details and available payloads of blocked telemetry requests. |

The Network Kill Switch telemetry lock can temporarily override the
master and category switches without changing their stored values.

Telemetry coverage is partial. Unknown endpoints, unsupported client
implementations, early uploads and unhooked networking paths may
bypass filtering.

See [privacy settings, coverage and testing](docs/telemetry-testing.md)
for implementation details.

### [Debug] — Logging and Diagnostics

All diagnostic settings are INI only and require restarting Spotify.

| Setting | Default | Accepted Values | Description |
|---|---|---|---|
| `LogLevel` | `1` | 0, 1, 2, 4 | Controls logging verbosity. |
| `LogMaxMiB` | `5` | 1–1024 MiB | Caps each text log. Invalid values use 5 MiB. |
| `DebugConnect` | `0` | 0, 1 | Enables additional Spotify Connect observations. Requires LogLevel 4. |
| `DebugNetworking` | `0` | 0, 1 | Enables additional networking diagnostics and an optional network observation hook. Requires LogLevel 4. |
| `DebugHookDiagnostics` | `0` | 0, 1 | Enables callback timing, worker activity and stall diagnostics. Requires LogLevel 4. |
| `DumpStreams` | `0` | 0, 1 | Saves raw captured streams and matching metadata for troubleshooting. |
| `DirectCrashDumpsToNull` | `1` | 0, 1 | Suppresses Spotify Crashpad dump creation when Downloads is enabled. Disable to allow normal crash dumps. |

#### Logging Levels

| Value | Level | Information Recorded |
|---|---|---|
| `0` | Disabled | Logging disabled |
| `1` | Standard | Save outcomes, blocked recordings, discards, warnings and failures |
| `2` | Activity | Standard logging plus recording lifecycle and operational activity |
| `4` | Diagnostics | Detailed matching, capture, hook and worker diagnostics |

At level 1, `recording state=pending` identifies retained audio waiting for matching,
a verified source end or space in the save queue. The bytes remain available
for retry.
`recording state=discarded` and `recording state=rejected` report terminal outcomes.
These records include capture IDs, byte counts, known completion and validation
state, matching reasons, durations and queue status. Unverified metadata is
explicitly labeled as a candidate.

Standard logs trim old complete lines when another write would exceed the cap.
The telemetry log keeps its existing entries and stops accepting new entries
when full. `LogMaxMiB` applies only to text logs. Raw stream dumps and validated
unmatched recordings have their own folders.

Diagnostic logging can increase processing overhead and disk usage.

### Additional Menu Functions

The following menu items display information or perform actions rather
than storing independent INI settings.

| Menu Location | Function | Description |
|---|---|---|
| To Disk | Song | Displays current recording information and opens its saved folder when available. |
| To Disk | Latest Downloads | Shows up to ten recordings saved during the current session. |
| Playlist Extractor | Extract Playing Playlist | Exports the complete playing playlist using the selected policy. |
| Playlist Extractor | Rebuild Playlists | Refreshes saved playlist paths using the Saved database. |
| Playlist Extractor | Playlist | Displays the current playlist name and its available actions. |
| Playlist Extractor → Playlist | On Disk Playlist | Reveals the saved M3U8 file. |
| Playlist Extractor → Playlist | Copy Playlist URL | Copies the Spotify playlist URL. |
| Playlist Extractor | Tracks | Displays the live playlist's total track count. |
| Playlist Extractor | On Disk | Displays the number of playlist tracks available locally. |
| Playlist Extractor | Unavailable | Displays the number of tracks Spotify reports as unavailable. |
| Misc | Marked DB Rebuild | Starts or cancels a complete library-index rebuild. |

**Hook Status Alert** appears automatically when an enabled hook cannot
attach or repeatedly fails. One notification per Spotify session lists
the failed hooks. Disabled features and hooks awaiting initialization
do not trigger compatibility warnings merely because they are inactive.

### File and Directory Locations

Floggfy separates the recording library from its internal runtime data.

| Location | Contents |
|---|---|
| `SpotifyHistory.ini` | User configuration |
| `Floggfy\` beside `Spotify.exe` | Update-permission recovery state and the normal-exit cleanup log |
| Selected data folder | Activity, diagnostic and optional `Floggfy-telemetry.log` files |
| `Catalogs\<library id>\` in the selected data folder | Per-library Saved databases and playlist records |
| `DumpStreams\` in the selected data folder | Raw stream diagnostics |
| `Save Location\PlayLists\` | Exported M3U8 playlists |
| `Save Location\Unmatched\` | Complete unidentified recordings |
| `Save Location\Duplicates\` | Recordings requiring collision-safe filenames |

Startup migration moves known legacy logs and verified dump sessions when
possible. Dump sessions move only within the same volume. Unrelated files, locked files and
destination conflicts remain in place for recovery.

See [Audio History](AUDIO-HISTORY.md)
for implementation details and compatibility information.
