"""Frame-rate configurations, effective-setting verification and the extended report of the benchmark runner."""
import contextlib
import csv
import io
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace

from paths import ROOT

sys.path.insert(0, str(ROOT / 'launcher'))
sys.path.insert(0, str(ROOT.parent / 'scripts' / 'benchmark'))
import benchmark  # noqa: E402

LOG_UNCAPPED = '''Build: 7398060+x+pr928bench (built Dec  1 2026 15:07:46); game CUSA00223 01.07; threads inherit
GPU: renderer v2 (gpu_v2)
Window: Windowed
PRESENT_MODE requested: Immediate
VIDEOOUT fps_limit=0 (menu)
Runtime: pad record/replay on game frames (4167 us per frame)
Runtime: pad replay started at flip 10 (unix_ms 1796161556960)
'''


def log_with(engine_us=4167, limit=0, source='menu', present='Immediate', sim=False):
    text = LOG_UNCAPPED.replace('4167', str(engine_us)).replace('fps_limit=0 (menu)', f'fps_limit={limit} ({source})').replace('Immediate', present)
    return text.replace(f'{engine_us} us per frame)', f'{engine_us} us per frame, game-time clock: min(real frame interval, step))') if sim else text


class Configurations(unittest.TestCase):
    def test_every_configuration_keeps_the_engine_rate_and_only_the_limiter_differs(self):
        self.assertEqual({c['engine_fps'] for c in benchmark.FPS_CONFIGS.values()}, {60})     # no engine-rate patch
        self.assertEqual([benchmark.FPS_CONFIGS[k]['limit'] for k in ('uncapped', '60', '120')], [0, 60, 120])
        self.assertEqual(benchmark.fps_ini_lines('uncapped'), ['engine_fps=60', 'fps_limit=0', 'vsync=0'])
        self.assertEqual(benchmark.DEFAULT_FPS, 'uncapped')                                    # qualified default; 60 and 120 stay optional
        self.assertEqual(sorted(benchmark.CLOCKS), ['frames', 'wall'])                         # the refuted game-time clock is parked, not offered
        self.assertEqual(benchmark.CLOCKS[benchmark.DEFAULT_CLOCK], '0')                       # the process clock the game reads

    def test_capped_configurations_write_their_limit(self):
        for name in ('60', '120'):
            self.assertIn(f"fps_limit={benchmark.FPS_CONFIGS[name]['limit']}", benchmark.fps_ini_lines(name))

    def test_environment_never_limits_an_uncapped_run_and_never_waits_for_the_display(self):
        env, absent = benchmark.fps_env('uncapped')
        self.assertNotIn('BB_FPS_LIMIT', env)
        self.assertIn('BB_FPS_LIMIT', absent)                       # removed even when the shell set it
        self.assertEqual(env['TLG_PRESENT_MODE'], 'Mailbox')
        env, absent = benchmark.fps_env('60')
        self.assertEqual((env['BB_FPS_LIMIT'], absent), ('60', []))
        self.assertEqual(benchmark.fps_env('120', vsync=True)[0]['TLG_PRESENT_MODE'], 'Fifo')


