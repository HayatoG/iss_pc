"""The launcher's benchmark interface (benchmark_run.py, bench_results record adapter, runner stop request, QML/i18n wiring), no Qt."""
import json
import re
import sys
import tempfile
import time
import unittest
from pathlib import Path
from unittest import mock

from paths import ROOT

sys.path.insert(0, str(ROOT / 'launcher'))
sys.path.insert(0, str(ROOT.parent / 'scripts' / 'benchmark'))
import bench_results  # noqa: E402
import benchmark_run  # noqa: E402

QML = ROOT / 'launcher' / 'qt' / 'qml' / 'Launcher'


def result_file(work, label='launcher city-flight', run=None, mtime=None):
    folder = Path(work) / 'results'
    folder.mkdir(parents=True, exist_ok=True)
    run = run or {'avg_fps': 86.7, 'low1_fps': 35.9, 'low01_fps': 20.1, 'p99_ms': 21.8, 'stutters_50ms': 2, 'stutters_100ms': 1, 'min_fps': 8.0,
                  'max_fps': 331.5, 'pct60': 92.0, 'pct120': 21.7, 'fps_config': 'uncapped', 'cfg': '33bac40a', 'clean': True, 'clock': 'wall',
                  'present_mode': 'Mailbox', 'renderer': 'v2', 'cache': 'warm', 'output_resolution': '3440x1440', 'gpu_util': 93.0, 'gpu_idle': 7.0,
                  'peak_ram_mb': 12172, 'peak_vram_mb': 3487, 'shader_compiles': 93, 'cpu_ms_per_frame': 7.7, 'wall_seconds': 81.5,
                  'config': {'save_kind': 'standard', 'save_sha256': 'ab' * 32, 'fps_limit': 0, 'vsync': 'off', 'display': {'display': '3440x1440', 'refresh_hz': 144}, 'build': '7398060+x'}}
    f = folder / '20261201-172605.json'
    f.write_text(json.dumps({'label': label, 'save_kind': 'standard', 'runs': [run]}))
    if mtime:
        import os
        os.utime(f, (mtime, mtime))
    return f


class Resolver(unittest.TestCase):
    def test_the_script_is_found_in_a_checkout_and_in_an_install(self):
        root = Path(tempfile.mkdtemp())
        (root / 'repo' / 'port').mkdir(parents=True)
        (root / 'repo' / 'scripts' / 'benchmark').mkdir(parents=True)
        (root / 'repo' / 'scripts' / 'benchmark' / 'benchmark.py').write_text('')
        self.assertEqual(benchmark_run.script_dir(root / 'repo' / 'port', frozen=False), root / 'repo' / 'scripts' / 'benchmark')
        (root / 'install' / 'scripts' / 'benchmark').mkdir(parents=True)
        (root / 'install' / 'scripts' / 'benchmark' / 'benchmark.py').write_text('')
        self.assertEqual(benchmark_run.script_dir(root / 'install', frozen=True), root / 'install' / 'scripts' / 'benchmark')
        self.assertIsNone(benchmark_run.script_dir(root / 'nothing', frozen=True))       # not installed: the buttons stay hidden

    def test_a_packaged_launcher_runs_the_script_itself_and_a_checkout_uses_python(self):
        self.assertEqual(benchmark_run.runner_prefix(True, 'C:/x/inFAMOUS Second Son.exe'), ['C:/x/inFAMOUS Second Son.exe', '--script'])
        self.assertEqual(benchmark_run.runner_prefix(False, 'python'), ['python', '-u'])


class Command(unittest.TestCase):
    def test_only_qualified_options_are_sent_and_the_unsafe_ones_never(self):
        c = benchmark_run.build_command(['py', '-u'], Path('s'), 'G', 'W', 'city-flight', 'uncapped', 'v2', 'I', 'A')
        self.assertEqual(c[:3], ['py', '-u', str(Path('s') / 'benchmark.py')])
        for flag, value in (('--only', 'city-flight'), ('--fps', 'uncapped'), ('--vsync', 'off'), ('--clock', 'wall'), ('--renderer', 'v2'),
                            ('--install', 'I'), ('--appdata', 'A'), ('--runs', '1'), ('--game', 'G'), ('--work', 'W')):
            self.assertEqual(c[c.index(flag) + 1], value, flag)
        for never in ('--allow-mismatch', '--allow-accelerated', '--probe', '--env', '--clock=frames'):
            self.assertNotIn(never, c)

    def test_an_unknown_fps_configuration_falls_back_to_the_default_not_to_a_free_text(self):
        self.assertEqual(benchmark_run.normalise_fps('1000'), 'uncapped')
        self.assertEqual(benchmark_run.normalise_fps(None), 'uncapped')
        for ok in ('uncapped', '60', '120'):
            self.assertEqual(benchmark_run.normalise_fps(ok), ok)

    def test_install_and_appdata_are_left_out_of_a_checkout_run(self):
        c = benchmark_run.build_command(['py'], Path('s'), 'G', 'W', 'city-walk', '60')
        self.assertNotIn('--install', c)
        self.assertNotIn('--appdata', c)

    def test_summary_rows(self):
        self.assertEqual(benchmark_run.parse_suite_row('city-flight 1 86.7 0.0 35.9 20.1 21.8 2', 'city-flight')[2], '86.7')
        self.assertIsNone(benchmark_run.parse_suite_row('city-flight failed', 'city-flight'))
        self.assertIsNone(benchmark_run.parse_suite_row('city-walk 1 86.7 0.0 35.9 20.1 21.8 2', 'city-flight'))


