"""The launcher benchmark's results (launcher/bench_results.py): kept newest first with the hardware,
and the first lines of every game log (header_lines), which the support report's summary shows."""
import sys
import tempfile
import unittest

from paths import ROOT

sys.path.insert(0, str(ROOT / 'launcher'))
import bench_results  # noqa: E402
from qt import report  # noqa: E402

HW = {'cpu': 'AMD Ryzen 7 5700X3D 8-Core Processor', 'ram_gb': 31.9, 'os': 'Windows 11 (10.0.26300)',
      'gpu': 'NVIDIA GeForce RTX 2060', 'vram_gb': 6.0, 'driver': 'NVIDIA 591.44', 'vulkan': '1.4'}
ROW = 'city-flight 1 29.4 0.0 17.2 15.4 54.2 76'.split()


class BenchResults(unittest.TestCase):
    def setUp(self):
        self.base = tempfile.mkdtemp(prefix='iss-bench-results-')

    def test_record_from_the_suite_row(self):
        r = bench_results.make_record('flight', 'city-flight', ROW, HW, 'v1')
        self.assertEqual((29.4, 17.2, 15.4, 54.2, 76), (r['avg'], r['low1'], r['low01'], r['p99'], r['stutters']))
        self.assertEqual(HW, r['hardware'])

    def test_newest_first_and_kept_to_the_limit(self):
        for n in range(bench_results.KEEP + 3):
            row = ROW[:2] + [f'{20 + n}.0'] + ROW[3:]
            bench_results.add(self.base, bench_results.make_record('walk', 'city-walk', row, HW))
        results = bench_results.load(self.base)
        self.assertEqual(bench_results.KEEP, len(results))
        self.assertEqual(20.0 + bench_results.KEEP + 2, results[0]['avg'])

    def test_header_without_a_benchmark(self):
        lines = bench_results.header_lines(self.base, {'cpu': 'X', 'ram_gb': 16, 'os': 'Linux'})
        self.assertEqual(['Hardware: CPU X | RAM 16 GiB | Linux', 'Benchmark: not run yet (launcher: Run benchmark)'], lines)

    def test_header_with_the_latest_result(self):
        bench_results.add(self.base, bench_results.make_record('flight', 'city-flight', ROW, HW, 'v1'))
        quick = {k: HW[k] for k in ('cpu', 'ram_gb', 'os')}   # the GPU comes from the benchmark's record
        lines = bench_results.header_lines(self.base, quick)
        self.assertEqual(2, len(lines))
        self.assertIn('GPU NVIDIA GeForce RTX 2060 (6 GiB VRAM)', lines[0])
        self.assertTrue(lines[1].startswith('Benchmark: 29.4 FPS average, 1% low 17.2, 0.1% low 15.4 FPS'))
        self.assertIn('camera flying (city-flight)', lines[1])

    def test_header_names_other_hardware(self):
        bench_results.add(self.base, bench_results.make_record('walk', 'city-walk', ROW, HW))
        lines = bench_results.header_lines(self.base, {'cpu': 'Another CPU', 'ram_gb': 8, 'os': 'Linux'})
        self.assertEqual(3, len(lines))
        self.assertTrue(lines[2].startswith('Benchmark hardware: CPU AMD Ryzen 7 5700X3D'))

    def test_report_summary_shows_the_header(self):
        bench_results.add(self.base, bench_results.make_record('flight', 'city-flight', ROW, HW))
        head = bench_results.header_lines(self.base, HW)
        summary = report.summarize_log('\n'.join(head) + '\nBuild: abc\nFrame stats: 30.0 FPS\n')
        self.assertEqual(head, summary['machine'])
        self.assertEqual(head, report.summary_lines(summary, lambda key, **kw: key)[:2])

    def test_run_build_from_the_newest_run_log(self):
        import os
        import time
        results = bench_results.Path(self.base, 'results')
        results.mkdir()
        self.assertEqual('', bench_results.run_build(self.base))
        (results / 'a-run0.log').write_text('x\nBuild: 1111111 (built ...)\n', encoding='utf-8')
        newest = results / 'b-run0.log'
        newest.write_text('Hardware: y\nBuild: 0bb9b32+dirty (built Nov 30)\n', encoding='utf-8')
        later = time.time() + 5
        os.utime(newest, (later, later))
        self.assertEqual('0bb9b32+dirty', bench_results.run_build(self.base))

    def test_broken_file_reads_as_empty(self):
        path = bench_results.results_path(self.base)
        path.parent.mkdir(parents=True)
        path.write_text('{not json', encoding='utf-8')
        self.assertEqual([], bench_results.load(self.base))


if __name__ == '__main__':
    unittest.main()