class EffectiveSettings(unittest.TestCase):
    def test_the_log_is_read_for_what_really_applied(self):
        e = benchmark.effective_settings(log_with(16667, 0, 'menu', 'Immediate', sim=True))
        self.assertEqual((e['engine_fps'], e['fps_limit'], e['fps_limit_source'], e['present_mode'], e['renderer'], e['clock']),
                         (60, 0, 'menu', 'Immediate', 'v2', 'sim'))
        self.assertEqual(benchmark.effective_settings(log_with(16667, 0))['clock'], 'frames')
        self.assertTrue(e['build'].startswith('7398060'))
        e = benchmark.effective_settings(log_with(16667, 60, 'BB_FPS_LIMIT'))
        self.assertEqual((e['engine_fps'], e['fps_limit'], e['fps_limit_source']), (60, 60, 'BB_FPS_LIMIT'))
        self.assertEqual(benchmark.effective_settings(log_with(8333, 120, 'BB_FPS_LIMIT'))['engine_fps'], 120)   # still read as logged

    def test_uncapped_with_the_game_time_clock_is_valid_at_engine_rate_60(self):
        e = benchmark.effective_settings(log_with(16667, 0, sim=True))
        e['vblank_hz'] = 240
        self.assertEqual(benchmark.verify_config('uncapped', False, e), ([], False))
        e = benchmark.effective_settings(log_with(16667, 120, 'BB_FPS_LIMIT', 'Mailbox', sim=True))
        self.assertEqual(benchmark.verify_config('120', False, e), ([], False))

    def test_the_wall_clock_needs_no_engine_step_and_is_valid_uncapped(self):
        e = benchmark.effective_settings(log_with(16667, 0).replace('Runtime: pad record/replay on game frames (16667 us per frame)\n', ''), 'wall')
        self.assertEqual((e['clock'], e['engine_fps']), ('wall', None))
        e['vblank_hz'] = 240
        self.assertEqual(benchmark.verify_config('uncapped', False, e), ([], False))

    def test_the_old_frames_clock_above_the_engine_rate_is_refused(self):
        e = benchmark.effective_settings(log_with(16667, 0))          # TLG_PAD_FRAMES=1: frames x step, the route runs ahead of the world
        e['vblank_hz'] = 240
        problems, accelerated = benchmark.verify_config('uncapped', False, e)
        self.assertTrue(accelerated)
        self.assertTrue(any('ahead of the world' in p for p in problems))

    def test_accelerated_gameplay_is_only_accepted_explicitly(self):
        e = benchmark.effective_settings(log_with(16667, 0))
        e['vblank_hz'] = 240
        problems, accelerated = benchmark.verify_config('uncapped', False, e, allow_accelerated=True)
        self.assertTrue(accelerated)
        self.assertFalse(any('ahead of the world' in p for p in problems))

    def test_a_limiter_or_present_mode_that_is_not_what_was_asked_is_a_problem(self):
        e = benchmark.effective_settings(log_with(16667, 60, 'menu', 'Fifo', sim=True))
        problems, _ = benchmark.verify_config('120', False, e)
        self.assertTrue(any('frame limit is 60' in p for p in problems))
        self.assertTrue(any('present mode is Fifo' in p for p in problems))
        mailbox = benchmark.effective_settings(log_with(16667, 120, 'BB_FPS_LIMIT', 'Mailbox', sim=True))
        self.assertEqual(benchmark.verify_config('120', False, mailbox)[0], [])       # V-Sync off: Mailbox is fine
        self.assertTrue(benchmark.verify_config('120', True, mailbox)[0])             # V-Sync on needs Fifo

    def test_a_log_without_the_route_clock_cannot_be_verified(self):
        e = benchmark.effective_settings('GPU: renderer v2 (gpu_v2)\n')
        self.assertTrue(benchmark.verify_config('60', False, e)[0])


