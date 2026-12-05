# SPDX-License-Identifier: GPL-2.0-or-later
"""Local lighting-shader generation (Revision 2; ISS_LIGHTING_LOCAL=1 in gpu_v2/defaults.env, 0 turns it off).

The lighting shader ce1675e0 is rebuilt on the player's PC from the player's OWN translated module, which Renderer v2
writes into the shader cache the first time the game runs that shader. Nothing derived from the game ships with the
port: the package carries open-source tools (tools/shader-local), this recipe and hashes only. Generation therefore
cannot happen before the first session that reaches the lighting shader; from the next start on it is used.

Admission is exact, never vendor-based:
  * Windows only (the pinned tool bundle is a Windows build);
  * input  = this PC's translated module of the selected game, in the effective GPU cache root, with exactly the
             qualified SHA-256 (22,484 words) - other GPUs that translate the shader differently keep the original;
  * tools  = exactly the seven pinned files (SHA-256 each) before any generation;
  * output = exactly the qualified result (SHA-256), anything else is refused and remembered.
The renderer uses the entry only through its exact swap (ISS_SHADER_SWAP_EXACT=ce1675e0): the file name carries the
FNV-1a fingerprint of the input words, so a different live module keeps the original. Generation runs once per
identity before the game starts, never during gameplay; any failure keeps the original shader and never stops the game.
"""
from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import secrets
import stat
import subprocess
import sys
import time

try:
    from . import v8_recipe  # type: ignore
except ImportError:  # frozen launcher / script use
    import v8_recipe  # type: ignore

SWITCH = 'ISS_LIGHTING_LOCAL'
PROGRAM = 'ce1675e0'
WORDS = 22484
ORIGINAL = v8_recipe.ORIGINAL                         # qualified translated input
QUALIFIED_RESULT = v8_recipe.REFERENCE                # the only admitted output (hash, not content)
ENTRY_VERSION = 1
WORKER_VERSION = 'shader_local-2'                     # bump with any change to the generation steps
SHADER_DIR = 'gpu-14'                                 # Common::FS::PathType::ShaderDir under the GPU user root
TOTAL_DEADLINE_S = 120.0
TOOL_TIMEOUT_S = 30.0
MAX_RETRIES = 3                                       # transient failures (I/O, timeouts); refusals never retry
TOOLS = {
    'spirv-cross.exe': 'dbdf1ab296e7f64def21760d1be5fc3d190744ec7ec37087b952a1c48525715f',
    'glslc.exe': '5d3712f230df1691054985ece2fad9e2bd62746922acf53badda9e290f682562',
    'spirv-dis.exe': '36550f5eeb475fffd553922ab37e5a679d47dddb2d2f4f2ce8f8471567d4de24',
    'spirv-as.exe': '28238c38bad4554b9113e4156949dc60e13b0d8223765cb955ea0d0a42bd6d36',
    'spirv-val.exe': 'f0f2c8616d14c26c24548e9685cfa71d9121dd1a6663a0d385689a01660216f8',
    'libSPIRV-Tools.dll': '8c32c1384cb8f5043753f66df59bdd0c30d3fbde26055efcd67cf20985e4f688',
    'libc++.dll': '61948629d7c7e3274d4a242e62cbd5ce88919915fde347d256e1286a105a4afa',
}
# Runtime failures the preparation cannot see (driver compiler crash, device loss): the next start reads the newest
# game log that used the entry; one of these there turns the entry off until the graphics driver changes.
RUNTIME_FAILURES = ('VK_ERROR_DEVICE_LOST', 'DEVICE_LOST', 'GPU_FATAL', 'Failed to create compute pipeline')
DRIVER_LINE = 'GPU_Vulkan_Driver:'


class NotReady(Exception):
    """A reason to keep the original shader. retryable: a transient failure worth another try on a later start."""

    def __init__(self, reason, retryable=False):
        super().__init__(reason)
        self.retryable = retryable


def sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def file_sha256(path: Path) -> str:
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for chunk in iter(lambda: f.read(1 << 20), b''):
            h.update(chunk)
    return h.hexdigest()


def fnv1a64(data: bytes) -> str:
    """The renderer's ISS_SHADER_SWAP_EXACT fingerprint (shader_salt.h): FNV-1a 64 over the module bytes."""
    h = 14695981039346656037
    for b in data:
        h = ((h ^ b) * 1099511628211) & 0xFFFFFFFFFFFFFFFF
    return '%016x' % h


