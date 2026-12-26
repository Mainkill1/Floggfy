Optional, dynamically loaded encoder: https://github.com/Mainkill1/LAME

Audited snapshot: `ba3001342fd9290c687037e7080992bad04f99bc` (LAME 4.1).
The adapter uses only the public C API in `include/lame.h`. Encoder sources
are not linked into Floggfy. `build-lame.sh` builds the separate Windows x64
`libmp3lame.dll` from a local source checkout, without a frontend or decoder.

Distribute the encoder's COPYING, LICENSE, retained FFT notice and compiler
runtime notices. Link to the exact source revision above and Floggfy's
`build-lame.sh` for the corresponding source and build instructions.
The source repository's README documents the FFT licensing discussion; retain
those notices rather than describing all source files as identically licensed.