class Metrics(unittest.TestCase):
    def rows(self, n=100, busy_ms=4.0, interval_ms=8.0):
        return [{'interval_us': str(int(interval_ms * 1000)), 'GpuProfileBusyNs': str(int(busy_ms * 1e6)), 'ShaderCompiles': '1' if i == 5 else '0',
                 'ShaderCompileNs': '2000000' if i == 5 else '0', 'PipelineCreates': '0', 'PipelineStallNs': '0', 'RenderPasses': '400',
                 'ram_ws_mb': str(9000 + i), 'ram_private_mb': str(10000 + i), 'vram_mb': str(3000 + (i % 7))} for i in range(n)]

    def test_frame_time_shares_and_extremes(self):
        m = benchmark.metrics([16.0] * 50 + [17.0] * 49 + [120.0], 0)
        self.assertEqual(m['min_fps'], round(1000 / 120, 1))
        self.assertEqual(m['max_fps'], round(1000 / 16.0, 1))
        self.assertEqual(m['pct60'], 50.0)                            # 16.0 ms frames are within 16.667; 17.0 and 120 are not
        self.assertEqual(m['pct120'], 0.0)
        self.assertEqual(m['pct60_tol'], 99.0)                        # 17.0 ms is within +5 % of 16.667
        self.assertEqual((m['stutters_50ms'], m['stutters_100ms']), (1, 1))

    def test_a_120_fps_run_meets_the_120_target(self):
        self.assertEqual(benchmark.metrics([8.0] * 100, 0)['pct120'], 100.0)

    def test_gpu_utilisation_idle_compiles_and_peaks_come_from_the_frame_log(self):
        m = benchmark.metrics([8.0] * 100, 0, self.rows())
        self.assertEqual(m['gpu_util'], 50.0)
        self.assertEqual(m['gpu_idle'], 50.0)
        self.assertEqual(m['gpu_busy_ms_mean'], 4.0)
        self.assertEqual((m['shader_compiles'], m['shader_compile_ms']), (1, 2.0))
        self.assertEqual((m['peak_ram_mb'], m['peak_ws_mb'], m['peak_vram_mb']), (10099, 9099, 3006))

    def test_utilisation_never_exceeds_100_percent(self):
        m = benchmark.v2_extra(self.rows(busy_ms=20.0, interval_ms=8.0))
        self.assertEqual((m['gpu_util'], m['gpu_idle']), (100.0, 0.0))


class GameTime(unittest.TestCase):
    def guest_csv(self, n, interval_us):
        f = Path(tempfile.mkdtemp()) / 'g.csv'
        with open(f, 'w', newline='') as h:
            w = csv.writer(h)
            w.writerow(['kind', 't_us', 'interval_us'])
            for i in range(n):
                w.writerow([0, 1000 + i * interval_us, interval_us])
                w.writerow([1, 1005 + i * interval_us, 0])      # the flip row of the same frame is not a frame
        return f

    def test_the_game_time_ratio_is_the_route_length_over_the_real_time(self):
        f = self.guest_csv(4800, 16667)
        s = benchmark.guest_frame_stats(f, 0, 10**9, 4800, 60, 80.0, route_len_s=80.0, clock='sim')
        self.assertEqual((s['guest_frames'], s['presented_frames'], s['repeat_share']), (4800, 4800, 0.0))
        self.assertEqual((s['sim_seconds'], s['sim_ratio']), (80.0, 1.0))          # 60 FPS: the route takes its own length
        s = benchmark.guest_frame_stats(f, 0, 10**9, 4800, 60, 160.0, route_len_s=80.0, clock='sim')
        self.assertEqual(s['sim_ratio'], 0.5)                                       # the game-time clock below 60 FPS (refuted model): twice as long
        s = benchmark.guest_frame_stats(f, 0, 10**9, 4800, 60, 80.0, route_len_s=80.0, clock='wall')
        self.assertEqual(s['sim_ratio'], 1.0)                                       # the wall clock: the route takes its own length at any rate
        s = benchmark.guest_frame_stats(f, 0, 10**9, 4800, 60, 57.0, route_len_s=80.0, clock='frames')
        self.assertGreater(s['sim_ratio'], 1.4)                                     # the old clock: ahead of real time

    def test_repeated_presentation_frames_are_not_game_frames(self):
        s = benchmark.guest_frame_stats(self.guest_csv(100, 16667), 0, 10**9, 130, 60, 2.0, route_len_s=2.0, clock='sim')
        self.assertEqual((s['guest_frames'], s['presented_frames']), (100, 130))
        self.assertGreater(s['repeat_share'], 20)

    def test_camera_and_route_lengths(self):
        d = Path(tempfile.mkdtemp())
        cam = d / 'x.cam'
        cam.write_text('# c\n0 0 0 0 0 0 0\n10 300 0 0 0 0 0\n20 300 400 0 0 0 0\n')
        self.assertEqual(benchmark.camera_length_m(cam), 7.0)
        route = d / 'x.route'
        route.write_text('0 0 128 128 128 128 0 0\n40000 0 128 128 128 128 0 0\n')
        self.assertEqual(benchmark.route_length_s(route), 40.0)