class Isolation(unittest.TestCase):
    def test_the_runner_gets_a_copy_of_the_settings_never_the_players_file(self):
        base = Path(tempfile.mkdtemp())
        settings = base / 'roaming' / 'infamous-launcher' / 'settings.json'
        settings.parent.mkdir(parents=True)
        settings.write_text('{"vsync": true, "gpu_readbacks": "2"}')
        before = settings.read_bytes()
        work = base / 'user' / 'benchmark'
        appdata = Path(benchmark_run.prepare_appdata(work, settings))
        copy = appdata / 'infamous-launcher' / 'settings.json'
        self.assertEqual(copy.read_bytes(), before)
        self.assertNotEqual(copy.resolve(), settings.resolve())
        copy.write_text('{"changed": 1}')                      # a game started by the run may write its copy
        self.assertEqual(settings.read_bytes(), before)        # the player's settings are untouched
        again = benchmark_run.prepare_appdata(work, settings)  # and every run starts from the player's current ones
        self.assertEqual(Path(again, 'infamous-launcher', 'settings.json').read_bytes(), before)

    def test_no_settings_means_no_appdata(self):
        self.assertIsNone(benchmark_run.prepare_appdata(tempfile.mkdtemp(), Path(tempfile.mkdtemp()) / 'missing.json'))

    def test_a_stop_request_is_a_file_the_runner_polls_and_a_new_run_clears_it(self):
        work = Path(tempfile.mkdtemp()) / 'benchmark'
        self.assertFalse(benchmark_run.stop_path(work).exists())
        self.assertTrue(benchmark_run.request_stop(work))
        import benchmark   # the runner polls the same name
        self.assertTrue(benchmark.stop_requested(work))
        benchmark_run.clear_stop(work)
        self.assertFalse(benchmark.stop_requested(work))
        self.assertEqual(benchmark.STOP_NAME, benchmark_run.STOP_NAME)

    def test_the_launchers_work_folder_passes_the_runners_isolation_guard(self):
        # Regression: the launcher used <user>/benchmark, which benchmark.check_work_dir always refuses ("overlaps the player data
        # folder"), so every launcher run failed. The folder must be beside the player's data for each layout the launcher uses.
        import benchmark
        base = Path(tempfile.mkdtemp())
        install = base / 'install'
        for user in (install / 'user', base / 'profile' / 'user', base / 'saves'):
            user.mkdir(parents=True, exist_ok=True)
            work = benchmark_run.work_dir(user)
            self.assertFalse(str(work).startswith(str(user) + '\\') or str(work).startswith(str(user) + '/'))
            self.assertNotEqual(work.resolve(), user.resolve())
            # the launcher prepares the work folder and the settings copy BEFORE the runner marks the folder: the work folder must
            # still be empty (the runner refuses a non-empty folder without its marker) and the copy must live outside it
            settings = base / 'roaming' / 'settings.json'
            settings.parent.mkdir(parents=True, exist_ok=True)
            settings.write_text('{"vsync": false}')
            work.mkdir(parents=True, exist_ok=True)
            appdata = Path(benchmark_run.prepare_appdata(work, settings))
            self.assertEqual(list(work.iterdir()), [])
            self.assertFalse(str(appdata).startswith(str(work) + '\\') or str(appdata).startswith(str(work) + '/'))
            with mock.patch.dict('os.environ', {'ISS_USER_DIR': str(user), 'TLG_USER_DIR': str(user)}):
                benchmark.check_work_dir(work, install)          # accepted (must not raise SystemExit) and marked
