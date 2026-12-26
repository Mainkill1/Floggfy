#!/usr/bin/env bash
# Build the optional encoder separately from a local Mainkill1/LAME checkout.
set -euo pipefail
cd -- "$(dirname -- "$0")"
lame_source=$(realpath "${1:?Usage: bash build-lame.sh /path/to/LAME}")
lame_build=$(realpath -m build/lame)
mkdir -p "$lame_build"
cd "$lame_build"
lame_static_ssp=$(x86_64-w64-mingw32-gcc -print-file-name=libssp.a)
test -f "$lame_static_ssp"
CFLAGS='-O2 -DNDEBUG' LDFLAGS='-static-libgcc' LIBS="-Wl,$lame_static_ssp" \
    "$lame_source/configure" --host=x86_64-w64-mingw32 \
    --enable-shared --disable-static --disable-frontend --disable-decoder \
    --disable-analyzer-hooks --prefix="$lame_build/install"
make -j2
SOURCE_DATE_EPOCH="${SOURCE_DATE_EPOCH:-$(date +%s)}" \
    x86_64-w64-mingw32-strip --strip-unneeded -o libmp3lame.dll libmp3lame/.libs/libmp3lame-0.dll
python3 - "$lame_source" <<'PY'
from pathlib import Path
import sys
source=Path(sys.argv[1])
parts=['LAME source: https://github.com/Mainkill1/LAME\n\n']
for name in ['COPYING','LICENSE','README','README.md']:
    parts.extend(['\n===== '+name+' =====\n', (source/name).read_text()])
parts.extend(['\n===== Retained FFT notice =====\n',
              (source/'libmp3lame/fft.c').read_text().split('*/',1)[0]+'*/\n'])
Path('LAME-NOTICES.txt').write_text(''.join(parts))
PY
