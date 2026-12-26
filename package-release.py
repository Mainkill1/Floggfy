#!/usr/bin/env python3
"""Package the automatic DLL, launcher ZIP and standalone reorganizer ZIP."""
import argparse
import os
from pathlib import Path
import shutil
import tempfile
import time
import zipfile

root = Path(__file__).resolve().parent
parser = argparse.ArgumentParser()
parser.add_argument('--version', default=(root / 'VERSION').read_text(encoding='ascii').strip())
version = parser.parse_args().version
if not version or any(c not in '0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ.-' for c in version):
    parser.error('version must contain only ASCII letters, digits, dots and hyphens')
reorganizer_version = (root / 'native/reorganizer/VERSION').read_text(encoding='ascii').strip()
parts = reorganizer_version.split('.')
if len(parts) != 2 or any(not part.isascii() or not part.isdecimal() or int(part) > 65535 for part in parts):
    parser.error('native/reorganizer/VERSION must contain two dot-separated version numbers (0 to 65535)')
out = root / 'dist'
out.mkdir(exist_ok=True)
vendor = root / 'native' / 'vendor'
source_date_epoch = os.environ.get('SOURCE_DATE_EPOCH')
package_date = time.gmtime(int(source_date_epoch) if source_date_epoch is not None else time.time())[:6]

readme = (root / 'docs' / 'releases' / 'launcher-readme.md').read_text(encoding='utf-8')
readme_sections = [readme.format(version=version).strip(), '## Licenses and notices']
notices = (
    ('Floggfy', root / 'LICENSE'),
    ('Soggfy', vendor / 'soggfy' / 'LICENSE.txt'),
    ('MinHook', vendor / 'minhook' / 'LICENSE.txt'),
    ('libogg', vendor / 'libogg' / 'LICENSE.txt'),
    ('Chromium Embedded Framework', vendor / 'cef' / 'LICENSE.txt'),
    ('stb and stb_image_write', vendor / 'stb' / 'LICENSE.txt'),
    ('dr_flac', vendor / 'dr_flac' / 'LICENSE'),
    ('minimp4', vendor / 'minimp4' / 'LICENSE'),
    ('libwebp license', vendor / 'libwebp' / 'COPYING'),
    ('libwebp patent grant', vendor / 'libwebp' / 'PATENTS'),
    ('libwebp contributors', vendor / 'libwebp' / 'AUTHORS'),
    ('MinGW-w64 runtime', vendor / 'mingw-w64' / 'COPYING.runtime'),
)
for name, source in notices:
    notice = source.read_text(encoding='utf-8-sig').strip()
    readme_sections.append(f'### {name}\n\n```text\n{notice}\n```')

# The puff header opens with its redistribution notice.
puff_header = (vendor / 'puff' / 'puff.h').read_text(encoding='utf-8')
puff_notice, end, _ = puff_header.partition('*/')
if not end:
    raise ValueError('Missing puff license comment')
readme_sections.append(f'### puff\n\n```text\n{puff_notice}{end}\n```')

payloads = {
    'Floggfy.exe': (root / 'build' / 'Floggfy.exe').read_bytes(),
    'Floggfy.dll': (root / 'build' / 'version.dll').read_bytes(),
    'README.md': ('\n\n'.join(readme_sections) + '\n').encode('utf-8'),
    'SpotifyHistory.ini': (root / 'SpotifyHistory.ini').read_bytes(),
}
encoder = root / 'build/lame/libmp3lame.dll'
if encoder.is_file():
    notices = (encoder.parent / 'LAME-NOTICES.txt').read_text(encoding='utf-8')
    payloads['libmp3lame.dll'] = encoder.read_bytes()
    payloads['README.md'] += ('\n### Optional LAME encoder\n\n' + notices + '\n').encode('utf-8')
path = out / f'Floggfy-v{version}-Launcher-Windows-x64.zip'
reorganizer_path = out / f'Floggfy-Reorganizer-v{reorganizer_version}-Windows-x64.zip'
reorganizer_readme = (root / 'docs/releases/reorganizer-readme.md').read_text(encoding='utf-8')
reorganizer_payloads = {
    'Floggfy-Reorganizer.exe': (root / 'build/Floggfy-Reorganizer.exe').read_bytes(),
    'README.md': (reorganizer_readme.format(version=reorganizer_version).strip() + '\n\n' +
                  '\n\n'.join(readme_sections[1:]) + '\n').encode('utf-8'),
}


def write_zip(target, contents):
    with zipfile.ZipFile(target, 'w') as archive:
        for name, data in contents.items():
            info = zipfile.ZipInfo(name, package_date)
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = 0o100644 << 16
            archive.writestr(info, data)


# Build every output before replacing anything. Keep all previous files until
# the complete set is published so a failed replacement can be rolled back.
stage = Path(tempfile.mkdtemp(dir=out, prefix='.package-release-'))
keep_stage = False
outputs = ('version.dll', path.name, reorganizer_path.name)
previous = {}
installed = []
try:
    (stage / 'version.dll').write_bytes(payloads['Floggfy.dll'])
    write_zip(stage / path.name, payloads)
    write_zip(stage / reorganizer_path.name, reorganizer_payloads)
    for name in outputs:
        backup = stage / ('previous-' + name)
        try:
            shutil.copy2(out / name, backup)
            previous[name] = backup
        except FileNotFoundError:
            previous[name] = None
    try:
        for name in outputs:
            (stage / name).replace(out / name)
            installed.append(name)
    except OSError:
        failures = []
        for name in reversed(installed):
            try:
                if previous[name] is None:
                    (out / name).unlink()
                else:
                    previous[name].replace(out / name)
            except OSError as error:
                failures.append((name, error))
        if failures:
            keep_stage = True
            name, error = failures[0]
            raise RuntimeError(f'Could not restore {out / name}. Staging retained at {stage}') from error
        raise
finally:
    if not keep_stage:
        shutil.rmtree(stage)
for pattern in ('Floggfy-v*-Windows-x64.zip', 'Floggfy-Reorganizer-v*-Windows-x64.zip'):
    for old_archive in out.glob(pattern):
        if old_archive.name not in outputs:
            old_archive.unlink()
print('Automatic: version.dll')
print(f'Launcher: {path.name}')
print(f'Reorganizer: {reorganizer_path.name}')