class Results(unittest.TestCase):
    def test_the_newest_result_of_this_run_is_found_and_older_or_other_ones_are_not(self):
        work = Path(tempfile.mkdtemp())
        result_file(work, mtime=time.time() - 3600)
        self.assertEqual(benchmark_run.latest_result(work, time.time() - 60), (None, None))          # written before this run
        result_file(work)
        meta, run = benchmark_run.latest_result(work, time.time() - 60)
        self.assertEqual(run['fps_config'], 'uncapped')
        other = Path(tempfile.mkdtemp())
        result_file(other, label='some other label')
        self.assertEqual(benchmark_run.latest_result(other, time.time() - 60), (None, None))
        (Path(other) / 'results' / '20261201-999999.json').write_text('{broken')
        self.assertEqual(benchmark_run.latest_result(other, 0), (None, None))                          # unreadable: no invented result

    def test_the_record_keeps_the_runners_configuration_and_never_invents_numbers(self):
        work = Path(tempfile.mkdtemp())
        result_file(work)
        meta, run = benchmark_run.latest_result(work, 0)
        r = bench_results.make_record_from_run('flight', 'city-flight', meta, run, {'cpu': 'c'}, 'v1')
        self.assertEqual((r['avg'], r['fps_config'], r['cfg'], r['save_kind'], r['clean'], r['clock'], r['refresh_hz']),
                         (86.7, 'uncapped', '33bac40a', 'standard', True, 'wall', 144))
        self.assertEqual((r['output_resolution'], r['present_mode'], r['peak_vram_mb'], r['pct120']), ('3440x1440', 'Mailbox', 3487, 21.7))
        sparse = bench_results.make_record_from_run('walk', 'city-walk', {}, {'avg_fps': 50.0, 'low1_fps': 40.0, 'low01_fps': 30.0, 'p99_ms': 30.0, 'stutters_50ms': 0}, {}, '')
        for absent in ('min_fps', 'gpu_util', 'cfg', 'fps_config', 'pct60', 'peak_ram_mb'):
            self.assertNotIn(absent, sparse)                                  # missing stays missing, never 0

    def test_config_text_names_scenario_inputs_and_flags_old_or_unclean_results(self):
        r = {'fps_config': '60', 'fps_limit': 60, 'vsync': 'off', 'present_mode': 'Mailbox', 'save_kind': 'custom', 'save_sha': 'abcdef012345',
             'output_resolution': '3440x1440', 'refresh_hz': 144, 'clean': False}
        text = bench_results.config_text(r)
        for part in ('60 FPS cap (limit 60)', 'V-Sync off', 'Mailbox', 'Custom save abcdef012345', '3440x1440 @ 144 Hz', 'NOT CLEAN'):
            self.assertIn(part, text)
        self.assertIn('Uncapped', bench_results.config_text({'fps_config': 'uncapped', 'save_kind': 'standard'}))
        self.assertIn('not recorded', bench_results.config_text({'avg': 50}))                   # an older result is not given a guessed configuration

    def test_only_equal_configurations_are_comparable(self):
        self.assertTrue(bench_results.comparable({'cfg': 'a1'}, {'cfg': 'a1'}))
        self.assertFalse(bench_results.comparable({'cfg': 'a1'}, {'cfg': 'b2'}))
        self.assertFalse(bench_results.comparable({}, {}))                                       # two legacy results never match
        self.assertFalse(bench_results.comparable({'cfg': 'a1'}, {}))

    def test_the_log_header_names_the_configuration_of_the_latest_result(self):
        user = Path(tempfile.mkdtemp())
        run = json.loads(result_file(tempfile.mkdtemp()).read_text())['runs'][0]
        record = bench_results.make_record_from_run('flight', 'city-flight', {}, run, {'cpu': 'c'}, 'v1')
        bench_results.add(user, record)
        self.assertIn('Uncapped', '\n'.join(bench_results.header_lines(user, {'cpu': 'c'})))
        legacy = Path(tempfile.mkdtemp())
        bench_results.add(legacy, {'time': '2026-12-01T10:00:00', 'mode': 'walk', 'avg': 30, 'low1': 20, 'low01': 10, 'p99': 40, 'stutters': 3})
        self.assertNotIn('Uncapped', '\n'.join(bench_results.header_lines(legacy, {'cpu': 'c'})))


