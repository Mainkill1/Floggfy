# Floggfy {version} for Windows x64

Development testing included Spotify 1.3.9.2055, Spotify 1.2.97, and Spotify
1.3.10.2586 on Windows x64. Live playlist extraction and correction were also tested
with Spotify 1.3.11.2657. Spotify 1.3.12.2781 passed live startup, FLAC capture,
and playlist extraction checks. Spotify 1.3.14.3042 passed live startup and metadata
bridge checks. The final cross-version checks used telemetry
blocking disabled.

## Install

Place `Floggfy.exe` and `Floggfy.dll` beside `Spotify.exe`, usually in
`%APPDATA%\Spotify`. For a fresh install, put `SpotifyHistory.ini` there too.
Run `Floggfy.exe` from that folder.

For a desktop shortcut, right-click `Floggfy.exe` and choose
**Send to → Desktop (create shortcut)**. Select **Show more options** first if
needed.

## Optional MP3 conversion (experimental)

Keep `libmp3lame.dll` beside `Floggfy.dll` after extracting the launcher ZIP. Select
**MP3 Conversion → Enabled** before playing a track from the beginning.
**Quality** offers VBR V0 (Best), V1, V2, ABR 256, CBR 320/256 and Custom INI. **Output** selects
the MP3 folder and whether to keep the original format too. **Encoding** offers
Pre (real time, default) and Post (after matching). Post converts the complete,
matched recording; Pre uses playback PCM and saves after validation and matching.
Both preserve the original duration during playback speedup. Without the encoder,
the conversion menu is hidden. `[MP3] Enabled=0` disables conversion;
`Quality=0` selects V0, `1` selects CBR 256, `2` selects CBR 320, `3` uses
Custom INI, `4` selects V1, `5` selects V2 and `6` selects ABR 256.
The custom `[Media-Encoder]` settings support V0–V9, CBR/ABR
bitrates, bitrate limits and frequency filters. Its `Timing=0` selects Post and
`Timing=1` selects Pre (default); the INI explains each setting.
New recordings store their original source quality; converted MP3s also name
the LAME preset with explicit VBR, ABR or CBR labeling.

This test build converts supported stereo FLAC/Ogg at 44.1 or 48 kHz. Interrupted
or unverifiable conversion follows the native-format save settings. The shipped
encoder is LAME 4.1 from [Mainkill1/LAME](https://github.com/Mainkill1/LAME/tree/ba3001342fd9290c687037e7080992bad04f99bc),
revision `ba300134`. Original license notices are included below and in
`LAME-NOTICES.txt`.

## Startup protection

Required protection failures are logged in `Floggfy/Floggfy.log` beside Spotify,
then an alert appears and Spotify stops. For compatibility with other mods,
set `StartupProtection=0` under `[Misc]` to log and continue without popups.
Failed protections remain unavailable.

## Credits

Floggfy is released under the MIT License and is independent of Spotify.
[Floggfy on GitHub](https://github.com/Mainkill1/Floggfy)

- Based on [Soggfy](https://github.com/Rafiuth/Soggfy).
- Additional references include [Soggfy-Fixed](https://github.com/SuperSecretEyeball/Soggfy-Fixed)
  and [Spicetify](https://github.com/spicetify/cli).
- SQLite is dedicated to the public domain. [SQLite copyright notice](https://www.sqlite.org/copyright.html)
- GCC runtime components use the GCC Runtime Library Exception. [GCC runtime licensing](https://gcc.gnu.org/onlinedocs/libstdc++/manual/license.html)
