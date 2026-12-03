"""Player-data protection of the benchmark (scripts/benchmark/benchmark.py): the benchmark works on a fresh copy of its save in
its own marked folder, never touches a player's profile or saves, and does not delete through links or junctions."""
import hashlib
import os
import subprocess
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

from paths import ROOT

sys.path.insert(0, str(ROOT / 'launcher'))
sys.path.insert(0, str(ROOT.parent / 'scripts' / 'benchmark'))
import benchmark  # noqa: E402


def tree_hash(root):
    """Names and contents of everything below root (to prove a player's folder was not touched)."""
    h = hashlib.sha256()
    for p in sorted(Path(root).rglob('*')):
        h.update(str(p.relative_to(root)).encode())
        if p.is_file():
            h.update(p.read_bytes())
    return h.hexdigest()


def make_link(link, target):
    """A directory link without administrator rights: a junction on Windows, a symlink elsewhere."""
    if os.name == 'nt':
        subprocess.run(['cmd', '/c', 'mklink', '/J', str(link), str(target)], check=True, capture_output=True)
    else:
        os.symlink(target, link, target_is_directory=True)


def save_zip(path, entries):
    with zipfile.ZipFile(path, 'w') as z:
        for name, data in entries.items():
            z.writestr(name, data)
    return path


class Fixture(unittest.TestCase):
    def setUp(self):
        self.base = Path(tempfile.mkdtemp(prefix='iss-iso-'))
        # a player's profile with saves and backups, and a launcher user folder the benchmark must never use
        self.player = self.base / 'player-profile'
        for rel, data in (('savedata/1/CUSA00223/SAVE.bin', b'REAL SAVE'), ('savedata_backups/b1/SAVE.bin', b'BACKUP'), ('tlg.ini', b'upscaler=off\n')):
            (self.player / rel).parent.mkdir(parents=True, exist_ok=True)
            (self.player / rel).write_bytes(data)
        self.before = tree_hash(self.player)
        self.old_env = {k: os.environ.get(k) for k in ('ISS_USER_DIR', 'TLG_USER_DIR')}
        os.environ['ISS_USER_DIR'] = str(self.player)

    def tearDown(self):
        for k, v in self.old_env.items():
            os.environ.pop(k, None) if v is None else os.environ.__setitem__(k, v)

    def assertPlayerUntouched(self):
        self.assertEqual(self.before, tree_hash(self.player))


class WorkFolder(Fixture):
    def test_a_work_folder_inside_the_players_profile_is_refused(self):
        with self.assertRaises(SystemExit):
            benchmark.check_work_dir(self.player / 'bench')
        self.assertPlayerUntouched()

    def test_a_work_folder_that_contains_the_players_profile_is_refused(self):
        with self.assertRaises(SystemExit):
            benchmark.check_work_dir(self.base)
        self.assertPlayerUntouched()

    def test_the_players_profile_itself_is_refused(self):
        with self.assertRaises(SystemExit):
            benchmark.check_work_dir(self.player)

    def test_an_install_user_folder_is_protected_too(self):
        install = self.base / 'install'
        (install / 'user' / 'savedata').mkdir(parents=True)
        with self.assertRaises(SystemExit):
            benchmark.check_work_dir(install / 'user' / 'bench', install)

    def test_a_non_empty_unmarked_folder_is_refused_and_an_empty_one_is_marked(self):
        other = self.base / 'documents'
        other.mkdir()
        (other / 'thesis.txt').write_text('mine')
        with self.assertRaises(SystemExit):
            benchmark.check_work_dir(other)
        self.assertEqual((other / 'thesis.txt').read_text(), 'mine')
        fresh = self.base / 'bench-work'
        benchmark.check_work_dir(fresh)
        self.assertTrue((fresh / benchmark.WORK_MARKER).is_file())
        benchmark.check_work_dir(fresh)          # a marked folder can be reused

    def test_a_work_folder_reached_through_a_link_to_the_profile_is_refused(self):
        link = self.base / 'innocent-name'
        make_link(link, self.player)
        with self.assertRaises(SystemExit):
            benchmark.check_work_dir(link)
        self.assertPlayerUntouched()

    def test_a_user_folder_that_is_a_link_is_refused(self):
        work = self.base / 'w'
        benchmark.check_work_dir(work)
        make_link(work / 'user', self.player)
        with self.assertRaises(SystemExit):
            benchmark.check_work_dir(work)
        self.assertPlayerUntouched()


