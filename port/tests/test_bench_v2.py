"""Renderer v2 additions to the benchmark (scripts/benchmark/benchmark.py, checkpoints.py)."""
import csv
import sys
import tempfile
import time
import unittest
from pathlib import Path

from paths import ROOT

sys.path.insert(0, str(ROOT / 'launcher'))
sys.path.insert(0, str(ROOT.parent / 'scripts' / 'benchmark'))
import benchmark  # noqa: E402
import checkpoints  # noqa: E402


class StartFinishLines(unittest.TestCase):
    def test_classic_lines_without_a_clock_still_match(self):
        m = benchmark.START.search('Runtime: pad replay started at flip 1234\n')
        self.assertEqual((m.group(1), m.group(2)), ('1234', None))

    def test_lines_carry_the_wall_clock(self):
        m = benchmark.START.search('Runtime: pad replay started at flip 99 (unix_ms 1796161556960)\n')
        self.assertEqual((m.group(1), m.group(2)), ('99', '1796161556960'))
        m = benchmark.FINISH.search('Runtime: pad replay finished at flip 5000 (unix_ms 1796161656960)\n')
        self.assertEqual((m.group(1), m.group(2)), ('5000', '1796161656960'))


class V2FrameLog(unittest.TestCase):
    def write(self, rows, tail=''):
        d = Path(tempfile.mkdtemp(prefix='iss-bench-v2-'))
        p = d / 'frames.csv'
        with open(p, 'w', newline='') as f:
            f.write('frame,unix_ms,t_us,interval_us,mark,file_opens\n')
            for r in rows:
                f.write(','.join(map(str, r)) + '\n')
            f.write(tail)
        return p

    def test_rows_inside_the_route_only(self):
        rows = [(i, 1000 + i * 33, i * 33000, 33000 + (i % 3) * 1000, 0, 0) for i in range(100)]
        p = self.write(rows)
        out, last = benchmark.v2_intervals(p, 1000 + 10 * 33, 1000 + 60 * 33)
        self.assertEqual(len(out), 50)             # rows 11..60: after the start stamp, up to the finish stamp
        self.assertEqual(last, 1000 + 99 * 33)
        self.assertAlmostEqual(out[0], 33.0 + (11 % 3), places=3)   # microseconds -> milliseconds

    def test_a_row_cut_by_the_exit_is_skipped(self):
        p = self.write([(1, 1100, 1, 16000, 0, 0), (2, 1116, 2, 17000, 0, 0)], tail='3,11')
        out, last = benchmark.v2_intervals(p, 1000, 5000)
        self.assertEqual(out, [16.0, 17.0])
        self.assertEqual(last, 1116)

    def test_metrics_of_the_cut_rows(self):
        out = [16.7] * 590 + [50.0] * 10
        m = benchmark.metrics(out, 0)
        self.assertEqual(m['frames'], 600)
        self.assertEqual(m['stutters_50ms'], 0)    # exactly 50.0 is not over 50


class Checkpoints(unittest.TestCase):
    def test_png_screenshots_become_checkpoints_in_time_order(self):
        try:
            from PIL import Image
        except ImportError:
            self.skipTest('Pillow not installed (the benchmark skips picture checks without it too)')
        user, dst = Path(tempfile.mkdtemp(prefix='iss-user-')), Path(tempfile.mkdtemp(prefix='iss-cp-'))
        src = user / 'gpu-14'
        src.mkdir()
        old = src / 'CUSA00223_game_old.png'
        Image.new('RGB', (64, 36), (200, 0, 0)).save(old)
        since = time.time()
        time.sleep(0.05)
        for i, colour in enumerate(((0, 255, 0), (0, 0, 255))):
            Image.new('RGB', (64, 36), colour).save(src / f'CUSA00223_game_{i}.png')
            time.sleep(0.05)
        names = checkpoints.collect_png(user, dst, since=since)
        self.assertEqual(names, ['checkpoint-00.png', 'checkpoint-01.png'])   # the older picture is not a checkpoint
        self.assertEqual(Image.open(dst / 'checkpoint-00.png').getpixel((1, 1)), (0, 255, 0))
        self.assertTrue((dst / 'sheet.jpg').exists())

    def test_without_a_folder_nothing_happens(self):
        self.assertEqual(checkpoints.collect_png(Path(tempfile.gettempdir()) / 'no-such-folder-iss', Path(tempfile.gettempdir()) / 'x'), [])


