"""Renderer v2 defaults and shader replacement files (packaging/check_renderer_defaults.py + renderer-defaults.json).

Regression for the 2026-12-02 integration defect: the combined package was staged from a source defaults.env that lacked the qualified
release-package lines (smoke fix ISS_WAVE_BARRIERS, guest sync, frames ahead, submit interval, the lighting shader swap), pinned a CPU core,
disabled the pipeline cache and never shipped the shader replacement file. Every omission below must be reported."""
import hashlib
import io
import json
import re
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from pathlib import Path

from paths import ROOT
sys.path.insert(0, str(ROOT / 'packaging'))
import check_renderer_defaults as crd  # noqa: E402
import validate_release as vr  # noqa: E402

MANIFEST = crd.load_manifest()
DEFAULTS_TEXT = (ROOT / 'gpu_v2' / 'defaults.env').read_text(encoding='utf-8')
SWAP_NAME = 'gpu_v2/shader_swap/ce1675e0.22484.spv'


def package(defaults=None, swap=None):
    files = {'gpu_v2/defaults.env': (DEFAULTS_TEXT if defaults is None else defaults).encode('utf-8')}
    if swap is not None:
        files[SWAP_NAME] = swap
    return files


def problems(files):
    return crd.check_files(files.__getitem__, set(files), manifest=MANIFEST)


def without(key, text=DEFAULTS_TEXT):
    return re.sub(r'(?m)^' + re.escape(key) + r'=.*\r?\n?', '', text)


class SourceTree(unittest.TestCase):
    def test_the_source_defaults_and_shader_file_pass(self):
        self.assertEqual(problems(package()), [])

    def test_the_contract_pins_the_defaults_and_lists_no_shader_file(self):
        contract = json.loads((ROOT / 'packaging' / 'release-contract.json').read_text(encoding='utf-8'))
        digest = hashlib.sha256((ROOT / 'gpu_v2' / 'defaults.env').read_bytes()).hexdigest()
        self.assertEqual(contract['managed_data'].get('gpu_v2/defaults.env'), digest)
        self.assertIn({'source': 'gpu_v2/defaults.env', 'destination': 'gpu_v2/defaults.env', 'sha256': digest}, contract['copy_files'])
        self.assertFalse([k for k in contract['managed_data'] if k.lower().endswith('.spv') or 'shader_swap' in k])
        self.assertFalse([e for e in contract['copy_files'] if e['source'].lower().endswith('.spv') or 'shader_swap' in e['source']])

    def test_the_source_tree_ships_no_game_derived_shader(self):
        self.assertFalse(list((ROOT / 'gpu_v2').rglob('*.spv')))

    def test_the_package_scripts_do_not_copy_a_shader_directory(self):
        for rel in ('windows/package.sh', 'linux/package.sh'):
            self.assertNotIn('shader_swap', (ROOT / 'packaging' / rel).read_text(encoding='utf-8'), rel)

    def test_check_package_refuses_every_spv_file(self):
        self.assertIn("-iname '*.spv'", (ROOT / 'packaging' / 'check_package.sh').read_text(encoding='utf-8'))
        self.assertNotIn('shader_swap', (ROOT / 'packaging' / 'check_package.sh').read_text(encoding='utf-8'))

    def test_the_benchmark_asks_for_gpu_profile_level_one_itself(self):
        text = (ROOT.parent / 'scripts' / 'benchmark' / 'benchmark.py').read_text(encoding='utf-8')
        self.assertIn("env.setdefault('ISS_GPU_PROFILE', '1')", text)