def _supported() -> bool:
    """The pinned tool bundle is a Windows build: the only qualified platform."""
    return sys.platform == 'win32'


def enabled(environ=None) -> bool:
    return (environ if environ is not None else os.environ).get(SWITCH, '0') == '1'


def gpu_root(user_dir: Path, environ) -> Path:
    """The GPU cache root the game uses: ISS_GPU_USER_DIR / TLG_GPU_USER_DIR (as the launcher passes it), else user_dir."""
    return Path(environ.get('ISS_GPU_USER_DIR') or environ.get('TLG_GPU_USER_DIR') or user_dir)


def find_input(root: Path, title: str) -> Path | None:
    """This PC's translated module of the selected game: <gpu root>/gpu-14/<title>/0x00000000ce1675e0_*.spv, exact hash."""
    if not title or not all(c.isalnum() for c in title):
        return None
    for path in sorted((Path(root) / SHADER_DIR / title).glob('0x00000000' + PROGRAM + '_*.spv')):
        try:
            if path.is_file() and not path.is_symlink() and path.stat().st_size == WORDS * 4 \
                    and file_sha256(path) == ORIGINAL:
                return path
        except OSError:
            continue
    return None


def plan_path(tool_dir: Path) -> Path:
    return tool_dir / 'ce1675e0-v8-plan.json'   # shipped beside the tools (frozen-launcher safe)


def check_tools(tool_dir: Path, verify_hashes=True) -> dict:
    found = {}
    for name, want in TOOLS.items():
        path = tool_dir / name
        if not path.is_file():
            raise NotReady('tool missing: ' + name)
        if verify_hashes and file_sha256(path) != want:
            raise NotReady('tool identity mismatch: ' + name)
        found[name] = str(path)
    return found


def generation_key(plan: dict) -> str:
    return sha256(v8_recipe.canonical({'recipe': v8_recipe.RECIPE, 'entry_version': ENTRY_VERSION,
                                       'worker': WORKER_VERSION, 'input': ORIGINAL, 'plan': plan, 'tools': TOOLS,
                                       'result': QUALIFIED_RESULT}))


def entry_name(input_bytes: bytes) -> str:
    return '%s.%d.%s.spv' % (PROGRAM, WORDS, fnv1a64(input_bytes))


def expected_receipt(key: str, input_bytes: bytes) -> dict:
    return {'state': 'READY', 'key': key, 'entry_version': ENTRY_VERSION, 'worker': WORKER_VERSION,
            'recipe': v8_recipe.RECIPE, 'input_sha256': ORIGINAL, 'input_fnv1a64': fnv1a64(input_bytes),
            'result_sha256': QUALIFIED_RESULT, 'file': entry_name(input_bytes)}


def read_json(path: Path) -> dict | None:
    try:
        value = json.loads(path.read_text(encoding='utf-8'))
        return value if isinstance(value, dict) else None
    except (OSError, ValueError):
        return None


def ready(entry: Path, key: str, input_bytes: bytes) -> bool:
    receipt = read_json(entry / 'receipt.json')
    expected = expected_receipt(key, input_bytes)
    if not receipt or any(receipt.get(k) != v for k, v in expected.items()):
        return False
    try:
        path = entry / expected['file']
        return path.is_file() and not path.is_symlink() and file_sha256(path) == QUALIFIED_RESULT
    except OSError:
        return False


def write_json(path: Path, value: dict):
    tmp = path.with_name(path.name + '.%s.tmp' % secrets.token_hex(4))
    tmp.write_text(json.dumps(value), encoding='utf-8')
    os.replace(tmp, path)


