# <img width="32" height="32" alt="Floggfy - icon" src="https://github.com/user-attachments/assets/421873ec-b178-4fc2-898c-5b59f1d0047a" /> Floggfy


Save the music you play in Spotify on Windows.

Development testing covered Spotify 1.2.97, 1.3.9, 1.3.10, 1.3.11 and 1.3.12 on Windows x64. Spotify 1.3.12.2781 was used for live startup, FLAC capture and playlist extraction checks. Final cross-version checks used telemetry blocking disabled.

- Saves fully played songs with available artwork, metadata and lyrics.
- Creates local versions of your playlists on demand.
- Organizes music with multiple layout pre-sets OR custom layout.
- Skips existing songs unless better audio is available, and can fill in missing metadata.
- See what songs are currently on disk
- Prevent updates
- Song speed adjustments

## Install

- Requires the **Windows x64 Spotify desktop app** and not the windows store version as it was not tested.
- Download your preferred option from [Releases](https://github.com/Mainkill1/Floggfy/releases):
- **Launcher:** put `Floggfy.exe` and `Floggfy.dll` beside `Spotify.exe`, then run `Floggfy.exe`. Launcher mode loads the same DLL into ordinary Spotify network helpers before they start.
- **Always on:** put `version.dll` beside `Spotify.exe`, then start Spotify normally. (Missing runtimes or crash handlers will results in windows compatibility manager overriding this file)
- The Spotify folder is usually `%APPDATA%\Spotify`.
- The launcher closes and restarts Spotify. To run without Floggfy, quit Spotify and start it normally.

<img width="1020" height="650" alt="image" src="https://github.com/user-attachments/assets/0b0c8cad-49de-4af0-82e1-4fb6eb31b3e8" />


## Save music

- Downloads are enabled by default. Open Spotify's top-left menu → **To Disk** to change settings.
- Play songs from beginning to end without skipping or seeking.
- **Capture Speed** defaults to **1x**. Faster settings are intended for muted,
  unattended capture: the saved compressed audio is unchanged, but live playback
  can sound choppy and Spotify's progress display may be inaccurate. The Capture
  Speed menu is hidden by default. Set `CaptureSpeed=1` in
  `SpotifyHistory.ini` and fully restart Spotify to enable it.
- **Disable Automix** under **Edit → Preferences → Playback**. It trims songs and prevents complete saves.
- Music saves under `Music\Spotify\Artists\Artist\Album`; enabled podcasts save under `Podcasts\Show`.
- New filename collisions go under `Duplicates`, retaining the artist/album hierarchy. Files without a valid Spotify track ID use `Title [no-id-<hash>]`; known IDs use `Title [t-<id>]`. Existing recordings are reused in place.
- For FLAC, select lossless playback in Spotify.
- Click **Song** to open a saved song's folder. Unsaved songs stay greyed out.
- **Latest Downloads** lists the last ten songs saved during the current run.

## Floggfy data location

`SpotifyHistory.ini` has these options for the Saved/playlist database, logs and stream dumps:

```ini
[Storage]
; 0 = beside Spotify, 1 = with the music, 2 = custom folder below.
FloggfyDataLocation=0
FloggfyLogDir="{SpotDir}/Floggfy"
```

Mode **0** uses `Spotify/Floggfy`. Mode **1** uses `Save Location/Floggfy`.
Mode **2** uses the quoted folder, with `{SpotDir}` for Spotify's directory and
`{SaveDir}` for the music Save Location. Both `/` and `\` work.
`"{SpotDir}/Floggfy"` matches mode 0; `"{SaveDir}/Floggfy"` matches mode 1.

Catalogs stay separate for each music library. To share one between machines,
use the same UNC Save Location and selected data folder on each machine. Close
old instances, start one chosen instance holding the old database alone, and verify
its Saved/playlists before starting the other clients. Existing destination databases are
kept. When the destination is new, Floggfy copies the last catalog this instance
opened for that library and preserves the source. If there is no recorded
location and multiple older catalogs exist, select the intended source before
migrating.
After returning to an older destination, **Rebuild Saved DB** refreshes its index.

Playlist statistics sync when a playlist starts playing in every storage mode.
Shared libraries keep each client's current statistics in SQLite separately from
the exported playlist snapshot, so an offline client cannot replace another
client's current view. Unchanged playlists use cheap metadata checks; completed
recordings update local counts through the Saved database. Use **Extract Playing
Playlist** to apply Spotify membership/order changes to the M3U8 on disk.

Choose mode 1 or an external custom folder to keep data outside Spotify's uninstall
folder. Logs use their normal filenames directly in the selected folder. Writers
lock each file while checking its size, trimming old lines and appending a batch,
then release it. `[Debug] LogMaxMiB=5` controls the per-file cap (1–1024 MiB).
At the limit, standard logs keep up to 8 MiB of recent complete lines before
appending new entries. The optional telemetry log stops when full.
Busy writers retry in the background without blocking capture.
Update-permission recovery state and the normal-exit log stay beside Spotify.
Network database sharing requires working filesystem locks and rollback journaling;
an existing WAL database must be converted while all clients are closed.

## Library reorganizer

`Floggfy-Reorganizer.exe` is a standalone Windows tool. Close Spotify, open it
and choose your music folder and layout in the arrow-key menu. Each layout shows
an explanation and example. Enter opens or confirms; Left/Right changes options,
and Escape goes back. Preview or apply with a live progress table; Escape during
a run stops safely after the current operation and repairs completed moves.
Resizing redraws the menu in place; windows smaller than 64 columns by 24 rows
show a resize prompt. Path labels stay visible; long paths trim their start to show the destination.
Matching recordings retain the better complete audio and merge supported missing
metadata. Copies that cannot be merged safely are retained. Conflicting song
identifiers go under `Reorganizer Duplicates`. Playlists and the configured Saved
database follow moved files. Unmatched recordings and stream dumps stay separate.
MP3 copies consolidate only when byte-identical; other MP3 copies stay intact.

Use `Floggfy-Reorganizer.exe "C:\Music" --preview` to inspect a proposed run.
`--layout 0` through `--layout 4`, `--template "..."`, and `--numbered` select naming.
Its source lives in [`native/reorganizer`](native/reorganizer), with shared audio and path handling in `native/media` and `native/tooling`.
Build it with `bash build-reorganizer.sh`. Release packaging uses
`bash build-native.sh`, `bash build-reorganizer.sh`, then `python3 package-release.py`.

## Having trouble?

- **Doesn't load:** check that Spotify is x64 and try the launcher option.
- **Songs aren't saved:** check **Downloads**, play a complete song and disable Automix.
- **Long FLAC recordings:** the capture/publication memory default is 1024 MiB.
  An existing explicit `MaxBufferedMiB=512` stays unchanged; set it to `1024` if needed.
  Recordings that cannot fit fail with a memory warning. A temporarily blocked
  unsaved recording gets one retry before release so later saves can continue.
- **Playback problems:** set **Capture Speed** to **1x** first. Then try `Menu=0`,
  followed by `Metadata=0`, restarting after each change.
- **Need help:** [report an issue](https://github.com/Mainkill1/Floggfy/issues) with your Spotify version and relevant log entries.
- Spotify updates may require a newer Floggfy release.
- Before updating or uninstalling, quit Spotify, set `BlockUpdates=0` under `[Misc]`, then run Floggfy once to remove its managed update-folder restrictions. After cleanup succeeds, quit Spotify and remove the Floggfy files you installed.
- View in-depth settings at [Settings](Settings.md)

## Support development

[![Ko-fi](https://img.shields.io/badge/Ko--fi-Support%20Development-FF5E5B?logo=kofi&logoColor=white)](https://ko-fi.com/mainkill1)

## Legal notice

This software records music already being played. It does not decrypt or independently download music from Spotify, and does not promote piracy or music sharing.

Output is intended for personal use and should not be shared.

## Credits

- Based on [Soggfy](https://github.com/Rafiuth/Soggfy).
- [MIT license](LICENSE). Not affiliated with Spotify.
