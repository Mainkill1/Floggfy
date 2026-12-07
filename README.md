# <img width="32" height="32" alt="Floggfy - icon" src="https://github.com/user-attachments/assets/421873ec-b178-4fc2-898c-5b59f1d0047a" /> Floggfy 


Save the music you play in Spotify on Windows.

Development tests performed on the following Spotify clients 1.2.97, 1.3.9, 1.3.10, 1.3.11, 1.3.12 All Windows x64.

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

## Having trouble?

- **Doesn't load:** check that Spotify is x64 and try the launcher option.
- **Songs aren't saved:** check **Downloads**, play a complete song and disable Automix.
- **Playback problems:** set **Capture Speed** to **1x** first. Then try `Menu=0`,
  followed by `Metadata=0`, restarting after each change.
- **Need help:** [report an issue](https://github.com/Mainkill1/Floggfy/issues) with your Spotify version and relevant log entries.
- Spotify updates may require a newer Floggfy release.
- To uninstall, quit Spotify and remove the Floggfy files you installed.
- Deleting and reinstalling Spotify can fix permissions changes applied for update blocking and clean up the directory.
- View in-depth settings at [Settings](https://github.com/Mainkill1/Floggfy/Settings.md)

## Support development

[![Ko-fi](https://img.shields.io/badge/Ko--fi-Support%20Development-FF5E5B?logo=kofi&logoColor=white)](https://ko-fi.com/mainkill1)

## Legal notice

This software records music already being played. It does not decrypt or independently download music from Spotify, and does not promote piracy or music sharing.

Output is intended for personal use and should not be shared.

## Credits

- Based on [Soggfy](https://github.com/Rafiuth/Soggfy).
- Additional references: [Soggfy-Fixed](https://github.com/SuperSecretEyeball/Soggfy-Fixed) and [Spicetify](https://github.com/spicetify/cli).
- [MIT license](LICENSE). Not affiliated with Spotify.