class Launcher(unittest.TestCase):
    def test_the_locked_gpu_switches_exist_even_in_this_launcher(self):
        self.assertIn('ISS_ASYNC_SHADERS', benchmark.LOCKED_GPU_ENV)

    def test_v2_environment_comes_from_the_launcher(self):
        env = benchmark.LAUNCHER.renderer_v2_env(dict(benchmark.LAUNCHER.DEFAULT_SETTINGS, game_dir='X:/game/CUSA00223'))
        self.assertEqual(env['ISS_GAME_DIR'], 'X:/game/CUSA00223')
        self.assertIn(env['ISS_NATIVE_PASSES'], ('0', '1'))

class InstallLog(unittest.TestCase):
    def test_the_game_log_of_a_packaged_build_is_the_newest_one_written_during_the_run(self):
        install = Path(tempfile.mkdtemp(prefix='iss-install-'))
        logs = install / 'out' / 'logs'
        logs.mkdir(parents=True)
        (logs / 'run-20260101-000000.log').write_text('old run')
        since = time.time()
        time.sleep(0.05)
        (logs / 'run-20261201-120000.log').write_text('this run')
        self.assertEqual(benchmark.latest_game_log(install, since).read_text(), 'this run')
        self.assertIsNone(benchmark.latest_game_log(install, time.time() + 100))
        self.assertIsNone(benchmark.latest_game_log(Path(tempfile.mkdtemp()), 0))

class ProcessSpecificCleanup(unittest.TestCase):
    def test_only_the_process_with_this_runs_image_path_is_selected(self):
        ours = r'C:\bench\install\out\tlg-probe-v2.exe'
        paths = {10: ours, 11: r'C:\other install\out\tlg-probe-v2.exe', 12: r'D:\apps\player\out\tlg-probe-v2.exe', 13: None}
        procs = [(pid, 'tlg-probe-v2.exe') for pid in paths]
        self.assertEqual(benchmark.select_game_pids(procs, paths.get, [ours]), [10])

    def test_paths_are_compared_without_case_or_dot_segments(self):
        procs = [(1, 'tlg-probe-v2.exe')]
        self.assertEqual(benchmark.select_game_pids(procs, lambda pid: r'c:\Bench\Install\.\OUT\TLG-probe-v2.exe',
                                                    [r'C:\bench\install\out\tlg-probe-v2.exe']) if benchmark.WIN else [1], [1])

    def test_nothing_is_ended_by_image_name(self):
        text = (Path(benchmark.__file__)).read_text(encoding='utf-8')
        for forbidden in ('taskkill', 'pkill', "'/IM'", '/F /IM'):
            self.assertNotIn(forbidden, text)

    def test_without_a_known_executable_no_process_is_selected(self):
        benchmark.GAME_EXES = []
        self.assertEqual(benchmark.game_pids(), [])

if __name__ == '__main__':
    unittest.main()


class GpuProfile(unittest.TestCase):
    def test_level_one_is_the_runner_default_and_not_a_diagnostic(self):
        self.assertEqual(benchmark.detect_diagnostics({'ISS_GPU_PROFILE': '1'}), [])
        self.assertEqual(benchmark.detect_diagnostics({'ISS_GPU_PROFILE': '0'}), [])
        self.assertEqual(benchmark.detect_diagnostics({'ISS_GPU_PROFILE': '4'}), ['ISS_GPU_PROFILE'])

