"""The pre-publication package privacy scan: synthetic archives only (no real personal data in this file)."""
import importlib.util
import io
import tarfile
import tempfile
import unittest
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
SCAN = HERE.parent.parent / '.github' / 'scripts' / 'package_privacy_scan.py'
spec = importlib.util.spec_from_file_location('package_privacy_scan', SCAN)
scan = importlib.util.module_from_spec(spec)
spec.loader.exec_module(scan)


def make_zip(files):
    path = Path(tempfile.mkdtemp()) / 'pkg.zip'
    with zipfile.ZipFile(path, 'w') as z:
        for name, data in files.items():
            z.writestr(name, data)
    return str(path)


class PrivacyScan(unittest.TestCase):
    def kinds(self, path, terms=None):
        return {f[0] for f in scan.scan_archive(path, terms or [])}

    def test_clean_package_with_ci_paths_passes(self):
        z = make_zip({'a/readme.txt': b'see C:\\Users\\runneradmin\\build and /home/runner/work/x/ for CI',
                      'a/tool.exe': b'MZ' + b'\x00' * 8 + b'C:\\Users\\Default\\x'})
        self.assertEqual(self.kinds(z), set())

    def test_personal_home_paths_are_found_in_text_binaries_and_utf16(self):
        user = 'Jane'
        z = make_zip({'a/t.txt': ('C:\\Users\\%s\\Desktop\\src\\a.c' % user).encode(),
                      'a/b.exe': b'MZ\x00' + ('/Users/%s/dev/x.cpp' % user).encode(),
                      'a/w.dll': b'MZ\x00\x00' + ('C:\\Users\\%s\\x' % user).encode('utf-16-le')})
        found = scan.scan_archive(z, [])
        self.assertTrue({'windows-user-path', 'posix-home-path', 'utf16:windows-user-path'} <= {f[0] for f in found})

    def test_findings_never_contain_the_matched_text(self):
        z = make_zip({'a/t.txt': b'C:\\Users\\Zelda\\Desktop\\x'})
        for finding in scan.scan_archive(z, []):
            self.assertNotIn('Zelda', ' '.join(map(str, finding)))

    def test_webhooks_credentials_and_personal_files_are_found(self):
        fake = 'ghp_' + 'A' * 36
        z = make_zip({'a/c.txt': ('https://discord.com/api/webhooks/123456789/' + 'x' * 30 + ' ' + fake).encode(),
                      'a/user/savedata/1/x.bin': b'0', 'a/run.log': b'0'})
        self.assertTrue({'discord-webhook', 'credential', 'personal-file-name'} <= self.kinds(z))
        # a source module that merely shares a data folder's name is not a personal file
        self.assertEqual(self.kinds(make_zip({'a/launcher/trophies.py': b'x = 1', 'a/launcher/savedata.py': b'x = 1'})), set())

    def test_extra_denylist_terms_are_case_insensitive_and_nested_zips_are_scanned(self):
        inner = io.BytesIO()
        with zipfile.ZipFile(inner, 'w') as zi:
            zi.writestr('x.txt', b'owner NAME here')
        z = make_zip({'a/inner.zip': inner.getvalue()})
        self.assertIn('extra-denylist', self.kinds(z, [b'name here']))

    def test_third_party_shared_libraries_are_exempt_narrowly_and_our_binaries_are_not(self):
        # Verified upstream false positives only: bundled Qt/Python libraries carry PEM header literals, Qt build paths and doc example paths.
        text = b'/home/someone/x/ C:\\Users\\Jane\\x -----BEGIN PRIVATE KEY-----'
        theirs = make_zip({'a/_internal/libQt6Core.so.6': text, 'a/_internal/libQt6Quick.so.6': text,
                           'a/_internal/libpython3.12.so.1.0': text, 'a/_internal/base_library.zip': text})
        self.assertEqual(self.kinds(theirs), set())
        for name in ('a/out/tlg-probe', 'a/inFAMOUS Second Son', 'a/out/lib/libfoo.so.1', 'a/_internal/libother.so.1'):
            self.assertTrue({'posix-home-path', 'windows-user-path', 'credential'} <= self.kinds(make_zip({name: text})), name)
        # personal terms are never exempt, even inside a third-party library
        self.assertIn('extra-denylist', self.kinds(make_zip({'a/_internal/libQt6Core.so.6': b'x jane-private y'}), [b'jane-private']))
    def test_tar_gz_is_scanned(self):
        path = Path(tempfile.mkdtemp()) / 'pkg.tar.gz'
        with tarfile.open(path, 'w:gz') as tf:
            data = b'/home/someone/project/file.c'
            info = tarfile.TarInfo('a/s.txt')
            info.size = len(data)
            tf.addfile(info, io.BytesIO(data))
        self.assertIn('posix-home-path', self.kinds(str(path)))


if __name__ == '__main__':
    unittest.main()