# Experimental real-time MP3 conversion

Place the optional `libmp3lame.dll` beside `Floggfy.dll` (or `version.dll`) and
restart Spotify through the usual launcher. Floggfy loads only the encoder
beside its own DLL. If it is missing or lacks required exports, MP3 Conversion
is hidden and native-format saving remains available.

The MP3 Conversion menu selects one profile. The same setting is in the INI:

```ini
[MP3]
; 0 = native format, 1 = ABR 256, 2 = ABR 320, 3 = CBR 256, 4 = CBR 320
Conversion=0
; Encoder effort: 0 = best/slowest, 9 = fastest; default 2
EncoderQuality=2
```

ABR varies MP3 frame bitrates toward an average target. Silence and simple
audio may use fewer bits; these are not fixed-rate quality-VBR presets.
CBR uses the selected bitrate for every MPEG audio frame.

This first implementation converts stereo FLAC/Ogg input at 44.1 or 48 kHz.
Native MP3 and AAC retain their existing save paths. The decoder callback
copies bounded PCM chunks; the capture worker runs LAME as chunks arrive.
It retains no whole-song PCM buffer. Source validation, metadata, layout,
identity checks and atomic file publication still use the existing pipeline.

Conversion requires complete native source coverage and exactly matching PCM
frame counts. Queue loss, unsupported input, ambiguity, observed playback
controls or an unavailable playback observation use the enabled native-format
save rules instead.
Some pauses conservatively trigger that fallback because the current control
protocol does not distinguish every pause from a seek. Encoder completion
headers are finalized before metadata and publication.

Windows synthetic tests verify encoding and independent MP3 decoding. Spotify's
actual PCM normalization/channel contract still needs live verification before
treating this experimental path as a general release. The encoder is a separate
replaceable component with its own source and license notices.
