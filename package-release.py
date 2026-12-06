#!/usr/bin/env python3
"""Package the automatic DLL and the separate launcher ZIP."""
import argparse
from pathlib import Path
import shutil
import tempfile
import zipfile

parser = argparse.ArgumentParser()
parser.add_argument('--version', default=Path(__file__).with_name('VERSION').read_text(encoding='ascii').strip())
version = parser.parse_args().version
if not version or any(c not in '0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ.-' for c in version):
    parser.error('version must contain only ASCII letters, digits, dots and hyphens')
root = Path(__file__).resolve().parent
out = root / 'dist'
out.mkdir(exist_ok=True)
vendor = root / 'native' / 'vendor'

readme = (root / 'docs' / 'releases' / 'launcher-readme.md').read_text(encoding='utf-8')
readme_sections = [readme.format(version=version).strip(), '## Licenses and notices']
notices = (
    ('Floggfy', root / 'LICENSE'),
    ('Soggfy', vendor / 'soggfy' / 'LICENSE.txt'),
    ('MinHook', vendor / 'minhook' / 'LICENSE.txt'),
    ('libogg', vendor / 'libogg' / 'LICENSE.txt'),
    ('Chromium Embedded Framework', vendor / 'cef' / 'LICENSE.txt'),
    ('stb and stb_image_write', vendor / 'stb' / 'LICENSE.txt'),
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
path = out / f'Floggfy-v{version}-Launcher-Windows-x64.zip'
# Complete both outputs before replacing or removing any published files.
stage = Path(tempfile.mkdtemp(dir=out, prefix='.package-release-'))
keep_stage = False
try:
    dll = stage / 'version.dll'
    dll.write_bytes(payloads['Floggfy.dll'])
    archive_path = stage / path.name
    with zipfile.ZipFile(archive_path, 'w') as archive:
        for name, data in payloads.items():
            info = zipfile.ZipInfo(name, (1980, 1, 1, 0, 0, 0))
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = 0o100644 << 16
            archive.writestr(info, data)
    published_dll = out / dll.name
    previous_dll = stage / 'previous-version.dll'
    try:
        shutil.copy2(published_dll, previous_dll)
    except FileNotFoundError:
        previous_dll = None

    dll.replace(published_dll)
    try:
        archive_path.replace(path)
    except OSError:
        try:
            if previous_dll is None:
                published_dll.unlink()
            else:
                previous_dll.replace(published_dll)
        except OSError as error:
            keep_stage = True
            raise RuntimeError(
                f'Could not restore {published_dll}. Staging retained at {stage}'
            ) from error
        raise
finally:
    if not keep_stage:
        shutil.rmtree(stage)
for old_archive in out.glob('Floggfy-v*-Windows-x64.zip'):
    if old_archive != path:
        old_archive.unlink()
print('Automatic: version.dll')
print(f'Launcher: {path.name}')