# ------------------------------------------------------------------ Windows process containment (fail closed)
class _Job:
    """A job object (KILL_ON_JOB_CLOSE) owning every tool process. Children start SUSPENDED, are assigned, then
    resumed, so nothing runs outside the job; any failure to set this up refuses the generation."""

    def __init__(self):
        import ctypes
        import ctypes.wintypes as wt
        self.ctypes = ctypes
        k32 = ctypes.WinDLL('kernel32', use_last_error=True)
        ntdll = ctypes.WinDLL('ntdll')
        k32.CreateJobObjectW.argtypes = [ctypes.c_void_p, wt.LPCWSTR]
        k32.CreateJobObjectW.restype = wt.HANDLE
        k32.SetInformationJobObject.argtypes = [wt.HANDLE, ctypes.c_int, ctypes.c_void_p, wt.DWORD]
        k32.SetInformationJobObject.restype = wt.BOOL
        k32.AssignProcessToJobObject.argtypes = [wt.HANDLE, wt.HANDLE]
        k32.AssignProcessToJobObject.restype = wt.BOOL
        k32.TerminateJobObject.argtypes = [wt.HANDLE, wt.UINT]
        k32.TerminateJobObject.restype = wt.BOOL
        k32.CloseHandle.argtypes = [wt.HANDLE]
        k32.CloseHandle.restype = wt.BOOL
        ntdll.NtResumeProcess.argtypes = [wt.HANDLE]
        ntdll.NtResumeProcess.restype = ctypes.c_long
        self.k32, self.ntdll = k32, ntdll

        class Basic(ctypes.Structure):
            _fields_ = [('PerProcessUserTimeLimit', ctypes.c_longlong), ('PerJobUserTimeLimit', ctypes.c_longlong),
                        ('LimitFlags', wt.DWORD), ('MinimumWorkingSetSize', ctypes.c_size_t),
                        ('MaximumWorkingSetSize', ctypes.c_size_t), ('ActiveProcessLimit', wt.DWORD),
                        ('Affinity', ctypes.c_size_t), ('PriorityClass', wt.DWORD), ('SchedulingClass', wt.DWORD)]

        class Ext(ctypes.Structure):
            _fields_ = [('Basic', Basic), ('Io', ctypes.c_ulonglong * 6), ('ProcessMemoryLimit', ctypes.c_size_t),
                        ('JobMemoryLimit', ctypes.c_size_t), ('PeakProcessMemoryUsed', ctypes.c_size_t),
                        ('PeakJobMemoryUsed', ctypes.c_size_t)]

        self.handle = k32.CreateJobObjectW(None, None)
        if not self.handle:
            raise NotReady('process containment unavailable (CreateJobObject %d)' % ctypes.get_last_error(), True)
        info = Ext()
        info.Basic.LimitFlags = 0x2000  # JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
        if not k32.SetInformationJobObject(self.handle, 9, ctypes.byref(info), ctypes.sizeof(info)):
            self.close()
            raise NotReady('process containment unavailable (SetInformationJobObject)', True)

    def run(self, argv, cwd, env, log, timeout):
        """Starts argv suspended, assigns it to the job, resumes it; waits; on timeout ends and reaps it."""
        child = subprocess.Popen(argv, cwd=cwd, env=env, stdout=log, stderr=subprocess.STDOUT,
                                 stdin=subprocess.DEVNULL, creationflags=0x00000004 | 0x08000000)  # SUSPENDED|NO_WINDOW
        process = int(child._handle)  # the process handle subprocess keeps (PROCESS_ALL_ACCESS)
        if not self.k32.AssignProcessToJobObject(self.handle, process) or self.ntdll.NtResumeProcess(process) != 0:
            child.kill()
            child.wait(10)
            raise NotReady('process containment failed for ' + Path(argv[0]).name, True)
        try:
            return child.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            self.k32.TerminateJobObject(self.handle, 1)
            child.wait(10)   # reaped
            raise NotReady(Path(argv[0]).name + ' timed out', True)

    def close(self):
        if self.handle:
            self.k32.TerminateJobObject(self.handle, 1)
            self.k32.CloseHandle(self.handle)
            self.handle = None


