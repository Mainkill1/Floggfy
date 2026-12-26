"""Exercise package failures without modifying the real release files."""
from datetime import datetime, timedelta, timezone
from pathlib import Path
import os
import runpy
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
import zipfile


class PackageReleaseTests(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.root = Path(scratch.name).resolve()
        source = Path(__file__).resolve().parents[1]
        self.script = self.root / 'package-release.py'
        shutil.copyfile(source / self.script.name, self.script)
        for name in ('LICENSE', 'SpotifyHistory.ini', 'VERSION', 'native/reorganizer/VERSION'):
            target = self.root / name
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(source / name, target)
        for name in ('launcher-readme.md', 'reorganizer-readme.md'):
            template = Path('docs/releases') / name
            (self.root / template.parent).mkdir(parents=True, exist_ok=True)
            shutil.copyfile(source / template, self.root / template)
        shutil.copytree(source / 'native/vendor', self.root / 'native/vendor')

        self.build = self.root / 'build'
        self.build.mkdir()
        (self.build / 'version.dll').write_bytes(b'new build')
        (self.build / 'Floggfy.exe').write_bytes(b'new launcher')
        (self.build / 'Floggfy-Reorganizer.exe').write_bytes(b'new reorganizer')
        self.dist = self.root / 'dist'
        self.dist.mkdir()
        self.dll = self.dist / 'version.dll'
        self.version = (self.root / 'VERSION').read_text(encoding='ascii').strip()
        self.reorganizer_version = (self.root / 'native/reorganizer/VERSION').read_text(encoding='ascii').strip()
        self.archive = self.dist / f'Floggfy-v{self.version}-Launcher-Windows-x64.zip'
        self.reorganizer = self.dist / f'Floggfy-Reorganizer-v{self.reorganizer_version}-Windows-x64.zip'
        self.old_files = {
            self.archive.name: b'previous same-version launcher archive',
            'Floggfy-v1.3-Launcher-Windows-x64.zip': b'previous launcher archive',
            self.dll.name: b'previous packaged dll',
            self.reorganizer.name: b'previous reorganizer archive',
            f'Floggfy-v{self.version}-Reorganizer-Windows-x64.zip': b'legacy reorganizer archive',
        }
        for name, contents in self.old_files.items():
            (self.dist / name).write_bytes(contents)

    def assert_previous_files_preserved(self):
        self.assertEqual({path.name for path in self.dist.iterdir()}, self.old_files.keys())
        for name, contents in self.old_files.items():
            self.assertEqual((self.dist / name).read_bytes(), contents, name)

    def run_with_blocked_replacements(self, *destinations):
        real_replace = os.replace
        blocked_destinations = iter(destinations)
        blocked = next(blocked_destinations)

        def replace(source, target):
            nonlocal blocked
            if Path(target) == blocked:
                blocked = next(blocked_destinations, None)
                raise PermissionError(f'injected sharing violation at {target}')
            return real_replace(source, target)

        with patch.object(os, 'replace', replace), patch.object(sys, 'argv', [str(self.script)]):
            runpy.run_path(str(self.script), run_name='__main__')

    def test_missing_build_input_preserves_previous_release(self):
        (self.build / 'Floggfy.exe').unlink()
        result = subprocess.run([sys.executable, str(self.script)], capture_output=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(b'Floggfy.exe', result.stderr)
        self.assert_previous_files_preserved()

    def test_archives_share_the_current_package_date_by_default(self):
        environment = os.environ.copy()
        environment.pop('SOURCE_DATE_EPOCH', None)
        earliest = datetime.now(timezone.utc).replace(tzinfo=None) - timedelta(seconds=2)
        subprocess.run([sys.executable, str(self.script)], check=True, capture_output=True,
                       env=environment)
        latest = datetime.now(timezone.utc).replace(tzinfo=None)
        dates = set()
        for path in (self.archive, self.reorganizer):
            with zipfile.ZipFile(path) as archive:
                for member in archive.infolist():
                    date = datetime(*member.date_time)
                    self.assertLessEqual(earliest, date, member.filename)
                    self.assertLessEqual(date, latest, member.filename)
                    dates.add(member.date_time)
        self.assertEqual(len(dates), 1)

    def test_archives_honor_the_release_epoch_in_utc(self):
        environment = dict(os.environ, SOURCE_DATE_EPOCH='1704067205', TZ='America/Los_Angeles')
        subprocess.run([sys.executable, str(self.script)], check=True, capture_output=True,
                       env=environment)
        for path in (self.archive, self.reorganizer):
            with zipfile.ZipFile(path) as archive:
                for member in archive.infolist():
                    self.assertEqual(member.date_time, (2024, 1, 1, 0, 0, 4), member.filename)

    def test_launcher_archive_contains_only_binaries_readme_and_ini(self):
        subprocess.run([sys.executable, str(self.script)], check=True, capture_output=True)
        with zipfile.ZipFile(self.archive) as archive:
            self.assertCountEqual(archive.namelist(), (
                'Floggfy.exe', 'Floggfy.dll', 'README.md', 'SpotifyHistory.ini',
            ))
            self.assertIsNone(archive.testzip())
            self.assertEqual(archive.read('Floggfy.exe'), b'new launcher')
            self.assertEqual(archive.read('Floggfy.dll'), b'new build')
            self.assertEqual(archive.read('SpotifyHistory.ini'), (self.root / 'SpotifyHistory.ini').read_bytes())
            readme = archive.read('README.md').decode('utf-8')
            for text in (f'Floggfy {self.version}', 'Spotify 1.3.9.2055', 'Spotify.exe', '%APPDATA%\\Spotify',
                         'Rafiuth/Soggfy', '## Licenses and notices'):
                self.assertIn(text, readme)
            self.assertIn((self.root / 'LICENSE').read_text(encoding='utf-8').strip(), readme)
            vendor = self.root / 'native' / 'vendor'
            for name in (
                'soggfy/LICENSE.txt', 'minhook/LICENSE.txt', 'libogg/LICENSE.txt',
                'cef/LICENSE.txt', 'stb/LICENSE.txt', 'minimp4/LICENSE',
                'libwebp/COPYING', 'libwebp/PATENTS', 'libwebp/AUTHORS', 'mingw-w64/COPYING.runtime',
            ):
                self.assertIn((vendor / name).read_text(encoding='utf-8-sig').strip(), readme, name)
            puff_notice = (vendor / 'puff/puff.h').read_text(encoding='utf-8').split('*/', 1)[0]
            self.assertIn(puff_notice, readme)
        self.assertEqual(self.dll.read_bytes(), b'new build')

    def test_optional_encoder_is_separate_and_includes_its_notices(self):
        encoder=self.build/'lame';encoder.mkdir()
        (encoder/'libmp3lame.dll').write_bytes(b'encoder DLL')
        (encoder/'LAME-NOTICES.txt').write_text('Original LAME and FFT notices')
        subprocess.run([sys.executable,str(self.script)],check=True,capture_output=True)
        with zipfile.ZipFile(self.archive) as archive:
            self.assertEqual(archive.read('libmp3lame.dll'),b'encoder DLL')
            self.assertIn('Original LAME and FFT notices',archive.read('README.md').decode())
        with zipfile.ZipFile(self.reorganizer) as archive:
            self.assertNotIn('Original LAME and FFT notices',archive.read('README.md').decode())

    def test_encoder_without_notices_preserves_previous_release(self):
        encoder=self.build/'lame';encoder.mkdir()
        (encoder/'libmp3lame.dll').write_bytes(b'encoder DLL')
        result=subprocess.run([sys.executable,str(self.script)],capture_output=True)
        self.assertNotEqual(result.returncode,0)
        self.assert_previous_files_preserved()

    def test_failed_dll_replacement_preserves_previous_release(self):
        with self.assertRaisesRegex(PermissionError, 'injected sharing violation'):
            self.run_with_blocked_replacements(self.dll)
        self.assert_previous_files_preserved()

    def test_missing_reorganizer_preserves_previous_release(self):
        (self.build / 'Floggfy-Reorganizer.exe').unlink()
        result = subprocess.run([sys.executable, str(self.script)], capture_output=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(b'Floggfy-Reorganizer.exe', result.stderr)
        self.assert_previous_files_preserved()

    def test_reorganizer_archive_contains_exe_and_readme_notices(self):
        subprocess.run([sys.executable, str(self.script)], check=True, capture_output=True)
        with zipfile.ZipFile(self.reorganizer) as archive:
            self.assertCountEqual(archive.namelist(), ('Floggfy-Reorganizer.exe', 'README.md'))
            self.assertIsNone(archive.testzip())
            self.assertEqual(archive.read('Floggfy-Reorganizer.exe'), b'new reorganizer')
            readme = archive.read('README.md').decode('utf-8')
            for text in (f'Floggfy Reorganizer {self.reorganizer_version}', 'Reorganize library',
                         'Mainkill1', '## Licenses and notices'):
                self.assertIn(text, readme)
            self.assertIn((self.root / 'LICENSE').read_text(encoding='utf-8').strip(), readme)

    def test_launcher_release_label_leaves_reorganizer_version_independent(self):
        tool_version = self.root / 'native/reorganizer/VERSION'
        tool_version.write_text('9.8\n', encoding='ascii')
        label = '1.5.1-RC2'
        subprocess.run([sys.executable, str(self.script), '--version', label],
                       check=True, capture_output=True)
        launcher = self.dist / 'Floggfy-v1.5.1-RC2-Launcher-Windows-x64.zip'
        reorganizer = self.dist / 'Floggfy-Reorganizer-v9.8-Windows-x64.zip'
        self.assertEqual({path.name for path in self.dist.iterdir()},
                         {self.dll.name, launcher.name, reorganizer.name})
        with zipfile.ZipFile(launcher) as archive:
            self.assertIn('Floggfy 1.5.1-RC2', archive.read('README.md').decode('utf-8').splitlines()[0])
        with zipfile.ZipFile(reorganizer) as archive:
            self.assertIn('Floggfy Reorganizer 9.8', archive.read('README.md').decode('utf-8').splitlines()[0])

    def test_failed_reorganizer_replacement_restores_previous_release(self):
        with self.assertRaisesRegex(PermissionError, 'injected sharing violation'):
            self.run_with_blocked_replacements(self.reorganizer)
        self.assert_previous_files_preserved()

    def test_failed_archive_replacement_restores_previous_dll(self):
        with self.assertRaisesRegex(PermissionError, 'injected sharing violation'):
            self.run_with_blocked_replacements(self.archive)
        self.assert_previous_files_preserved()

    def test_failed_archive_replacement_removes_new_dll(self):
        self.dll.unlink()
        del self.old_files[self.dll.name]
        with self.assertRaisesRegex(PermissionError, 'injected sharing violation'):
            self.run_with_blocked_replacements(self.archive)
        self.assert_previous_files_preserved()

    def test_failed_dll_rollback_keeps_the_previous_dll_recoverable(self):
        with self.assertRaisesRegex(RuntimeError, 'Could not restore') as error:
            self.run_with_blocked_replacements(self.archive, self.dll)
        (staging,) = (path for path in self.dist.iterdir() if path.is_dir())
        self.assertIn(str(staging), str(error.exception))
        self.assertIn(self.old_files[self.dll.name], (path.read_bytes() for path in staging.iterdir()))
        self.assertEqual(self.archive.read_bytes(), self.old_files[self.archive.name])


if __name__ == '__main__':
    unittest.main()
