# Experimental MP3 conversion

Place the optional `libmp3lame.dll` beside `Floggfy.dll` (or `version.dll`) and
restart Spotify through the usual launcher. Floggfy loads only the encoder
beside its own DLL. If it is missing or lacks required exports, MP3 Conversion
is hidden and native-format saving remains available.

The MP3 Conversion menu has an Enabled toggle and Quality, Encoding and Output
submenus. Disabling conversion retains the selected settings.

```ini
[MP3]
Enabled=0
; 0 = VBR V0 (Best), 1 = CBR 256, 2 = CBR 320, 3 = Custom (INI)
; 4 = VBR V1, 5 = VBR V2, 6 = ABR 256
Quality=0
; Save the captured original format as well as its MP3 conversion.
KeepOriginal=0
; Use the configured MP3 directory instead of the music save location.
SeparateDirectory=0
OutputDirectory="{SaveDir}/MP3"

[Media-Encoder]
; 0 = post: convert the complete, matched source
; 1 = pre: encode PCM in real time, then validate and match before saving (default)
Timing=1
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
every MPEG audio frame. All options use the same LAME encoder.

**Encoding → Pre (real time)** is the default and reuses PCM from the existing decoder callback.
The capture worker encodes the chunks as they arrive; it still requires a
complete, matched source and exact frame counts before saving the MP3. It
avoids a second decode pass and spreads encoding across playback.

**Encoding → Post (after matching)** converts the complete native recording
once it is validated and matched. The save worker decodes small PCM blocks and
encodes them with LAME. This adds a decode pass, requires no extra Spotify hook
and avoids depending on playback PCM timing. Explicit timing choices are preserved.

The Quality menu offers VBR V0 (Best), VBR V1, VBR V2, ABR 256 kbps,
CBR 320 kbps, CBR 256 kbps and Custom (INI), in that order. Existing INI
quality numbers keep their meanings; the three new presets use 4, 5 and 6.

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

Both modes convert stereo FLAC/Ogg input at 44.1 or 48 kHz and retain no
whole-song PCM buffer. Native MP3 and AAC retain their existing save paths.
Source validation, metadata, layout, identity checks and atomic file publication
use the existing pipeline.

Conversion requires complete native source coverage and exactly matching PCM
frame counts. Unsupported or unverifiable conversion follows the native-format
save settings; Keep Original also permits the original to be saved.
Pre mode falls back on PCM queue loss, ambiguous ownership or observed playback
controls. Some pauses conservatively trigger fallback because the control
protocol does not distinguish every pause from a seek. Initial buffering gets
a bounded grace period, and proven playback-ID handoffs retain queued PCM.
Encoder completion headers are finalized before metadata and publication.

Playback speedup does not change the MP3's original duration: pre mode copies
the complete PCM block before playback acceleration shortens it. Faster
playback increases queue pressure; overflow falls back instead of publishing
a partial MP3. Synthetic tests cover 1×, 2×, 4×, 8× and 10×. Live performance
depends on the machine and still needs testing.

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

Windows synthetic tests verify both modes, encoding, independent MP3 decoding,
memory denial and cancellation. Spotify's actual PCM normalization/channel
contract still needs live verification for pre mode. The encoder is a separate
replaceable component with its own source and license notices. Post mode uses
statically compiled dr_flac and stb_vorbis decoders, with their notices included
in the release README.