def _generate(input_bytes: bytes, plan: dict, tools: dict, work: Path, deadline: float) -> bytes:
    """The recipe of v8_recipe.generate() (same steps/arguments/guards) with a controlled child environment
    (tool folder + System32 only, private TEMP), job containment and a total deadline."""
    system32 = os.path.join(os.environ.get('SystemRoot', r'C:\Windows'), 'System32')
    tool_dir = str(Path(tools['glslc.exe']).parent)
    tmp = work / 'tmp'
    tmp.mkdir()
    env = {'PATH': tool_dir + os.pathsep + system32, 'SystemRoot': os.environ.get('SystemRoot', r'C:\Windows'),
           'TEMP': str(tmp), 'TMP': str(tmp)}
    job = _Job()
    step = [0]

    def run(name, *args):
        remaining = deadline - time.monotonic()
        if remaining <= 1:
            raise NotReady('generation deadline', True)
        with open(work / ('%02d-%s.log' % (step[0], name)), 'wb') as log:
            step[0] += 1
            code = job.run([tools[name + '.exe'], *map(str, args)], work, env, log, min(TOOL_TIMEOUT_S, remaining))
        if code:
            raise NotReady('%s failed (%d)' % (name, code))

    def validate(name):
        run('spirv-val', '--target-env', 'vulkan1.3', work / name)

    try:
        (work / 'original.spv').write_bytes(input_bytes)
        validate('original.spv')
        run('spirv-cross', '--vulkan-semantics', '--version', '460', work / 'original.spv', '--output', work / 'roundtrip.comp')
        run('glslc', '--target-env=vulkan1.3', '-O', '-fshader-stage=compute', work / 'roundtrip.comp', '-o', work / 'v0.spv')
        validate('v0.spv')
        run('spirv-dis', work / 'v0.spv', '-o', work / 'v0.spvasm')
        fixed = v8_recipe.correct((work / 'v0.spvasm').read_text(encoding='utf-8'), plan['atomic_stage'],
                                  {'OpAtomicUMin': 'OpAtomicSMin', 'OpAtomicUMax': 'OpAtomicSMax'}, v8_recipe.ATOMS)
        (work / 'v4.spvasm').write_text(fixed, encoding='ascii')
        run('spirv-as', '--target-env', 'vulkan1.3', work / 'v4.spvasm', '-o', work / 'v4.spv')
        validate('v4.spv')
        (work / 'v7.spvasm').write_text(v8_recipe.restore_float_mode(fixed), encoding='ascii')
        run('spirv-as', '--target-env', 'vulkan1.3', work / 'v7.spvasm', '-o', work / 'v7.spv')
        validate('v7.spv')
        run('spirv-dis', work / 'v7.spv', '-o', work / 'v7.dis.spvasm')
        final = v8_recipe.correct((work / 'v7.dis.spvasm').read_text(encoding='utf-8'), plan['compare_stage'],
                                  {'OpFUnordNotEqual': 'OpFOrdNotEqual'}, v8_recipe.COMPARES)
        (work / 'v8.spvasm').write_text(final, encoding='ascii')
        run('spirv-as', '--target-env', 'vulkan1.3', work / 'v8.spvasm', '-o', work / 'candidate.spv')
        validate('candidate.spv')
        return (work / 'candidate.spv').read_bytes()
    except v8_recipe.Refused as error:
        raise NotReady('recipe refused: %s' % error)
    finally:
        job.close()


# ------------------------------------------------------------------ ownership, cleanup, runtime recovery
def _pid_alive(pid: int) -> bool:
    if pid <= 0:
        return False
    if sys.platform != 'win32':   # the real platform (tests may simulate os.name)
        try:
            os.kill(pid, 0)
            return True
        except OSError:
            return False
    import ctypes
    import ctypes.wintypes as wt
    k32 = ctypes.WinDLL('kernel32', use_last_error=True)
    k32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
    k32.OpenProcess.restype = wt.HANDLE
    k32.GetExitCodeProcess.argtypes = [wt.HANDLE, ctypes.POINTER(wt.DWORD)]
    k32.GetExitCodeProcess.restype = wt.BOOL
    k32.CloseHandle.argtypes = [wt.HANDLE]
    handle = k32.OpenProcess(0x1000, False, pid)  # PROCESS_QUERY_LIMITED_INFORMATION
    if not handle:
        return False
    code = wt.DWORD()
    alive = bool(k32.GetExitCodeProcess(handle, ctypes.byref(code))) and code.value == 259  # STILL_ACTIVE
    k32.CloseHandle(handle)
    return alive


def _is_link(path: Path) -> bool:
    try:
        if path.is_symlink():
            return True
        is_junction = getattr(path, 'is_junction', None)
        if is_junction and is_junction():
            return True
        attrs = getattr(os.lstat(path), 'st_file_attributes', 0)
        return bool(attrs & getattr(stat, 'FILE_ATTRIBUTE_REPARSE_POINT', 0x400))
    except OSError:
        return False


