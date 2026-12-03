"""Release ZIP layout: one top folder like every upstream package (the updater and the CI smoke test rely on it)."""
import importlib.util
import sys
import unittest
from pathlib import Path

PACKAGING = Path(__file__).resolve().parent.parent / 'packaging'
sys.path.insert(0, str(PACKAGING))


def load(name):
    spec = importlib.util.spec_from_file_location(name, PACKAGING / (name + '.py'))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


class ZipLayout(unittest.TestCase):
    def test_members_are_archived_under_the_stage_folder(self):
        make = load('make_release_zip')
        stage = Path('out/stage/infamous-windows-x86_64')
        self.assertEqual(make.archive_name(stage, stage / 'inFAMOUS Second Son.exe'), 'infamous-windows-x86_64/inFAMOUS Second Son.exe')
        self.assertEqual(make.archive_name(stage, stage / '_internal' / 'a' / 'b.png'), 'infamous-windows-x86_64/_internal/a/b.png')

    def test_validator_strips_exactly_one_top_folder_and_accepts_flat_archives(self):
        validate = load('validate_release')
        self.assertEqual(validate.package_root_prefix(['p/LICENSE', 'p/out/x.exe', 'p/package-files.json']), 'p/')
        self.assertEqual(validate.package_root_prefix(['LICENSE', 'out/x.exe', 'package-files.json']), '')
        self.assertEqual(validate.package_root_prefix(['LICENSE', 'p/x']), '')
        self.assertEqual(validate.package_root_prefix(['a/x', 'b/y']), '')
        self.assertEqual(validate.package_root_prefix([]), '')


if __name__ == '__main__':
    unittest.main()