class Record(unittest.TestCase):
    def test_the_same_workload_and_configuration_give_the_same_id_and_any_difference_changes_it(self):
        base = {'route': 'city_flight', 'save_sha256': 'aa', 'renderer': 'v2', 'fps_config': 'uncapped', 'engine_fps': 240, 'fps_limit': 0,
                'present_mode': 'Immediate', 'ini': {'iss_native_output': '3'}}
        self.assertEqual(benchmark.config_id(base), benchmark.config_id(dict(base, cache='warm', build='x')))   # cache/build are not workload
        for change in ({'engine_fps': 120}, {'clock': 'frames'}, {'fps_config': '60'}, {'save_sha256': 'bb'}, {'renderer': 'classic'},
                       {'present_mode': 'Fifo'}, {'ini': {'iss_native_output': '1'}}, {'route': 'city_walk'}):
            self.assertNotEqual(benchmark.config_id(base), benchmark.config_id(dict(base, **change)), change)

    def test_cache_state(self):
        user = Path(tempfile.mkdtemp(prefix='iss-cache-'))
        self.assertEqual(benchmark.cache_state(user), 'cold')
        (user / 'gpu-14').mkdir()
        (user / 'gpu-14' / 'CUSA00223.vkcache').write_bytes(b'0' * (2 << 20))
        self.assertEqual(benchmark.cache_state(user), 'warm')

    def test_heavy_diagnostics_make_a_run_not_clean(self):
        self.assertEqual(benchmark.detect_diagnostics({'TLG_PERF_TRACE': '0', 'ISS_FRAME_LOG': 'x.csv'}), [])
        self.assertEqual(benchmark.detect_diagnostics({'TLG_PERF_TRACE': '1', 'ISS_TIMELINE': '1'}), ['ISS_TIMELINE', 'TLG_PERF_TRACE'])

    def test_ini_values_are_read_for_the_record(self):
        f = Path(tempfile.mkdtemp()) / 'bench.ini'
        f.write_text('stale_readback=0\nengine_fps=240\nfps_limit=0\nvsync=0\n')
        self.assertEqual(benchmark.ini_values(f, benchmark.CONFIG_KEYS), {'engine_fps': '240', 'fps_limit': '0', 'vsync': '0'})


class History(unittest.TestCase):
    def test_results_of_different_configurations_are_not_compared(self):
        work = Path(tempfile.mkdtemp(prefix='iss-hist-'))
        (work / 'results').mkdir()
        with open(work / 'results' / 'history.csv', 'w', newline='') as f:
            w = csv.DictWriter(f, benchmark.FIELDS)
            w.writeheader()
            for t, cfg, fps, avg in (('1', 'aaaa1111', '60', 60.0), ('2', 'aaaa1111', '60', 61.2), ('3', 'bbbb2222', 'uncapped', 190.0)):
                w.writerow({'time': t, 'label': 'x', 'commit': 'c', 'route': 'city_flight', 'env': '', 'cfg': cfg, 'fps_config': fps, 'save_kind': 'standard',
                            'run': 1, 'avg_fps': avg, 'low1_fps': 1, 'low01_fps': 1, 'p99_ms': 1, 'stutters_50ms': 0})
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            benchmark.cmd_history(SimpleNamespace(work=str(work), last=10))
        lines = out.getvalue().splitlines()[1:]
        self.assertIn('+2.0%', lines[1])                              # same configuration: compared with its first result
        self.assertIn('+0.0%', lines[2])                              # the uncapped result is its own baseline, not +217 % over the 60 FPS one
        self.assertNotIn('+216', out.getvalue())

    def test_an_old_format_history_is_kept_and_a_new_one_started(self):
        self.assertIn('cfg', benchmark.FIELDS)
        self.assertIn('save_kind', benchmark.FIELDS)


if __name__ == '__main__':
    unittest.main()