def _remove_tree(path: Path):
    """Deletes a work folder without ever following a symlink/junction out of it."""
    if not path.exists() and not _is_link(path):
        return
    if _is_link(path) or not path.is_dir():
        try:
            path.rmdir() if path.is_dir() else path.unlink()
        except OSError:
            pass
        return
    for child in list(path.iterdir()):
        _remove_tree(child)
    try:
        path.rmdir()
    except OSError:
        pass


def _owner_pid(name: str) -> int:
    parts = name.split('-')
    return int(parts[1]) if len(parts) >= 3 and parts[1].isdigit() else -1


def _take_lock(lock: Path) -> bool:
    """Single flight: the lock names its owner; a lock whose owner is no longer running is taken over."""
    for _ in range(2):
        try:
            fd = os.open(lock, os.O_CREAT | os.O_EXCL | os.O_WRONLY)
        except FileExistsError:
            owner = read_json(lock) or {}
            if _pid_alive(int(owner.get('pid', -1))):
                return False
            try:
                lock.unlink()
            except OSError:
                return False
            continue
        with os.fdopen(fd, 'w', encoding='utf-8') as f:
            json.dump({'pid': os.getpid(), 'since': time.time()}, f)
        return True
    return False


def _recent_logs(log_dir: Path, count: int = 6) -> list:
    try:
        logs = sorted(Path(log_dir).glob('run-*.log'), key=lambda p: p.stat().st_mtime, reverse=True)
        return [p for p in logs[:count] if p.stat().st_size > 0]
    except OSError:
        return []


def _driver_of(text: str) -> str:
    for line in text.splitlines():
        if DRIVER_LINE in line:
            return line.split(DRIVER_LINE, 1)[1].strip()
    return ''


def check_runtime(entry: Path, log_dir: Path | None) -> str | None:
    """None when the entry may be used; else why it stays off. A failure seen in the newest log that used the entry is
    recorded; after a driver change the entry is tried once more (a new eligibility decision, not hardware coverage)."""
    marker = entry / 'RUNTIME_FAILED.json'
    newest_driver = ''
    for log in _recent_logs(log_dir) if log_dir else []:
        try:
            text = log.read_text(encoding='utf-8', errors='replace')
        except OSError:
            continue
        newest_driver = newest_driver or _driver_of(text)
        if entry.name not in text or 'words in place of' not in text:
            continue
        failed = next((m for m in RUNTIME_FAILURES if m in text), None)
        if failed and not marker.exists():
            write_json(marker, {'reason': failed, 'log': log.name, 'driver': _driver_of(text)})
        break
    if marker.exists():
        record = read_json(marker) or {}
        if newest_driver and record.get('driver') and newest_driver != record.get('driver'):
            try:
                marker.unlink()
            except OSError:
                pass
            return None
        return 'the last session with it reported %s; original shader until the driver changes ' \
               '(delete shader-local\\v%d to retry)' % (record.get('reason', 'a failure'), ENTRY_VERSION)
    return None


# ------------------------------------------------------------------ entry point
def prepare(user_dir: Path, port_dir: Path, environ=None, log=print, generate=_generate,
            log_dir: Path | None = None, title: str | None = None) -> dict:
    """Environment additions for the game (ISS_SHADER_SWAP_DIR/EXACT) when a READY local entry exists or was just
    generated; {} otherwise. Never raises: every failure keeps the original shader."""
    try:
        environ = os.environ if environ is None else environ
        if not enabled(environ):
            return {}
        if environ.get('ISS_SHADER_SWAP_DIR'):
            log('Local lighting shader: ISS_SHADER_SWAP_DIR is set explicitly; not used')
            return {}
        if not _supported():
            log('Local lighting shader: not qualified on this system; original shader')
            return {}
        if (Path(user_dir) / 'shader-local' / 'DISABLED').exists():
            log('Local lighting shader: disabled by shader-local/DISABLED; original shader')
            return {}
        return _prepare(Path(user_dir), Path(port_dir), environ, log, generate, log_dir, title)
    except NotReady as error:
        log('Local lighting shader: %s' % error)
        return {}
    except Exception as error:  # never block the game start
        log('Local lighting shader: unexpected %s: %s; original shader' % (type(error).__name__, error))
        return {}