class Deletion(Fixture):
    def setUp(self):
        super().setUp()
        self.work = self.base / 'work'
        benchmark.check_work_dir(self.work)
        self.user = self.work / 'user'
        self.user.mkdir()

    def test_old_benchmark_saves_are_removed_and_a_fresh_copy_is_unpacked(self):
        (self.user / 'savedata' / '1').mkdir(parents=True)
        (self.user / 'savedata' / '1' / 'autosave.bin').write_bytes(b'old autosave')
        save = save_zip(self.base / 's.zip', {'savedata/1/CUSA00223/SAVE.bin': b'BENCH SAVE'})
        benchmark.prepare_user(self.user, save, False)
        self.assertFalse((self.user / 'savedata' / '1' / 'autosave.bin').exists())
        self.assertEqual((self.user / 'savedata' / '1' / 'CUSA00223' / 'SAVE.bin').read_bytes(), b'BENCH SAVE')
        self.assertPlayerUntouched()

    def test_a_junction_inside_the_savedata_is_never_followed_or_emptied(self):
        (self.user / 'savedata').mkdir()
        make_link(self.user / 'savedata' / 'player', self.player)
        save = save_zip(self.base / 's.zip', {'savedata/1/CUSA00223/SAVE.bin': b'x'})
        with self.assertRaises(SystemExit):
            benchmark.prepare_user(self.user, save, False)
        self.assertPlayerUntouched()

    def test_a_savedata_folder_that_is_itself_a_link_is_refused(self):
        make_link(self.user / 'savedata', self.player / 'savedata')
        save = save_zip(self.base / 's.zip', {'savedata/1/CUSA00223/SAVE.bin': b'x'})
        with self.assertRaises(SystemExit):
            benchmark.prepare_user(self.user, save, False)
        self.assertPlayerUntouched()

    def test_a_cold_run_only_empties_the_benchmarks_own_cache(self):
        (self.user / 'cache').mkdir()
        (self.user / 'cache' / 'jobs.bin').write_bytes(b'c')
        save = save_zip(self.base / 's.zip', {'savedata/1/CUSA00223/SAVE.bin': b'x'})
        benchmark.prepare_user(self.user, save, True)
        self.assertFalse((self.user / 'cache').exists())
        self.assertPlayerUntouched()

    def test_a_zip_entry_that_leaves_the_folder_is_refused(self):
        save = save_zip(self.base / 'evil.zip', {'savedata/../../escape.txt': b'x', 'savedata/1/CUSA00223/SAVE.bin': b'x'})
        with self.assertRaises(SystemExit):
            benchmark.prepare_user(self.user, save, False)
        self.assertFalse((self.base / 'escape.txt').exists())

    def test_the_save_file_itself_is_only_read(self):
        save = save_zip(self.base / 'personal.zip', {'savedata/1/CUSA00223/SAVE.bin': b'MY SAVE'})
        digest = benchmark.sha256_file(save)
        benchmark.prepare_user(self.user, save, False)
        benchmark.prepare_user(self.user, save, False)
        self.assertEqual(benchmark.sha256_file(save), digest)


class SaveIdentityAndInstall(Fixture):
    def test_the_benchmarks_own_save_is_standard_and_any_other_is_custom(self):
        if benchmark.STANDARD_SAVE.is_file():
            self.assertEqual(benchmark.save_identity(benchmark.STANDARD_SAVE)[0], 'standard')
        kind, digest = benchmark.save_identity(save_zip(self.base / 'mine.zip', {'savedata/1/CUSA00223/SAVE.bin': b'MINE'}))
        self.assertEqual(kind, 'custom')
        self.assertEqual(len(digest), 64)

    def test_a_renamed_copy_of_the_standard_save_is_still_standard(self):
        if not benchmark.STANDARD_SAVE.is_file():
            self.skipTest('no bundled save')
        copy = self.base / 'renamed.zip'
        copy.write_bytes(benchmark.STANDARD_SAVE.read_bytes())
        self.assertEqual(benchmark.save_identity(copy)[0], 'standard')

    def test_the_bundled_save_holds_only_savedata_entries(self):
        if not benchmark.STANDARD_SAVE.is_file():
            self.skipTest('no bundled save')
        with zipfile.ZipFile(benchmark.STANDARD_SAVE) as z:
            names = z.namelist()
        self.assertTrue(names)
        self.assertTrue(all(n.startswith(('savedata/', 'CUSA')) and '..' not in n for n in names), names[:5])

    def test_the_protected_list_names_the_profile_in_the_environment(self):
        self.assertIn(os.path.normcase(str(self.player.resolve())), [os.path.normcase(str(p)) for p in benchmark.protected_dirs()])

    def test_the_marker_names_are_distinct(self):
        self.assertNotEqual(benchmark.WORK_MARKER, benchmark.INSTALL_MARKER)


if __name__ == '__main__':
    unittest.main()
