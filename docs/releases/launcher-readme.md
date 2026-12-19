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

## Credits

Floggfy is released under the MIT License and is independent of Spotify.
[Floggfy on GitHub](https://github.com/Mainkill1/Floggfy)

- Based on [Soggfy](https://github.com/Rafiuth/Soggfy).
- Additional references include [Soggfy-Fixed](https://github.com/SuperSecretEyeball/Soggfy-Fixed)
  and [Spicetify](https://github.com/spicetify/cli).
- SQLite is dedicated to the public domain. [SQLite copyright notice](https://www.sqlite.org/copyright.html)
- GCC runtime components use the GCC Runtime Library Exception. [GCC runtime licensing](https://gcc.gnu.org/onlinedocs/libstdc++/manual/license.html)
