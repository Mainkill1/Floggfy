# Experimental real-time MP3 conversion

Place the optional `libmp3lame.dll` beside `Floggfy.dll` (or `version.dll`) and
restart Spotify through the usual launcher. Floggfy loads only the encoder
beside its own DLL. If it is missing or lacks required exports, MP3 Conversion
is hidden and native-format saving remains available.

The MP3 Conversion menu has an Enabled toggle, a Quality submenu and an Output
submenu. Disabling conversion retains the selected quality and output settings.

```ini
[MP3]
Enabled=0
; 0 = LAME V0 (recommended), 1 = CBR 256, 2 = CBR 320, 3 = Custom (INI)
Quality=0
; Save the captured original format as well as its MP3 conversion.
KeepOriginal=0
; Use the configured MP3 directory instead of the music save location.
SeparateDirectory=0
OutputDirectory="{SaveDir}/MP3"

[Media-Encoder]
; Custom mode: 0 = VBR, 1 = CBR, 2 = ABR
Mode=0
; CBR bitrate or ABR target, in kbps
Bitrate=192
; 0 = V0, 1 = V1, ... 9 = V9; used by VBR
VBRQuality=0
; LAME algorithm quality, independent of VBRQuality; applies to presets too
EncoderQuality=2
; Custom VBR/ABR bitrate bounds in kbps; 0 = automatic
MinBitrate=0
MaxBitrate=0
; Custom filter cutoffs in Hz; 0 = LAME's automatic setting
LowpassHz=0
HighpassHz=0
```

V0 is LAME's highest quality-based VBR setting. Its bitrate varies with the
audio; it is not a 320 kbps average target. CBR uses the selected bitrate for
every MPEG audio frame. All options use the same LAME encoder and the PCM
already decoded by Spotify, without another decode pass.

Select **Quality → Custom (INI)** (`[MP3] Quality=3`) to use the
`[Media-Encoder]` settings. For example, `Mode=1` and `Bitrate=96` select
CBR 96 kbps; `Mode=0` and `VBRQuality=5` select V5. `Mode=2` uses ABR,
which varies frame bitrates toward the requested average. The menu presets
keep their fixed rate settings and use only `EncoderQuality` from this section.
Encoder settings are read at startup; menu changes preserve manual edits already
saved in the INI.

CBR accepts 96, 112, 128, 160, 192, 224, 256 or 320 kbps. ABR accepts
targets from 32–320 kbps. Optional bitrate bounds accept 32, 40, 48, 56, 64,
80, 96, 112, 128, 160, 192, 224, 256 or 320 kbps.
VBR quality and encoder quality accept 0–9; lower values favor quality.
Filter cutoffs accept 0–22050 Hz; a nonzero highpass must be below a nonzero
lowpass. Invalid individual values use the documented defaults, and conflicting
bounds or filters reset that pair to automatic. The source sample rate stays
unchanged.

Output offers the music save location or a separate folder, a folder picker,
and Keep Original Files. Both outputs follow the current music layout. With
Keep Original enabled, the original is published before the MP3; retries keep
each output's completed publication state. Existing originals are not deleted
when this setting is disabled.

`OutputDirectory` is quoted and supports `{SaveDir}` and environment variables.
Forward and backward slashes are normalized. The default keeps MP3 copies inside
the music library. A directory outside the selected Save Location is an export
destination: Recent Downloads and the current-song shortcut can reveal its
files, while Saved/playlist indexing stays within the selected music library.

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

New recordings include a readable `HISTORY_SOURCE_QUALITY` tag, such as
`OGG - High - VBR` or `FLAC - Lossless - 44.1 kHz - 24-bit`. Converted MP3s
retain that original source description and add `HISTORY_ENCODER`, for example
`LAME VBR V0`, `LAME CBR 320 kbps`, or `LAME ABR 160 kbps target (variable)`.
Custom encoder bounds and filters are included when selected. VBR descriptions
do not report the inactive bitrate target, and lossy files do not claim a
source bit depth. Unrecognized quality tiers remain unspecified.

Capture byte/page counts and timing stay in diagnostic logs. New files keep
the completion, identity, duration and Saved-date tags used by Floggfy, plus
the sample count needed to validate MP3s. Existing files and legacy tags are
preserved; older MP3s are not rewritten to guess missing source information.

Windows synthetic tests verify encoding and independent MP3 decoding. Spotify's
actual PCM normalization/channel contract still needs live verification before
treating this experimental path as a general release. The encoder is a separate
replaceable component with its own source and license notices.