def _prepare(user_dir, port_dir, environ, log, generate, log_dir, title) -> dict:
    source = find_input(gpu_root(user_dir, environ), title or '')
    if source is None:
        raise NotReady('no qualified translated module of this game in the shader cache yet (it is written during '
                       'the first session that reaches the lighting shader, on cards that translate it this way); '
                       'original shader')
    input_bytes = source.read_bytes()
    tool_dir = port_dir / 'tools' / 'shader-local'
    plan = read_json(plan_path(tool_dir))
    if not plan or plan.get('recipe') != v8_recipe.RECIPE or plan.get('original_sha256') != ORIGINAL:
        raise NotReady('recipe plan missing or unknown')
    key = generation_key(plan)
    root = user_dir / 'shader-local' / ('v%d' % ENTRY_VERSION)
    entry = root / key[:16]
    result = {'ISS_SHADER_SWAP_DIR': str(entry), 'ISS_SHADER_SWAP_EXACT': PROGRAM}
    if entry.is_dir():
        reason = check_runtime(entry, log_dir)
        if reason:
            raise NotReady(reason)
    if ready(entry, key, input_bytes):
        try:
            check_tools(tool_dir, verify_hashes=False)
        except NotReady as error:
            log('Local lighting shader: note: %s (not needed now: the entry is ready)' % error)
        log('Local lighting shader: ready (%s)' % key[:16])
        return result
    receipt = read_json(entry / 'receipt.json')
    if receipt and receipt.get('state') == 'FAILED' and receipt.get('key') == key and \
            (not receipt.get('retryable') or int(receipt.get('attempts', 0)) >= MAX_RETRIES):
        raise NotReady('earlier generation failed for this identity (%s); original shader' % receipt.get('reason'))
    tools = check_tools(tool_dir)
    root.mkdir(parents=True, exist_ok=True)
    lock = root / '.lock'
    if not _take_lock(lock):
        raise NotReady('another launcher is preparing the shader; original shader this time')
    work = root / ('tmp-%d-%s' % (os.getpid(), secrets.token_hex(4)))
    try:
        for stale in root.glob('tmp-*'):
            if stale != work and not _pid_alive(_owner_pid(stale.name)):
                _remove_tree(stale)
        work.mkdir()
        started = time.monotonic()
        entry.mkdir(parents=True, exist_ok=True)
        attempts = int(receipt.get('attempts', 0)) + 1 if receipt and receipt.get('key') == key else 1
        try:
            candidate = generate(input_bytes, plan, tools, work, started + TOTAL_DEADLINE_S)
        except NotReady as error:
            write_json(entry / 'receipt.json', {'state': 'FAILED', 'reason': str(error), 'key': key,
                                                'retryable': error.retryable, 'attempts': attempts,
                                                'entry_version': ENTRY_VERSION, 'worker': WORKER_VERSION})
            raise
        except Exception as error:  # an unexpected failure is retried a bounded number of times
            write_json(entry / 'receipt.json', {'state': 'FAILED', 'reason': '%s: %s' % (type(error).__name__, error),
                                                'key': key, 'retryable': True, 'attempts': attempts,
                                                'entry_version': ENTRY_VERSION, 'worker': WORKER_VERSION})
            raise NotReady('generation failed (%s)' % type(error).__name__, True)
        if sha256(candidate) != QUALIFIED_RESULT:
            write_json(entry / 'receipt.json', {'state': 'FAILED', 'reason': 'result is not the qualified module',
                                                'result_sha256': sha256(candidate), 'key': key, 'retryable': False,
                                                'attempts': attempts, 'entry_version': ENTRY_VERSION,
                                                'worker': WORKER_VERSION})
            raise NotReady('generated module is not the qualified one; original shader')
        name = entry_name(input_bytes)
        part = entry / (name + '.%s.tmp' % secrets.token_hex(4))
        part.write_bytes(candidate)
        os.replace(part, entry / name)
        write_json(entry / 'receipt.json', {**expected_receipt(key, input_bytes),
                                            'seconds': round(time.monotonic() - started, 2)})
        log('Local lighting shader: generated in %.1f s (%s)' % (time.monotonic() - started, key[:16]))
        return result
    finally:
        _remove_tree(work)
        try:
            lock.unlink()
        except OSError:
            pass