class MissingOrWrongDefaults(unittest.TestCase):
    def test_every_required_key_is_enforced(self):
        for key in MANIFEST['required']:
            with self.subTest(key=key):
                found = problems(package(without(key)))
                self.assertTrue(any(p.startswith(key + ' is missing') for p in found), found)

    def test_a_commented_line_does_not_count(self):
        found = problems(package(DEFAULTS_TEXT.replace('ISS_WAVE_BARRIERS=1', '# ISS_WAVE_BARRIERS=1')))
        self.assertTrue(any(p.startswith('ISS_WAVE_BARRIERS is missing') for p in found), found)

    def test_a_wrong_value_is_reported(self):
        found = problems(package(DEFAULTS_TEXT.replace('ISS_GPU_PROFILE=0', 'ISS_GPU_PROFILE=1')))
        self.assertTrue(any(p.startswith('ISS_GPU_PROFILE=1 (required 0') for p in found), found)

    def test_the_last_assignment_wins(self):
        found = problems(package(DEFAULTS_TEXT + '\nISS_WAVE_BARRIERS=0\n'))
        self.assertTrue(any(p.startswith('ISS_WAVE_BARRIERS=0') for p in found), found)

    def test_machine_specific_and_disabling_lines_are_refused(self):
        for line, key in (('ISS_CP_CPU=14', 'ISS_CP_CPU'), ('BB_PIPELINE_CACHE=0', 'BB_PIPELINE_CACHE'),
                          ('ISS_INSTALL_GATE_FIX=all', 'ISS_INSTALL_GATE_FIX'), ('ISS_UNIFIED_MEMORY=1', 'ISS_UNIFIED_MEMORY')):
            with self.subTest(line=line):
                found = problems(package(DEFAULTS_TEXT + '\n' + line + '\n'))
                self.assertTrue(any(key in p for p in found), found)

    def test_the_shader_swap_variable_is_refused_as_a_default(self):
        found = problems(package(DEFAULTS_TEXT + '\nISS_SHADER_SWAP_DIR=../gpu_v2/shader_swap\n'))
        self.assertTrue(any('ISS_SHADER_SWAP_DIR' in p for p in found), found)

    def test_the_old_combined_defaults_are_caught_with_every_loss(self):
        """The previous combined source file: nine qualified lines missing, CP_CPU pinned, pipeline cache off, memo 0, profile 1."""
        old = DEFAULTS_TEXT
        for key in ('ISS_WAVE_BARRIERS', 'ISS_GUEST_SYNC_BARRIERS', 'ISS_FRAMES_AHEAD', 'ISS_NATIVE_PASS_MERGE', 'ISS_SUBMIT_INTERVAL_US',
                    'SDL_JOYSTICK_HIDAPI_PS4_REPORT_INTERVAL', 'ISS_PAPERTRAIL_LOCAL_PSN'):
            old = without(key, old)
        old = old.replace('ISS_TEXTURE_LOOKUP_MEMO=1', 'ISS_TEXTURE_LOOKUP_MEMO=0').replace('ISS_GPU_PROFILE=0', 'ISS_GPU_PROFILE=1')
        old += '\nISS_CP_CPU=14\nBB_PIPELINE_CACHE=0\n'
        text = '\n'.join(problems(package(old, swap=None)))
        for key in ('ISS_WAVE_BARRIERS', 'ISS_GUEST_SYNC_BARRIERS', 'ISS_FRAMES_AHEAD', 'ISS_NATIVE_PASS_MERGE', 'ISS_SUBMIT_INTERVAL_US',
                    'ISS_TEXTURE_LOOKUP_MEMO', 'ISS_GPU_PROFILE', 'ISS_CP_CPU', 'BB_PIPELINE_CACHE'):
            self.assertIn(key, text)


class ShaderReplacementFile(unittest.TestCase):
    """A game-derived shader replacement must never ship (owner decision D2, 2026-12-02)."""
    def test_a_packaged_spv_file_is_refused(self):
        found = problems(package(swap=b'\x03\x02\x23\x07' + b'\x00' * 12))
        self.assertTrue(any('must not be packaged' in p for p in found), found)

    def test_any_spv_anywhere_is_refused(self):
        files = package()
        files['somewhere/else/x.SPV'] = b'0000'
        self.assertTrue(any('x.SPV must not be packaged' in p for p in problems(files)))

    def test_a_package_without_the_file_passes(self):
        self.assertEqual(problems(package()), [])

class Integration(unittest.TestCase):
    def test_validate_release_runs_the_check(self):
        contract = json.loads((ROOT / 'packaging' / 'release-contract.json').read_text(encoding='utf-8'))
        contract['managed_data'] = {}
        files = {'recomplauncher.json': (ROOT / 'packaging' / 'recomplauncher.json').read_bytes(), 'package-files.json': b'{}'}
        with self.assertRaises(vr.PackageError) as caught:
            vr.validate_files(files.__getitem__, files, contract, support=True)
        self.assertIn('Renderer defaults', str(caught.exception))

    def test_the_command_line_passes_a_good_package_and_fails_a_bad_one(self):
        with tempfile.TemporaryDirectory() as d:
            good = Path(d) / 'good'
            for name, data in package().items():
                (good / name).parent.mkdir(parents=True, exist_ok=True)
                (good / name).write_bytes(data)
            with redirect_stdout(io.StringIO()):
                self.assertEqual(crd.main(['stage', str(good)]), 0)
            (good / SWAP_NAME).parent.mkdir(parents=True, exist_ok=True)
            (good / SWAP_NAME).write_bytes(b'0000')
            out = io.StringIO()
            with redirect_stdout(out):
                self.assertEqual(crd.main(['stage', str(good)]), 1)
            self.assertIn('must not be packaged', out.getvalue())

    def test_the_source_command_passes_the_tree(self):
        with redirect_stdout(io.StringIO()):
            self.assertEqual(crd.main(['source', str(ROOT)]), 0)


if __name__ == '__main__':
    unittest.main()
