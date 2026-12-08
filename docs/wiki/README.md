# Floggfy implementation wiki

This wiki is a high-level map of how Floggfy records audio already being played by
the Windows Spotify desktop client, proves which playback it belongs to, enriches
it, and publishes it without silently replacing unrelated files.

```mermaid
flowchart LR
    S[Spotify desktop client] --> H[Audio hooks]
    S --> C[Client-state collector]
    S --> W[Windows media fallback<br/>explicit opt-in]
    H --> Q[Bounded capture queues]
    H --> D[Decoded-output observations]
    C --> L[Playback and metadata observations]
    W --> L
    Q --> A[Capture correlation]
    D --> A
    L --> A
    A --> V[Complete listen + complete recording]
    V --> M[Metadata/tag construction]
    M --> P[Validated staged publication]
    P --> F[Music or Podcasts library]
```

The major rule is simple: compressed bytes are the recording; decoded-output and
playback observations are evidence about ownership. Floggfy does not write decoded
PCM to disk and does not independently fetch audio.

## Read next

- [Implementation walkthrough and optimization review](implementation-walkthrough.md) follows the release code across media, UI, telemetry, and tooling.
- [Capture and correlation](capture-and-correlation.md) — hook points, codec paths,
  listen coverage, decoder ownership, and capture speed.
- [Metadata and publication](metadata-and-publication.md) — enrichment, tag merge,
  library layout, duplicate handling, repair, and atomic publication.
- [Operations and safety](operations-and-safety.md) — settings, optional
  capabilities, bounded work, failures, logs, and maintenance expectations.
- [FLAC overlap and repair incident](flac-overlap-and-repair-incident.md) — a
  concrete duplicate-decoder incident, the evidence it produced, and safe ideas
  for classifying or repairing overlapping compressed captures.

For exact policy constraints, see the maintained
[capture and publication invariants](../capture-invariants.md). User-facing setup
and settings remain in the project [README](../../README.md).

## Component map

First-party source is grouped by responsibility:

| Directory | Responsibility |
| --- | --- |
| [Media](../../native/media) | Capture, matching, recording inspection, metadata, layouts and publication. |
| [UI](../../native/ui) | The To Disk menu, Saved catalog, playlists, audio labels and file shortcuts. |
| [Telemetry](../../native/telemetry) | Privacy settings, request rules, counters and dumps. |
| [Tooling](../../native/tooling) | Windows, settings, filesystem, SQLite and LevelDB helpers, hashing, hooks and startup support. |
| [Reorganizer](../../native/reorganizer) | The standalone executable: `main` for entry point/resources, `console` for interaction, `library` for file moves and consolidation, and `links` for playlist/catalog repair. |
| [Vendor](../../native/vendor) | Third-party source and its license/upstream notices. |

The DLL and launcher entry points remain at the root of `native/`. Reorganizer code uses the shared media and tooling implementations; executable-specific code stays in its own directory. Its Windows tests are grouped in [tests/reorganizer](../../tests/reorganizer) and run with `bash tests/runners/test-reorganizer.sh`. Build scripts stay at the repository root. Shared compiler inputs live in [tools/windows-build.sh](../../tools/windows-build.sh); test runners add their fixture setup separately.

| Responsibility | Primary implementation |
| --- | --- |
| Long paths, directory creation and search handles | [Windows paths](../../native/tooling/windows_path.h), [Windows handles](../../native/tooling/windows_handle.h) |
| SQLite connections, prepared statements and parameter binding | [SQLite tooling](../../native/tooling/sqlite.h) |
| Read-only LevelDB table and log traversal | [LevelDB reader](../../native/tooling/leveldb_reader.h) |
| Hook discovery and structural validation | [`spotify_hook_discovery.cpp`](../../native/tooling/spotify_hook_discovery.cpp) |
| Audio hooks, queues, association, and publication scheduling | [`audio_history.cpp`](../../native/media/audio_history.cpp) |
| Decoder/playback ownership stages | [`decoder_ownership.cpp`](../../native/media/decoder_ownership.cpp) |
| Spotify client timeline and enrichment collector | [`metadata_collector.js`](../../native/media/metadata_collector.js) |
| Collector injection and native message bridge | [`metadata_bridge.cpp`](../../native/media/metadata_bridge.cpp) |
| Optional Windows media-session fallback | [`media_session.cpp`](../../native/media/media_session.cpp) |
| Recording inspection and destination resolution | [`recording_file.cpp`](../../native/media/recording_file.cpp), [`existing_quality.cpp`](../../native/media/existing_quality.cpp) |
| Metadata merge and codec-specific tagging | [`metadata_update_core.cpp`](../../native/media/metadata_update_core.cpp) |
| Staged, no-overwrite file publication | [`file_publication.cpp`](../../native/media/file_publication.cpp) |
| Folder and filename layout | [`library_layout.cpp`](../../native/media/library_layout.cpp) |
| Standalone library reorganization | [`library.cpp`](../../native/reorganizer/library.cpp) |
| Playlist and catalog repair after reorganization | [`links.cpp`](../../native/reorganizer/links.cpp) |

