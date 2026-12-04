# SPDX-License-Identifier: GPL-2.0-or-later
import importlib.util
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

MODULE = Path(__file__).resolve().parents[1] / 'launcher' / 'ini_atomic.py'
spec = importlib.util.spec_from_file_location('ini_atomic', MODULE)
ini = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ini)


class Preservation(unittest.TestCase):
    def test_unknown_keys_and_repeated_save(self):
        first = ini.merge('renderer=2\nadv_gpu=7\nvsync=0\n', {'vsync': '1'})
        self.assertIn('renderer=2\n', first)
        self.assertIn('adv_gpu=7\n', first)
        self.assertEqual(ini.merge(first, {'vsync': '1'}), first)

    def test_last_duplicate_wins_both_owned_and_unknown(self):
        result = ini.merge('renderer=1\nrenderer=2\nvsync=0\nvsync=1\n', {'vsync': '0'})
        self.assertEqual(result.count('renderer='), 1)
        self.assertIn('renderer=2\n', result)
        self.assertEqual(result.count('vsync='), 1)

    def test_remove_resets_to_default(self):
        self.assertNotIn('bp01=', ini.merge('bp01=1\nbp01=0\n', {'bp01': None}))

    def test_bom_whitespace_comments_and_long_values(self):
        text = '\ufeff# comment\r\n; comment\r\n renderer =2\r\nfuture=' + 'x'*20000 + '\r\n'
        result = ini.merge(text, {'vsync': '1'})
        self.assertIn('# comment\n; comment\n', result)
        self.assertIn('renderer=2\n', result)
        self.assertIn('future=' + 'x'*20000 + '\n', result)

    def test_launcher_to_game_to_launcher(self):
        launcher = ini.merge('', {'renderer': 2, 'adv_gpu': 7, 'vsync': 0})
        game = ini.merge(launcher, {'vsync': 1})
        again = ini.merge(game, {'adv_gpu': 8})
        self.assertIn('renderer=2\n', again)
        self.assertIn('vsync=1\n', again)
        self.assertIn('adv_gpu=8\n', again)

    def test_multiline_update_rejected(self):
        with self.assertRaises(ValueError):
            ini.merge('renderer=2\n', {'foo': 'x\nrenderer=1'})

    def test_writer_reads_current_file_not_stale_copy(self):
        with tempfile.TemporaryDirectory() as d:
            p = Path(d)/'tlg.ini'
            ini.write_ini(p, {'adv_a': 1})
            ini.write_ini(p, {'adv_b': 2})
            self.assertIn('adv_a=1\n', p.read_text())
            self.assertIn('adv_b=2\n', p.read_text())

    def test_failed_replace_retains_original_and_cleans_only_own_temp(self):
        with tempfile.TemporaryDirectory() as d:
            p = Path(d)/'tlg.ini'
            p.write_bytes(b'renderer=2\n')
            unrelated = Path(d)/'tlg.ini.tmp.retained-evidence'
            unrelated.write_text('retain')
            with patch.object(ini, 'replace_file', side_effect=OSError('injected')):
                with self.assertRaises(OSError):
                    ini.write_ini(p, {'renderer': 1})
            self.assertEqual(p.read_bytes(), b'renderer=2\n')
            self.assertEqual(list(Path(d).glob('*.tmp.*')), [unrelated])

    def test_read_error_does_not_truncate(self):
        with tempfile.TemporaryDirectory() as d:
            p = Path(d)/'tlg.ini'
            p.write_bytes(b'unknown=\xff\n')
            with self.assertRaises(UnicodeDecodeError):
                ini.write_ini(p, {'vsync': 1})
            self.assertEqual(p.read_bytes(), b'unknown=\xff\n')

    def test_failed_flush_preserves_original(self):
        with tempfile.TemporaryDirectory() as d:
            p = Path(d)/'tlg.ini'
            p.write_bytes(b'renderer=2\n')
            with patch.object(ini.os, 'fsync', side_effect=OSError('injected flush failure')):
                with self.assertRaises(OSError):
                    ini.write_ini(p, {'vsync': 1})
            self.assertEqual(p.read_bytes(), b'renderer=2\n')
            self.assertEqual(list(Path(d).glob('*.tmp.*')), [])

    def test_unchanged_write_is_skipped(self):
        with tempfile.TemporaryDirectory() as d:
            p = Path(d)/'tlg.ini'
            ini.write_ini(p, {'renderer': 2})
            with patch.object(ini, 'replace_file', side_effect=AssertionError('redundant replace')):
                ini.write_ini(p, {'renderer': 2})


class LaunchUpdate(unittest.TestCase):
    """N2 (Claude): the launch-time writer (infamous_run.update_ini, every Play/--play) cooperates too."""

    def test_update_ini_uses_the_cooperating_writer(self):
        import sys
        sys.path.insert(0, str(MODULE.parent))
        try:
            import infamous_run
        finally:
            sys.path.remove(str(MODULE.parent))
        with tempfile.TemporaryDirectory() as d:
            p = Path(d)/'tlg.ini'
            p.write_text('# keep\nrenderer=2\nvsync=1\nvsync=0\nadv_gpu=7\n', encoding='utf-8')
            calls = []
            real = ini.write_ini
            with patch('backports_table.write_ini', side_effect=lambda path, values: (calls.append(values), real(path, values))):
                infamous_run.update_ini(p, {'display_mode': 'borderless', 'vsync': 1, 'show_fps': 0})
            self.assertEqual(calls, [{'display_mode': 'borderless', 'vsync': 1, 'show_fps': 0}])
            text = p.read_text(encoding='utf-8')
            for line in ('# keep\n', 'renderer=2\n', 'adv_gpu=7\n', 'display_mode=borderless\n', 'show_fps=0\n'):
                self.assertIn(line, text)
            self.assertEqual(text.count('vsync='), 1)
            self.assertIn('vsync=1\n', text)
            self.assertTrue((Path(d)/'tlg.ini.write-lock').exists())


if __name__ == '__main__':
    unittest.main()