class Wiring(unittest.TestCase):
    """Source-level checks of the QML/i18n/backend wiring (no Qt available): every string key exists, braces balance, the controller
    list and the confirm branches agree, and the guards are present."""

    def test_every_benchmark_string_exists_in_english_and_portuguese(self):
        strings = json.loads((ROOT / 'launcher' / 'qt' / 'i18n' / 'strings.json').read_text(encoding='utf-8'))
        text = ''.join((QML / n).read_text(encoding='utf-8') for n in ('ConsoleHome.qml', 'BenchmarkResults.qml'))
        text += (ROOT / 'launcher' / 'qt' / 'backend.py').read_text(encoding='utf-8')
        keys = set(re.findall(r'(?:Theme\.tr|self\.t_|\bt)\(\s*["\'](bench_[a-z0-9_]+)["\']', text)) | set(re.findall(r'"(bench_(?:fps_60|fps_120|fps_uncapped|min_fps|max_fps|pct60|pct120|over100|gpu_util|gpu_idle|cpu_ms|peak_ram|peak_vram|compiles))"', text))
        self.assertTrue(keys)
        for key in keys:
            self.assertIn(key, strings, key)
            self.assertTrue(strings[key].get('en') and strings[key].get('pt'), key)

    def test_qml_braces_balance(self):
        for name in ('ConsoleHome.qml', 'BenchmarkResults.qml'):
            text = (QML / name).read_text(encoding='utf-8')
            self.assertEqual(text.count('{'), text.count('}'), name)
            self.assertEqual(text.count('['), text.count(']'), name)

    def test_the_controller_order_matches_the_confirm_branches(self):
        text = (QML / 'ConsoleHome.qml').read_text(encoding='utf-8')
        order = re.search(r'return list\.concat\(\[([^\]]+)\]\)', text).group(1).replace(' ', '').split(',')
        self.assertEqual(order, ['optionsButton', 'benchmarkButton', 'folderButton', 'coffeeButton', 'trophySummary'])
        self.assertIn('homeTileCount + 4', text)                           # the last controller item
        for offset, action in ((1, 'openBenchmarkMenu()'), (2, 'folderDialog.open()'), (3, 'Backend.openUrl("coffee")')):
            self.assertRegex(text, r'index === homeTileCount \+ %d\)\s*%s' % (offset, re.escape(action)))
        for item in order:
            self.assertIn('id: ' + item, text)

    def test_run_again_uses_the_selected_results_own_configuration(self):
        text = (QML / 'ConsoleHome.qml').read_text(encoding='utf-8')
        self.assertIn('onRunAgain: function(mode, fps)', text)
        self.assertIn('signal runAgain(string mode, string fps)', (QML / 'BenchmarkResults.qml').read_text(encoding='utf-8'))
        self.assertIn('popup.runAgain(r ? r.mode : "", r ? r.fpsConfig : "")', (QML / 'BenchmarkResults.qml').read_text(encoding='utf-8'))

    def test_the_backend_guards_and_one_terminal_event(self):
        text = (ROOT / 'launcher' / 'qt' / 'backend.py').read_text(encoding='utf-8')
        body = text[text.index('def runBenchmark'):text.index('def stopBenchmark')]
        for guard in ('self.benchRunning', 'self.canPlay', 'self.updates.busy', 'not self.benchAvailable', 'benchmark_run.clear_stop', 'benchmark_run.prepare_appdata'):
            self.assertIn(guard, body)
        self.assertIn('finally:\n                self.benchStep.emit(', body)         # exactly one terminal event, whatever happens
        self.assertNotIn('self.refresh()', text[text.index('def _on_bench_step'):text.index('def benchResults') if 'def benchResults' in text else None])
        self.assertNotIn('taskkill', text)                                         # stop is a request to the runner, not a tree kill on the UI thread
        self.assertNotIn('--allow-', body)
        self.assertIn("tlg_run.current_game() == 'second_son'", text)             # First Light has no native benchmark hooks

    def test_the_log_header_is_written_without_ever_blocking_the_game(self):
        text = (ROOT / 'launcher' / 'infamous_run.py').read_text(encoding='utf-8')
        i = text.index('bench_results.header_lines')
        self.assertIn('except Exception as error:', text[i:i + 400])


class RunScriptExitText(unittest.TestCase):
    """The packaged `--script` role (the launcher runs the benchmark runner with it) must show sys.exit('reason') like Python does."""

    def test_a_string_exit_reason_reaches_stderr_and_exit_code_is_1(self):
        import contextlib
        import io
        import infamous_run
        script = Path(tempfile.mkdtemp()) / 'fails.py'
        script.write_text("import sys\nsys.exit('the requested configuration is not what the game runs')\n")
        err = io.StringIO()
        with mock.patch.object(infamous_run, 'attach_stdio', lambda: None), contextlib.redirect_stderr(err):
            code = infamous_run.run_script([str(script)])
        self.assertEqual(code, 1)
        self.assertIn('the requested configuration is not what the game runs', err.getvalue())

    def test_integer_and_none_exits_are_unchanged(self):
        import infamous_run
        d = Path(tempfile.mkdtemp())
        (d / 'three.py').write_text('import sys\nsys.exit(3)\n')
        (d / 'ok.py').write_text('pass\n')
        with mock.patch.object(infamous_run, 'attach_stdio', lambda: None):
            self.assertEqual(infamous_run.run_script([str(d / 'three.py')]), 3)
            self.assertEqual(infamous_run.run_script([str(d / 'ok.py')]), 0)

if __name__ == '__main__':
    unittest.main()