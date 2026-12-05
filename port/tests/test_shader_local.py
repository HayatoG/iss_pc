"""shader_local.py: admission, cache, single flight, recovery and containment. The generator is mocked (no shader tool
runs, no shader content: synthetic bytes with patched hashes); the containment test runs a harmless Python child."""
import hashlib, json, os, subprocess, sys, tempfile, time, unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'launcher'))  # port/tests -> port/launcher
import shader_local as sl  # noqa: E402

FAKE_IN = bytes(range(256)) * 4          # 1024 bytes = 256 words
FAKE_OUT = b'\x03\x02\x23\x07' + bytes(60)
FAKE_BAD = b'\x03\x02\x23\x07' + bytes(61)
TITLE = 'CUSA00223'


def sha(b): return hashlib.sha256(b).hexdigest()


class Base(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(); self.root = Path(self.tmp.name)
        self.user = self.root / 'user'; self.port = self.root / 'port'
        (self.user / 'gpu-14' / TITLE).mkdir(parents=True)
        self.src = self.user / 'gpu-14' / TITLE / '0x00000000ce1675e0_0.spv'
        self.src.write_bytes(FAKE_IN)
        tools = self.port / 'tools' / 'shader-local'; tools.mkdir(parents=True)
        pinned = {}
        for name in sl.TOOLS:
            (tools / name).write_bytes(name.encode()); pinned[name] = sha(name.encode())
        (tools / 'ce1675e0-v8-plan.json').write_text(json.dumps(
            {'recipe': sl.v8_recipe.RECIPE, 'original_sha256': sha(FAKE_IN), 'atomic_stage': {}, 'compare_stage': {}}))
        self.patches = [mock.patch.object(sl, 'ORIGINAL', sha(FAKE_IN)), mock.patch.object(sl, 'WORDS', len(FAKE_IN) // 4),
                        mock.patch.object(sl, 'QUALIFIED_RESULT', sha(FAKE_OUT)), mock.patch.object(sl, 'TOOLS', pinned),
                        mock.patch.object(sl, '_supported', lambda: True)]
        for p in self.patches: p.start()
        self.env = {'ISS_LIGHTING_LOCAL': '1'}; self.logs = []; self.calls = 0

    def tearDown(self):
        for p in self.patches: p.stop()
        self.tmp.cleanup()

    def gen(self, out=FAKE_OUT, error=None, crash=None):
        def generate(input_bytes, plan, tools, work, deadline):
            self.calls += 1
            self.assertEqual(input_bytes, FAKE_IN); self.assertTrue(work.is_dir()); self.assertGreater(deadline, time.monotonic())
            (work / 'scratch.txt').write_text('x')
            if crash: raise crash
            if error: raise sl.NotReady(error)
            return out
        return generate

    def prepare(self, **kw):
        kw.setdefault('title', TITLE)
        return sl.prepare(self.user, self.port, environ=self.env, log=self.logs.append, **kw)

    def receipt(self):
        return json.loads(next((self.user / 'shader-local').rglob('receipt.json')).read_text())


class Admission(Base):
    def test_switch_off(self):
        self.env = {}
        self.assertEqual(self.prepare(generate=self.gen()), {}); self.assertEqual(self.calls, 0)

    def test_explicit_swap_dir_wins(self):
        self.env['ISS_SHADER_SWAP_DIR'] = 'x'
        self.assertEqual(self.prepare(generate=self.gen()), {}); self.assertEqual(self.calls, 0)

    def test_not_windows(self):
        with mock.patch.object(sl, '_supported', lambda: False):
            self.assertEqual(self.prepare(generate=self.gen()), {})

    def test_disabled_file(self):
        (self.user / 'shader-local').mkdir(parents=True); (self.user / 'shader-local' / 'DISABLED').write_text('')
        self.assertEqual(self.prepare(generate=self.gen()), {}); self.assertEqual(self.calls, 0)

    def test_no_input_yet(self):
        self.src.unlink()
        self.assertEqual(self.prepare(generate=self.gen()), {}); self.assertEqual(self.calls, 0)

    def test_wrong_input_hash_is_ignored(self):
        self.src.write_bytes(FAKE_IN[:-4] + b'abcd')
        self.assertEqual(self.prepare(generate=self.gen()), {}); self.assertEqual(self.calls, 0)

    def test_other_title_not_used(self):
        self.assertEqual(self.prepare(generate=self.gen(), title='CUSA00004'), {})
        self.assertEqual(self.prepare(generate=self.gen(), title=None), {})
        self.assertEqual(self.prepare(generate=self.gen(), title='..'), {}); self.assertEqual(self.calls, 0)

    def test_redirected_gpu_root(self):
        moved = self.root / 'gpu-root'; (moved / 'gpu-14' / TITLE).mkdir(parents=True)
        self.src.rename(moved / 'gpu-14' / TITLE / self.src.name)
        self.assertEqual(self.prepare(generate=self.gen()), {})            # the saves folder has no cache now
        self.env['TLG_GPU_USER_DIR'] = str(moved)
        self.assertTrue(self.prepare(generate=self.gen()))
        self.env['ISS_GPU_USER_DIR'] = str(self.root / 'nowhere')           # the more specific name wins
        self.assertEqual(self.prepare(generate=self.gen()), {})

    def test_unknown_plan_refused(self):
        (self.port / 'tools' / 'shader-local' / 'ce1675e0-v8-plan.json').write_text(json.dumps({'recipe': 'other'}))
        self.assertEqual(self.prepare(generate=self.gen()), {}); self.assertEqual(self.calls, 0)


class Cache(Base):
    def test_generate_once_then_ready(self):
        env = self.prepare(generate=self.gen())
        self.assertEqual(env['ISS_SHADER_SWAP_EXACT'], 'ce1675e0')
        entry = Path(env['ISS_SHADER_SWAP_DIR'])
        name = 'ce1675e0.%d.%s.spv' % (len(FAKE_IN) // 4, sl.fnv1a64(FAKE_IN))
        self.assertEqual((entry / name).read_bytes(), FAKE_OUT)
        self.assertEqual(self.receipt()['state'], 'READY'); self.assertEqual(self.receipt()['worker'], sl.WORKER_VERSION)
        self.assertEqual(self.prepare(generate=self.gen()), env); self.assertEqual(self.calls, 1)
        self.assertEqual(list(entry.parent.glob('tmp-*')), []); self.assertFalse((entry.parent / '.lock').exists())

    def test_receipt_identity_checked(self):
        env = self.prepare(generate=self.gen()); entry = Path(env['ISS_SHADER_SWAP_DIR'])
        r = self.receipt(); r['worker'] = 'older'; (entry / 'receipt.json').write_text(json.dumps(r))
        self.assertEqual(self.prepare(generate=self.gen()), env); self.assertEqual(self.calls, 2)

    def test_ready_entry_survives_missing_tools(self):
        env = self.prepare(generate=self.gen())
        (self.port / 'tools' / 'shader-local' / 'glslc.exe').unlink()
        self.assertEqual(self.prepare(generate=self.gen()), env)
        self.assertTrue(any('tool missing' in l for l in self.logs))

    def test_corrupt_ready_entry_regenerates(self):
        env = self.prepare(generate=self.gen())
        next(Path(env['ISS_SHADER_SWAP_DIR']).glob('*.spv')).write_bytes(FAKE_BAD)
        self.assertEqual(self.prepare(generate=self.gen()), env); self.assertEqual(self.calls, 2)

    def test_unqualified_output_refused_and_remembered(self):
        self.assertEqual(self.prepare(generate=self.gen(out=FAKE_BAD)), {})
        self.assertEqual(self.prepare(generate=self.gen()), {}); self.assertEqual(self.calls, 1)
        self.assertEqual(self.receipt()['state'], 'FAILED'); self.assertFalse(self.receipt()['retryable'])
        self.assertEqual(list((self.user / 'shader-local').rglob('*.spv')), [])

    def test_refusal_remembered(self):
        self.assertEqual(self.prepare(generate=self.gen(error='glslc failed (1)')), {})
        self.assertEqual(self.prepare(generate=self.gen()), {}); self.assertEqual(self.calls, 1)

    def test_transient_failure_retried_a_bounded_number_of_times(self):
        for _ in range(sl.MAX_RETRIES + 2):
            self.assertEqual(self.prepare(generate=self.gen(crash=OSError('disk'))), {})
        self.assertEqual(self.calls, sl.MAX_RETRIES); self.assertTrue(self.receipt()['retryable'])

    def test_transient_then_success(self):
        self.assertEqual(self.prepare(generate=self.gen(crash=OSError('disk'))), {})
        self.assertTrue(self.prepare(generate=self.gen())); self.assertEqual(self.receipt()['state'], 'READY')

    def test_tool_mismatch_no_generation_no_receipt(self):
        (self.port / 'tools' / 'shader-local' / 'glslc.exe').write_bytes(b'other')
        self.assertEqual(self.prepare(generate=self.gen()), {}); self.assertEqual(self.calls, 0)
        self.assertEqual(list(self.user.rglob('receipt.json')), [])

    def test_live_lock_refuses_dead_lock_is_taken(self):
        root = self.user / 'shader-local' / 'v1'; root.mkdir(parents=True)
        (root / '.lock').write_text(json.dumps({'pid': os.getpid()}))           # a running owner
        self.assertEqual(self.prepare(generate=self.gen()), {}); self.assertEqual(self.calls, 0)
        (root / '.lock').write_text(json.dumps({'pid': 2 ** 31 - 3}))           # an owner that does not exist
        self.assertTrue(self.prepare(generate=self.gen())); self.assertEqual(self.calls, 1)

    def test_only_dead_owners_work_folders_are_removed(self):
        root = self.user / 'shader-local' / 'v1'; root.mkdir(parents=True)
        dead = root / ('tmp-%d-dead' % (2 ** 31 - 3)); dead.mkdir(); (dead / 'x').write_text('x')
        live = root / ('tmp-%d-live' % os.getpid()); live.mkdir()
        self.assertTrue(self.prepare(generate=self.gen()))
        self.assertFalse(dead.exists()); self.assertTrue(live.exists())

    def test_unexpected_error_never_raises(self):
        with mock.patch.object(sl, '_prepare', side_effect=RuntimeError('x')):
            self.assertEqual(self.prepare(), {})


class Runtime(Base):
    def _session_log(self, entry, body, driver='NVIDIA 617.14', name='run-1.log', age=0):
        logs = self.root / 'logs'; logs.mkdir(exist_ok=True)
        p = logs / name
        p.write_text('GPU_Vulkan_Driver: %s\nISS_SHADER_SWAP %s/ce1675e0.x.spv: 33074 words in place of 22484\n%s\n'
                     % (driver, entry, body))
        t = time.time() - age; os.utime(p, (t, t))
        return logs

    def test_runtime_failure_disables_until_driver_changes(self):
        entry = Path(self.prepare(generate=self.gen())['ISS_SHADER_SWAP_DIR'])
        logs = self._session_log(entry, 'Failed to create compute pipeline: ErrorUnknown', age=60)
        self.assertEqual(self.prepare(generate=self.gen(), log_dir=logs), {})
        self.assertTrue((entry / 'RUNTIME_FAILED.json').exists())
        self.assertEqual(self.prepare(generate=self.gen(), log_dir=logs), {})
        (logs / 'run-2.log').write_text('GPU_Vulkan_Driver: NVIDIA 620.01\nnothing\n')
        self.assertTrue(self.prepare(generate=self.gen(), log_dir=logs))
        self.assertFalse((entry / 'RUNTIME_FAILED.json').exists())

    def test_healthy_session_keeps_entry(self):
        entry = Path(self.prepare(generate=self.gen())['ISS_SHADER_SWAP_DIR'])
        logs = self._session_log(entry, 'FRAME_PACE p99_ms=14 over33=0 over50=0 frames=1700')
        self.assertTrue(self.prepare(generate=self.gen(), log_dir=logs))

    def test_empty_current_log_ignored(self):
        entry = Path(self.prepare(generate=self.gen())['ISS_SHADER_SWAP_DIR'])
        logs = self._session_log(entry, 'DEVICE_LOST', age=60)
        (logs / 'run-9.log').write_text('')
        self.assertEqual(self.prepare(generate=self.gen(), log_dir=logs), {})

    def test_fnv_matches_renderer_word_loop(self):
        words = [int.from_bytes(FAKE_IN[i:i + 4], 'little') for i in range(0, len(FAKE_IN), 4)]
        h = 14695981039346656037
        for w in words:
            for shift in (0, 8, 16, 24):
                h = ((h ^ ((w >> shift) & 0xff)) * 1099511628211) & 0xFFFFFFFFFFFFFFFF
        self.assertEqual(sl.fnv1a64(FAKE_IN), '%016x' % h)


@unittest.skipUnless(sys.platform == 'win32', 'Windows job objects')
class Containment(unittest.TestCase):
    def test_normal_exit_code(self):
        job = sl._Job()
        try:
            with tempfile.TemporaryFile() as log:
                self.assertEqual(job.run([sys.executable, '-c', 'raise SystemExit(7)'], None, None, log, 20), 7)
        finally:
            job.close()

    def test_timeout_kills_child_and_grandchild(self):
        job = sl._Job()
        with tempfile.TemporaryDirectory() as d:
            marker = Path(d) / 'pid'
            code = ('import subprocess,sys,time; g=subprocess.Popen([sys.executable,"-c","import time; time.sleep(60)"]);'
                    'open(sys.argv[1],"w").write(str(g.pid)); time.sleep(60)')
            try:
                with tempfile.TemporaryFile() as log:
                    with self.assertRaises(sl.NotReady):
                        job.run([sys.executable, '-c', code, str(marker)], None, None, log, 3)
            finally:
                job.close()
            for _ in range(50):
                if marker.exists() and not sl._pid_alive(int(marker.read_text())):
                    break
                time.sleep(0.1)
            self.assertTrue(marker.exists()); self.assertFalse(sl._pid_alive(int(marker.read_text())))


if __name__ == '__main__':
    unittest.main()
