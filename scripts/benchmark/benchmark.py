#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Repeatable in-game benchmark: loads a save, replays a scripted route and measures every frame.

    python scripts/benchmark/benchmark.py run --game D:/infamous_game/CUSA00223 --save save-100%.zip
    python scripts/benchmark/benchmark.py history

Each run starts from a fresh copy of the save (the game's autosaves never move the start point),
lets the game continue on its own, and from the moment gameplay is detected replays the route
(TLG_PAD_REPLAY_AUTO). The frame times between the replay's first and last flip come from
TLG_PERF_FRAMES' frames.csv. The shader cache is kept between runs (warm) unless --cold.
Results go to <work>/results/<timestamp>.json and one line per run in <work>/results/history.csv.

Renderer v2 (the Windows default of the launcher): --renderer v2 (default when its probe is built) or --probe <exe>
(for example an RC build's tlg-probe-v2.exe) starts that executable through run.py (TLG_PROBE) with the launcher's v2
defaults; frame times then come from ISS_FRAME_LOG (rows stamped with the wall clock, cut to the route by the
unix_ms printed with "pad replay started/finished") and the route checkpoints are game-only screenshots
(TLG_FRAME_DUMP_TRIGGER). Run it as ONE workload inside the hardware lock: the game is closed by image name.
"""
import argparse, csv, datetime, json, os, re, shutil, statistics, subprocess, sys, time, zipfile
from pathlib import Path

import checkpoints  # same folder (on sys.path when run as a script)

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'port' / 'launcher'))
import infamous_run as LAUNCHER  # the launcher's environment defaults (build_env)

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
PORT = REPO / 'port'
WIN = os.name == 'nt'
PROBE_NAME = 'tlg-probe.exe' if WIN else 'tlg-probe'   # the game's image name; one_run sets it for another probe
# The launcher's locked GPU switches: infamous_run.LOCKED_GPU_ENV in newer launchers (this tree's has none).
LOCKED_GPU_ENV = getattr(LAUNCHER, 'LOCKED_GPU_ENV', {
    'ISS_EAGER_READBACK': '0', 'ISS_WRITE_MERGE': '1', 'ISS_DEFERRED_READBACK': '1', 'ISS_STALE_READBACK': '0',
    'ISS_DRAIN_SLEEP': '1', 'ISS_ASYNC_SHADERS': '0', 'ISS_BACKGROUND_WARMUP': '1'})
START = re.compile(r'pad replay started at flip (\d+)(?: \(unix_ms (\d+)\))?')
FINISH = re.compile(r'pad replay finished at flip (\d+)(?: \(unix_ms (\d+)\))?')
FIELDS = ['time', 'label', 'commit', 'route', 'save', 'run', 'frames', 'seconds', 'avg_fps',
          'median_fps', 'low1_fps', 'low01_fps', 'p99_ms', 'max_ms', 'stutters_50ms',
          'stutters_100ms', 'compiles', 'route_frames', 'route_deviation', 'route_ok', 'env', 'save_kind', 'save_sha256',
          'fps_config', 'engine_fps', 'fps_limit', 'present_mode', 'renderer', 'cache', 'cfg', 'clean', 'min_fps', 'max_fps',
          'pct60', 'pct120', 'pct60_tol', 'pct120_tol', 'guest_frames', 'presented_frames', 'guest_fps', 'presented_fps', 'repeat_share', 'sim_seconds', 'wall_seconds', 'sim_ratio', 'output_resolution', 'camera_m_per_real_s', 'stream_file_opens', 'stream_file_mb', 'upload_mb', 'image_creates', 'clock', 'gpu_busy_ms_mean', 'gpu_util', 'gpu_idle', 'shader_compiles',
          'shader_compile_ms', 'peak_ram_mb', 'peak_vram_mb', 'cpu_cores', 'cpu_ms_per_frame']


def git(*args):
    try:
        return subprocess.run(['git', '-C', str(REPO), *args], capture_output=True, text=True,
                              check=True).stdout.strip()
    except (OSError, subprocess.CalledProcessError):
        return ''


def commit_id():
    head = git('rev-parse', '--short', 'HEAD') or 'unknown'
    return head + ('-dirty' if git('status', '--porcelain', '--untracked-files=no') else '')


# The executable(s) THIS run starts. The game is found, closed and ended by its full image path and process id, never by
# its image name: another installation's game (or the player's own) must survive the benchmark.
GAME_EXES = []


def _norm(path):
    return os.path.normcase(os.path.realpath(str(path)))


def select_game_pids(processes, image_path_of, expected):
    """The pids among `processes` ((pid, image name) pairs) whose full image path is one of `expected`."""
    wanted = {_norm(e) for e in expected}
    pids = []
    for pid, name in processes:
        path = image_path_of(pid)
        if path and _norm(path) in wanted:
            pids.append(pid)
    return pids


if WIN:
    import ctypes
    from ctypes import wintypes

    class _ProcessEntry(ctypes.Structure):
        _fields_ = [('dwSize', wintypes.DWORD), ('cntUsage', wintypes.DWORD), ('th32ProcessID', wintypes.DWORD),
                    ('th32DefaultHeapID', ctypes.c_size_t), ('th32ModuleID', wintypes.DWORD),
                    ('cntThreads', wintypes.DWORD), ('th32ParentProcessID', wintypes.DWORD),
                    ('pcPriClassBase', wintypes.LONG), ('dwFlags', wintypes.DWORD), ('szExeFile', wintypes.WCHAR * 260)]

    def _win_processes(name):
        """(pid, image name) of every process whose image name is `name` (a listing only: nothing is touched)."""
        k = ctypes.windll.kernel32
        k.CreateToolhelp32Snapshot.restype = wintypes.HANDLE
        snap = k.CreateToolhelp32Snapshot(2, 0)   # TH32CS_SNAPPROCESS
        found = []
        entry = _ProcessEntry()
        entry.dwSize = ctypes.sizeof(entry)
        if k.Process32FirstW(snap, ctypes.byref(entry)):
            while True:
                if entry.szExeFile.lower() == name.lower():
                    found.append((int(entry.th32ProcessID), entry.szExeFile))
                if not k.Process32NextW(snap, ctypes.byref(entry)):
                    break
        k.CloseHandle(snap)
        return found

    def _win_image_path(pid):
        k = ctypes.windll.kernel32
        handle = k.OpenProcess(0x1000, False, pid)   # PROCESS_QUERY_LIMITED_INFORMATION
        if not handle:
            return None
        buf = ctypes.create_unicode_buffer(1024)
        size = wintypes.DWORD(len(buf))
        ok = k.QueryFullProcessImageNameW(handle, 0, buf, ctypes.byref(size))
        k.CloseHandle(handle)
        return buf.value if ok else None

    def _win_close_windows(pids):
        """WM_CLOSE to the top-level windows of exactly these processes (a normal close finalizes the frame log)."""
        user32 = ctypes.windll.user32
        sent = []

        def visit(hwnd, _):
            pid = wintypes.DWORD()
            user32.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
            if pid.value in pids:
                user32.PostMessageW(hwnd, 0x10, 0, 0)   # WM_CLOSE
                sent.append(hwnd)
            return True

        user32.EnumWindows(ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)(visit), 0)
        return sent

    def _win_terminate(pid):
        k = ctypes.windll.kernel32
        handle = k.OpenProcess(0x0001, False, pid)   # PROCESS_TERMINATE
        if handle:
            k.TerminateProcess(handle, 1)
            k.CloseHandle(handle)


def game_pids():
    """Process ids of this run's game: the image path is one of GAME_EXES (Windows). On Linux the run's own process group is used."""
    if not WIN or not GAME_EXES:
        return []
    return select_game_pids(_win_processes(PROBE_NAME), _win_image_path, GAME_EXES)


def kill_game(proc):
    """Closes this run's game window first (a normal close finalizes the frame log), then ends only the processes that
    were found by their image path, then the process the benchmark started. Nothing else is touched."""
    if WIN:
        pids = game_pids()
        if pids:
            _win_close_windows(set(pids))
        for _ in range(30):
            if proc.poll() is not None and not game_pids():
                break
            time.sleep(0.5)
        for pid in game_pids():
            _win_terminate(pid)
    else:
        import signal
        try:
            os.killpg(proc.pid, signal.SIGTERM)   # the run's own process group (started with start_new_session)
            time.sleep(10)
            os.killpg(proc.pid, signal.SIGKILL)
        except (ProcessLookupError, PermissionError):
            pass
    try:
        proc.wait(30)
    except subprocess.TimeoutExpired:
        proc.kill()


def game_alive():
    if not WIN:
        return subprocess.run(['pgrep', '-f', 'tlg-probe'], capture_output=True).returncode == 0
    out = subprocess.run(['tasklist', '/FI', f'IMAGENAME eq {PROBE_NAME}', '/NH'], capture_output=True,
                         text=True, errors='replace').stdout
    return PROBE_NAME.lower() in out.lower()


def settle_between_runs(seconds):
    """Before the next run of a batch: the previous game fully gone (this run's executable only), then an optional pause.
    (2026-11-30: the 25 FPS second runs of city-flight were not fixed by any pause; their window
    started without the foreground. focus_game_window fixed them: 29.4 +/- 0.2 over 3 runs.)"""
    for _ in range(120):
        if not (game_pids() if WIN else game_alive()):
            break
        time.sleep(0.5)
    if seconds > 0:
        time.sleep(seconds)


STOP_NAME = 'STOP'   # <work>/STOP: the launcher asks a run to stop (it closes its own game by image path and pid, then exits)


def stop_requested(work):
    return (Path(work) / STOP_NAME).exists()


def focus_game_window():
    """Gives this run's game window the foreground (Windows only). Returns True when it has it.
    Windows refuses SetForegroundWindow from a background process unless the last input came from
    it, so a harmless Alt press and release comes first (the usual workaround)."""
    if not WIN:
        return True
    user32 = ctypes.windll.user32
    pids = set(game_pids())
    found = []

    def visit(hwnd, _):
        if user32.IsWindowVisible(hwnd):
            pid = wintypes.DWORD()
            user32.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
            if pid.value in pids:
                found.append(hwnd)
        return True

    if not pids:
        return False
    user32.EnumWindows(ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)(visit), 0)
    if not found:
        return False
    hwnd = found[0]
    if user32.GetForegroundWindow() == hwnd:
        return True
    user32.keybd_event(0x12, 0, 0, 0)  # VK_MENU down
    user32.keybd_event(0x12, 0, 2, 0)  # KEYEVENTF_KEYUP
    user32.ShowWindow(hwnd, 9)  # SW_RESTORE
    user32.SetForegroundWindow(hwnd)
    return user32.GetForegroundWindow() == hwnd


# ---- Player-data protection ---------------------------------------------------------------------------------------------
# A benchmark may only ever write inside its own work folder (marked, never a player's profile, never reached through a
# junction or symbolic link) and works on a fresh COPY of the chosen save; the save file itself is only read.
WORK_MARKER = '.iss-benchmark-work'          # a work folder is recognised by this file; anything else non-empty is refused
INSTALL_MARKER = '.iss-benchmark-install'    # an install into which --probe may be copied (never the player's own)
STANDARD_SAVE = HERE / 'saves' / 'benchmark.zip'   # the benchmark's own save (standard benchmark); every other save is "custom"


def _real(path):
    return Path(os.path.realpath(str(path)))


def _inside(child, parent):
    child, parent = os.path.normcase(str(_real(child))), os.path.normcase(str(_real(parent)))
    return child == parent or child.startswith(parent.rstrip('\\/') + os.sep)


def _is_link(path):
    """A symbolic link or (Windows) a junction/any reparse point: never followed, never emptied."""
    path = Path(path)
    if os.path.islink(path):
        return True
    if getattr(os.path, 'isjunction', None) and os.path.isjunction(path):
        return True
    try:
        return bool(os.lstat(path).st_file_attributes & 0x400)   # FILE_ATTRIBUTE_REPARSE_POINT
    except (AttributeError, OSError):
        return False


def _contains_link(path):
    """True when `path` or anything below it is a link or junction (checked without following any)."""
    if _is_link(path):
        return True
    if not Path(path).is_dir():
        return False
    with os.scandir(path) as it:
        for entry in it:
            if entry.is_symlink() or _is_link(entry.path) or (entry.is_dir(follow_symlinks=False) and _contains_link(entry.path)):
                return True
    return False


def protected_dirs(install=None):
    """The places that hold a player's data (resolved, links followed): the launcher's user folder (saves, tlg.ini, caches),
    the source tree's and the install's `user`, and the profile the caller's environment names."""
    found = []

    def add(p):
        try:
            if p:
                found.append(_real(p))
        except (OSError, TypeError, ValueError):
            pass
    try:
        add(LAUNCHER.user_dir())
    except Exception:   # a launcher without it: the other places still count
        pass
    add(LAUNCHER.PORT_DIR / 'user')
    add(REPO / 'user')
    if install is not None:
        add(Path(install) / 'user')
    for var in ('ISS_USER_DIR', 'TLG_USER_DIR'):
        add(os.environ.get(var))
    return found


def check_work_dir(work, install=None):
    """Refuses a work folder that is, contains or is reached through a player's data; creates the marked folder."""
    work = Path(work)
    for guarded in protected_dirs(install):
        if _inside(work, guarded) or _inside(guarded, work):
            raise SystemExit(f'--work {work} overlaps the player data folder {guarded}: a benchmark never works there')
    if work.exists():
        if _is_link(work):
            raise SystemExit(f'--work {work} is a link or junction: refusing')
        if any(x.name != WORK_MARKER for x in work.iterdir()) and not (work / WORK_MARKER).is_file():
            raise SystemExit(f'--work {work} is not empty and is not a benchmark folder (no {WORK_MARKER}): refusing to use it')
    work.mkdir(parents=True, exist_ok=True)
    (work / WORK_MARKER).write_text('inFAMOUS benchmark work folder: saves here are disposable copies. Do not put anything else here.\n')
    for name in ('user', 'results', 'reference'):
        sub = work / name
        if sub.exists() and (_is_link(sub) or not _inside(sub, work)):
            raise SystemExit(f'{sub} is a link or leaves the work folder: refusing')


def safe_wipe(user, name):
    """Removes user/<name> only when it is a real folder inside the work folder with no link anywhere in it."""
    target = Path(user) / name
    if not (target.exists() or target.is_symlink()):
        return
    if _is_link(target) or not _inside(target, user) or _contains_link(target):
        raise SystemExit(f'{target} is or contains a link/junction: the benchmark will not delete through it')
    shutil.rmtree(target)


def sha256_file(path):
    import hashlib
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for block in iter(lambda: f.read(1 << 20), b''):
            h.update(block)
    return h.hexdigest()


def save_identity(save):
    """('standard', sha256) for the benchmark's own save, else ('custom', sha256): results of the two are never alike."""
    digest = sha256_file(save)
    standard = STANDARD_SAVE.is_file() and sha256_file(STANDARD_SAVE) == digest
    return ('standard' if standard else 'custom'), digest


def prepare_user(user, save, cold):
    user.mkdir(parents=True, exist_ok=True)
    for name in ('savedata', 'savedata_backups', 'perf-traces', 'screenshots'):   # (v2's *_game_*.png in gpu-N are told apart by time)
        safe_wipe(user, name)
    if cold:
        safe_wipe(user, 'cache')
    # Two layouts: the launcher's export (savedata/1/CUSA00223/...) or the title folder alone
    # (CUSA00223/..., as copied from a PS4 or another install), which goes to savedata/1/.
    with zipfile.ZipFile(save) as z:
        names = z.namelist()
        root = user if all(n.startswith('savedata/') for n in names) else user / 'savedata' / '1'
        if root != user and not all(n.startswith('CUSA') for n in names):
            raise SystemExit(f'{save}: expected savedata/... or CUSA00223/... entries')
        for member in names:
            target = (root / member).resolve()
            if not str(target).startswith(str(user.resolve())) or '..' in Path(member).parts:
                raise SystemExit(f'refusing save zip entry {member!r}')
        root.mkdir(parents=True, exist_ok=True)
        z.extractall(root)


# ---- Frame-rate configurations --------------------------------------------------------------------------------------------
# The engine's step is the REAL frame time capped at 1/60 s (measured 2026-12-01: Delsin's jog is 8.9 m per real second at 60 and
# at 91 FPS; PR #928: slow motion below 60), so no engine-rate patch is needed: the engine rate stays 60 and a configuration is
# only the presenter's limiter. The route clock is the game-time clock (TLG_PAD_FRAMES=2, port/src/iss_route_clock.h), so every
# configuration covers the same route in the same game time. Results still record engine rate, limiter, present mode and clock.
FPS_CONFIGS = {
    'uncapped': {'engine_fps': 60, 'limit': 0},     # no limiter: the machine decides
    '60': {'engine_fps': 60, 'limit': 60},          # stability and frame pacing at the original rate
    '120': {'engine_fps': 60, 'limit': 120},        # high refresh rate stability
    '30': {'engine_fps': 60, 'limit': 30},          # diagnostic only: validates the clock below 60 FPS (the game plays in slow motion)
}
# Clocks (TLG_PAD_FRAMES): wall = the process clock the game itself reads (0): qualified, equal to game time at 30-95 FPS (Delsin 8.9 m per
# real second at 30, 60 and 91 FPS; city_flight 81.5 s / 13.46 m/s at uncapped, 60 and 120). frames = guest frames x 1/engine rate (1;
# the PR's: ahead of the world above 60 FPS, behind it below; kept for comparison with old results). A game-time clock in the runtime was
# tried and refuted (rc9-clock-candidate, parked). Not measured: the engine's own frame-time cap (extremely low FPS).
CLOCKS = {'wall': '0', 'frames': '1'}
DEFAULT_CLOCK = 'wall'
# Uncapped is the default benchmark configuration (qualified 2026-12-01: wall clock, engine rate 60, limiter off); 60 and 120 are optional limits.
DEFAULT_FPS = 'uncapped'
# Heavy diagnostics: a run that has one of these set is marked clean=False (its frame times carry their overhead).
DIAGNOSTIC_ENV = ('ISS_TIMELINE', 'ISS_HEAP_CENSUS', 'ISS_RAM_TRACE', 'ISS_HEAP_SIZES', 'TLG_RAM_REGIONS', 'ISS_MOVIE_TRACE',
                  'ISS_FILM_TRACE', 'ISS_BURST_TRACE', 'TLG_OPEN_TRACE', 'ISS_CAMERA_SCAN', 'ISS_COMMAND_TRACE', 'TLG_WAIT_STATS',
                  'ISS_FRAME_TS', 'TLG_HITCH_REPORT_MS', 'ISS_STALE_TARGET_REPORT', 'ISS_SHOT_AT', 'ISS_CAPTURE_FRAMES',
                  'ISS_CAPTURE_OVERLAY', 'TLG_REGION_TRACE', 'ISS_GPU_PROFILE', 'ISS_PERF_SAMPLER')


def fps_ini_lines(fps, vsync=False):
    """The tlg.ini keys of a configuration (the benchmark's own options file; the player's tlg.ini is never touched)."""
    cfg = FPS_CONFIGS[fps]
    return [f"engine_fps={cfg['engine_fps']}", f"fps_limit={cfg['limit']}", f'vsync={1 if vsync else 0}']


def fps_env(fps, vsync=False):
    """Environment of a configuration, and the variables that must be absent: V-Sync off means a present mode that does not
    wait for the display (Immediate); BB_FPS_LIMIT is set only for the capped configurations, so in 'uncapped' nothing limits."""
    cfg = FPS_CONFIGS[fps]
    env = {'TLG_PRESENT_MODE': 'Fifo' if vsync else 'Mailbox'}   # the packaged launcher may not pass it on: verified from the log
    if cfg['limit']:
        env['BB_FPS_LIMIT'] = str(cfg['limit'])
    return env, ([] if cfg['limit'] else ['BB_FPS_LIMIT'])


def effective_settings(text, clock_hint=None):
    """What the game log says actually applied (the last statement of each): engine rate from the route clock step, the
    presenter's frame limit and where it came from, the present mode, renderer, build."""
    def last(pattern, cast=str):
        found = re.findall(pattern, text, re.M)
        return cast(found[-1]) if found else None
    step = last(r'pad record/replay on game frames \((\d+) us per frame', int)
    clock = 'sim' if re.search(r'us per frame, game-time clock', text) else ('frames' if step else None)
    if clock_hint == 'wall' and not step:
        clock = 'wall'     # TLG_PAD_FRAMES=0 prints no frame step: the route runs on the process clock
    limit = re.findall(r'^VIDEOOUT fps_limit=(\d+)(?: \((BB_FPS_LIMIT|menu)\))?', text, re.M)
    return {
        'engine_fps': round(1e6 / step) if step else None,
        'clock': clock,
        'fps_limit': int(limit[-1][0]) if limit else None,
        'fps_limit_source': (limit[-1][1] or None) if limit else None,
        'present_mode': last(r'^PRESENT_MODE requested: (\w+)'),
        'renderer': 'v2' if 'GPU: renderer v2' in text else 'classic',
        'build': last(r'^Build: (.*?); game '),
        'window': last(r'^Window: (\w+)'),
    }


def verify_config(fps, vsync, effective, allow_accelerated=False):
    """(problems, accelerated). A problem is a difference between the requested configuration and what the log shows."""
    want = FPS_CONFIGS[fps]
    problems = []
    if effective['engine_fps'] is None and effective.get('clock') == 'wall':
        pass    # the wall clock needs no engine step; the engine runs at its own 60
    elif effective['engine_fps'] is None:
        problems.append('the log shows no route clock step (TLG_PAD_FRAMES), so the engine rate is unknown')
    elif effective['engine_fps'] is not None and effective['engine_fps'] != want['engine_fps']:
        problems.append(f"engine rate is {effective['engine_fps']} FPS, the configuration wants {want['engine_fps']} "
                        f"(the frame rate patch for that rate is not applied; tlg.ini engine_fps / the patch files)")
    if effective['fps_limit'] is None:
        problems.append('the log shows no VIDEOOUT fps_limit line')
    elif effective['fps_limit'] != want['limit']:
        problems.append(f"frame limit is {effective['fps_limit']}, the configuration wants {want['limit']}")
    # V-Sync off: any mode that does not wait for the display (Mailbox, the game's default, replaces the queued frame; Immediate
    # tears); V-Sync on: Fifo or FifoRelaxed. Mailbox/Immediate put no ceiling on the rate the game submits frames.
    ok_modes = ('Fifo', 'FifoRelaxed') if vsync else ('Mailbox', 'Immediate')
    if effective['present_mode'] not in ok_modes:
        problems.append(f"present mode is {effective['present_mode']}, V-Sync {'on' if vsync else 'off'} wants one of {'/'.join(ok_modes)}")
    engine, limit = effective['engine_fps'], effective['fps_limit']
    # Above the engine rate the route clock must be the game-time clock; with the old frames x step clock the route runs ahead of the world.
    accelerated = bool(engine and limit is not None and (limit == 0 or limit > engine)
                       and (effective.get('vblank_hz') or 240) > engine and effective.get('clock') not in ('sim', 'wall'))
    if accelerated and not allow_accelerated:
        problems.append('the route clock counts frames x step but the presenter may flip faster than the engine rate: the route would run ahead of the world (use --clock sim)')
    return problems, accelerated


def metrics(intervals_ms, compiles, rows=None):
    frames = len(intervals_ms)
    total = sum(intervals_ms) / 1000
    worst = sorted(intervals_ms, reverse=True)
    def low(fraction):  # average FPS over the slowest fraction of frames
        part = worst[:max(1, int(frames * fraction))]
        return 1000 / statistics.mean(part)
    share = lambda limit_ms: round(100 * sum(i <= limit_ms for i in intervals_ms) / frames, 1)
    m = {
        'frames': frames, 'seconds': round(total, 1),
        'avg_fps': round(frames / total, 1),
        'median_fps': round(1000 / statistics.median(intervals_ms), 1),
        'min_fps': round(1000 / worst[0], 1), 'max_fps': round(1000 / min(intervals_ms), 1),
        'low1_fps': round(low(0.01), 1), 'low01_fps': round(low(0.001), 1),
        'p99_ms': round(worst[max(0, int(frames * 0.01) - 1)], 1), 'max_ms': round(worst[0], 1),
        'stutters_50ms': sum(i > 50 for i in intervals_ms),
        'stutters_100ms': sum(i > 100 for i in intervals_ms),
        # Share of frames at or under the 60 / 120 FPS frame times (strict), and with 5 % tolerance for a limiter's jitter
        'pct60': share(1000 / 60), 'pct120': share(1000 / 120),
        'pct60_tol': share(1000 / 60 * 1.05), 'pct120_tol': share(1000 / 120 * 1.05),
        'compiles': compiles,
    }
    if rows:
        m.update(v2_extra(rows))
    return m


def v2_extra(rows):
    """GPU time/utilisation, shader compilation and peak memory from the V2 frame log rows (ISS_FRAME_LOG, already on in every
    benchmark run: no extra instrumentation). GpuProfileBusyNs is the GPU's busy time per frame; its share of the frame time
    is the utilisation, the rest is idle."""
    def col(name):
        return [int(r.get(name) or 0) for r in rows]
    busy, interval = col('GpuProfileBusyNs'), col('interval_us')
    total_ns = sum(interval) * 1000
    out = {}
    if total_ns:
        util = min(100.0, 100.0 * sum(busy) / total_ns)
        ordered = sorted(busy)
        out.update({'gpu_busy_ms_mean': round(statistics.mean(busy) / 1e6, 2),
                    'gpu_busy_ms_p99': round(ordered[min(len(ordered) - 1, int(len(ordered) * 0.99))] / 1e6, 2),
                    'gpu_util': round(util, 1), 'gpu_idle': round(100.0 - util, 1)})
    out.update({'shader_compiles': sum(col('ShaderCompiles')), 'shader_compile_ms': round(sum(col('ShaderCompileNs')) / 1e6, 1),
                'pipeline_creates': sum(col('PipelineCreates')),
                'stream_file_opens': sum(col('file_opens')), 'stream_file_mb': round(sum(col('file_bytes')) / 1048576, 1),
                'upload_mb': round((sum(col('ImageUploadBytes')) + sum(col('BufferUploadBytes'))) / 1048576, 1), 'image_creates': sum(col('ImageCreates')),
                'pipeline_stall_ms': round(sum(col('PipelineStallNs')) / 1e6, 1),
                'render_passes_mean': round(statistics.mean(col('RenderPasses') or [0]), 1),
                'peak_ram_mb': max(col('ram_private_mb') or [0]), 'peak_ws_mb': max(col('ram_ws_mb') or [0]),
                'peak_vram_mb': max(col('vram_mb') or [0])})
    return out


def guest_frame_stats(guest_csv, t0_us, t1_us, presented, engine_fps, wall_s, route_len_s=None, clock='frames'):
    """Game frames (the guest's submitted frames: the simulation advances once per game frame) against presented frames
    (the presenter's flips, repeats included), from the V2 frame log's .guest.csv rows inside the route window. sim_seconds is
    game frames x the engine step; wall_seconds the real time of the route; their ratio is 1.0 when the game runs in real time."""
    guest = 0
    try:
        with open(guest_csv, newline='') as f:
            for r in csv.DictReader(f):
                try:
                    if r['kind'] == '0' and t0_us < int(r['t_us']) <= t1_us:   # kind 0 = one row per game frame (kind 1 = its flip)
                        guest += 1
                except (KeyError, ValueError, TypeError):
                    pass
    except OSError:
        return {}
    out = {'presented_frames': presented, 'guest_frames': guest}
    if guest and wall_s > 0:
        out['guest_fps'] = round(guest / wall_s, 1)
        out['presented_fps'] = round(presented / wall_s, 1)
        out['repeat_share'] = round(100 * (1 - guest / presented), 1) if presented else None
        out['wall_seconds'] = round(wall_s, 1)
        if clock in ('sim', 'wall') and route_len_s:
            # game-time or wall clock: the route's nominal length over the real time it took (1.0 whatever the frame rate)
            out['sim_seconds'] = round(route_len_s, 1)
            out['sim_ratio'] = round(route_len_s / wall_s, 3)
        elif engine_fps:
            out['sim_seconds'] = round(guest / engine_fps, 1)
            out['sim_ratio'] = round(guest / engine_fps / wall_s, 3)
    return out


def display_record():
    """Refresh rate and size of the primary display (Windows), for the record."""
    if not WIN:
        return {}
    class DM(ctypes.Structure):
        _fields_ = [('name', ctypes.c_wchar * 32), ('spec', wintypes.WORD), ('drv', wintypes.WORD), ('size', wintypes.WORD),
                    ('extra', wintypes.WORD), ('fields', wintypes.DWORD), ('pos', ctypes.c_long * 2), ('orient', wintypes.DWORD),
                    ('fout', wintypes.DWORD), ('color', ctypes.c_short), ('duplex', ctypes.c_short), ('yres_', ctypes.c_short),
                    ('tt', ctypes.c_short), ('collate', ctypes.c_short), ('form', ctypes.c_wchar * 32), ('log', wintypes.WORD),
                    ('bpp', wintypes.DWORD), ('w', wintypes.DWORD), ('h', wintypes.DWORD), ('flags', wintypes.DWORD),
                    ('hz', wintypes.DWORD), ('rest', ctypes.c_byte * 40)]
    dm = DM()
    dm.size = ctypes.sizeof(DM)
    if ctypes.windll.user32.EnumDisplaySettingsW(None, -1, ctypes.byref(dm)):
        return {'display': f'{dm.w}x{dm.h}', 'refresh_hz': int(dm.hz)}
    return {}


def process_cpu_seconds(pids):
    """CPU time (user + kernel, seconds) of these processes, or None: the clean CPU measure (no profiler running)."""
    if not WIN:
        total = 0.0
        for pid in pids:
            try:
                fields = Path(f'/proc/{pid}/stat').read_text().rsplit(')', 1)[1].split()
                total += (int(fields[11]) + int(fields[12])) / os.sysconf('SC_CLK_TCK')
            except (OSError, IndexError, ValueError):
                return None
        return total if pids else None
    k = ctypes.windll.kernel32
    total = 0.0
    for pid in pids:
        handle = k.OpenProcess(0x1000, False, pid)
        if not handle:
            return None
        c, e, kt, ut = (wintypes.FILETIME() for _ in range(4))
        ok = k.GetProcessTimes(handle, ctypes.byref(c), ctypes.byref(e), ctypes.byref(kt), ctypes.byref(ut))
        k.CloseHandle(handle)
        if not ok:
            return None
        to_s = lambda ft: ((ft.dwHighDateTime << 32) | ft.dwLowDateTime) / 1e7
        total += to_s(kt) + to_s(ut)
    return total if pids else None


def detect_diagnostics(env):
    """The heavy diagnostics a run was made with (TLG_PERF_TRACE counts only when '1')."""
    # ISS_GPU_PROFILE=1 is what the runner itself asks for (two GPU timestamps per submission: the GPU-busy columns); 2..4 are diagnostics.
    found = [k for k in DIAGNOSTIC_ENV if env.get(k) not in (None, '', '0') and not (k == 'ISS_GPU_PROFILE' and env.get(k) == '1')]
    if env.get('TLG_PERF_TRACE') == '1':
        found.append('TLG_PERF_TRACE')
    return found


def cache_state(user):
    """'warm' when the user folder already holds a pipeline/shader cache (so this run starts with it), else 'cold'."""
    user = Path(user)
    found = [f for pattern in ('cache/*-jobs.bin', 'gpu-*/*.vkcache') for f in user.glob(pattern) if f.is_file() and f.stat().st_size > (1 << 20)]
    return 'warm' if found else 'cold'


def ini_values(path, keys):
    out = {}
    try:
        for line in Path(path).read_text(encoding='utf-8', errors='replace').splitlines():
            k, sep, v = line.strip().partition('=')
            if sep and k in keys:
                out[k] = v
    except OSError:
        pass
    return out


CONFIG_KEYS = ('iss_native_output', 'iss_native_percent', 'iss_native_hud_edges', 'iss_native_ui_16_9', 'iss_temporal_mode',
               'render_resolution', 'engine_fps', 'fps_limit', 'vsync', 'lod_scale', 'upscaler', 'preset', 'display_mode')


_HARDWARE = None


def hardware_record():
    """CPU, GPU (name, VRAM, driver), RAM, OS: the launcher's own hardware report (bench_results), once per invocation."""
    global _HARDWARE
    if _HARDWARE is None:
        try:
            import bench_results
            try:
                _HARDWARE = bench_results.full_hardware()      # includes the GPU through vulkaninfo (seconds)
            except Exception:
                _HARDWARE = bench_results.quick_hardware()
        except Exception as error:
            _HARDWARE = {'error': str(error)}
    return _HARDWARE


def launcher_settings_record(appdata):
    """The launcher settings that shape a run (graphics preset, GPU readbacks, window mode), read from the isolated profile."""
    keys = ('gpu_readbacks', 'graphics_mode', 'display_mode', 'vsync', 'vram_budget_mb', 'vram_auto', 'precompile_shaders',
            'native_output_auto_second_son', 'v2_lighting_read_window', 'v2_amd_native_passes', 'allow_hdr')
    try:
        settings = json.loads((Path(appdata) / 'infamous-launcher' / 'settings.json').read_text(encoding='utf-8'))
    except (OSError, ValueError, TypeError):
        return {}
    return {k: settings[k] for k in keys if k in settings}


def mods_record(user):
    """Mods enabled in the benchmark's own profile (mods.json / overlay-mods.json); none in a fresh isolated profile."""
    found = {}
    for name in ('mods.json', 'overlay-mods.json'):
        try:
            data = json.loads((Path(user) / name).read_text(encoding='utf-8'))
            found[name] = data.get('enabled', data) if isinstance(data, dict) else data
        except (OSError, ValueError):
            pass
    return found


def config_id(cfg):
    """Short id of what makes results comparable: workload (route/camera, save) and configuration (renderer, frame rate set-up,
    resolution, render scale, present mode). Results with different ids are not equivalent and are never compared."""
    import hashlib
    comparable = {k: cfg.get(k) for k in ('route', 'save_sha256', 'renderer', 'fps_config', 'engine_fps', 'fps_limit',
                                          'present_mode', 'ini', 'god', 'density', 'traffic', 'clock')}
    return hashlib.sha1(json.dumps(comparable, sort_keys=True, default=str).encode()).hexdigest()[:8]


def latest_game_log(install, since):
    """The newest game log (<install>/out/logs/run-*.log) written at or after `since` (time.time()), else None. A packaged
    build's launcher writes the game's output there, not to its own stdout."""
    found = [f for f in (Path(install) / 'out' / 'logs').glob('run-*.log') if f.stat().st_mtime >= since]
    return max(found, key=lambda f: f.stat().st_mtime) if found else None


def v2_route_rows(path, start_ms, finish_ms):
    """The ISS_FRAME_LOG rows (renderer v2: frame,unix_ms,t_us,interval_us,...) stamped inside the route, as dicts, and the
    stamp of the last row. A row cut by the game's exit is skipped."""
    out, last = [], 0
    with open(path, newline='') as f:
        for r in csv.DictReader(f):
            try:
                stamp, interval = int(r['unix_ms']), int(r['interval_us'])
            except (KeyError, TypeError, ValueError):
                continue
            last = stamp
            if start_ms < stamp <= finish_ms:
                out.append(r)
    return out, last


def v2_intervals(path, start_ms, finish_ms):
    """Frame times (ms) of the rows inside the route, and the stamp of the last row."""
    rows, last = v2_route_rows(path, start_ms, finish_ms)
    return [int(r['interval_us']) / 1000 for r in rows], last


def one_run(a, n, user, results, stamp):
    global PROBE_NAME, GAME_EXES
    # --probe: that executable; else, in a dev tree, the launcher's v2 probe (port/out); in a packaged build (--install) the
    # install's own out/tlg-probe-v2.exe.
    probe = Path(a.probe).resolve() if a.probe else (None if a.install else (LAUNCHER.V2_PROBE if a.renderer == 'v2' else None))
    v2 = a.renderer == 'v2' or (probe is not None and 'v2' in probe.name.lower())
    if probe is not None and not probe.is_file():
        raise SystemExit(f'the game executable {probe} does not exist')
    install = Path(a.install).resolve() if a.install else None
    default_name = ('tlg-probe-v2' if v2 else 'tlg-probe') + ('.exe' if WIN else '')
    # In a packaged build the launcher starts out/<default name>: --probe is copied to that name; elsewhere the image is the probe's own.
    PROBE_NAME = default_name if (install is not None or probe is None) else probe.name
    if install is not None:
        GAME_EXES = [install / 'out' / PROBE_NAME]
    elif probe is not None:
        GAME_EXES = [probe]
    else:
        GAME_EXES = [PORT / 'bin' / PROBE_NAME, PORT / 'out' / PROBE_NAME]
    if game_alive():   # a game of that image is already running (this or another installation): never start on top of it
        raise SystemExit(f'{PROBE_NAME} is already running; the benchmark will not start (it ends only its own game, by path and pid)')
    cache_before = 'cold' if (a.cold and n == 0) else cache_state(user)
    prepare_user(user, a.save, a.cold and n == 0)
    # A fresh options file every run: the game saves what the Insert menu changes into it, and a
    # change made during one run (display mode, frame limit, ...) must not leak into the next.
    config = user / 'bench.ini'
    config.unlink(missing_ok=True)
    if a.config:
        shutil.copy(a.config, config)
    else:
        # The launcher's defaults (backports_table.py), not run.py's: run.py alone starts with
        # stale (one frame late) GPU readbacks and async shaders, and the game's exposure meter,
        # read back from the GPU, then washes bright scenes out (the heavy save, 2026-11-29).
        config.write_text('# benchmark: the launcher defaults\n'
                          'stale_readback=0\ndeferred_readback=1\nasync_shaders=0\n', encoding='utf-8')
    # The frame-rate configuration (engine rate, limiter, V-Sync) goes into the benchmark's own options file: the player's
    # tlg.ini and launcher preferences are never touched, and every run starts from the same file.
    with open(config, 'a', encoding='utf-8') as f:
        f.write('\n'.join(fps_ini_lines(a.fps, a.vsync == 'on')) + '\n')
    if a.god:
        # Delsin's health refilled (the port's cheat), so a fight scenario is not cut short by his death
        with open(config, 'a', encoding='utf-8') as f:
            f.write('cheat_health=1\n')
    log = results / f'{stamp}-run{n}.log'
    frame_log = results / f'{stamp}-run{n}-frames-v2.csv'
    env = dict(os.environ)
    # What the launcher's Play sets (infamous_run.build_env), so the benchmark measures what a
    # player sees: precise GPU readbacks (ISS_READBACKS=2; the probe alone defaults to relaxed and
    # the game's exposure meter, a GPU readback, then washes bright scenes out), the locked GPU
    # switches and the launcher's defaults. Explicit variables (--env, the shell) still win.
    for key, value in {**LAUNCHER.DEFAULT_ENV, **LOCKED_GPU_ENV,
                       'ISS_READBACKS': str(LAUNCHER.DEFAULT_SETTINGS.get('gpu_readbacks', '2'))}.items():
        env.setdefault(key, value)
    env.update({
        'TLG_GAME_DIR': str(a.game), 'ISS_USER_DIR': str(user),
        'TLG_CONFIG': str(config),
        # As the launcher (infamous_run.py allow_hdr, on by default): the game's own HDR option
        # works when Windows HDR is on; without it a save made in HDR comes out washed out.
        'BB_HDR': '1' if a.hdr else '0',
        'TLG_FRAME_STATS': '1', 'TLG_PERF_FRAMES': '1', 'TLG_PERF_TRACE': '0',
        'TLG_PAD_REPLAY': str(a.route), 'TLG_PAD_REPLAY_AUTO': '1',
        # The route runs on game frames, not the wall clock: same inputs on the same frames, so
        # Delsin takes the same path at any frame rate (runtime_pad.c route_clock_us).
        'TLG_PAD_FRAMES': CLOCKS[a.clock],
        # On screen: the benchmark panel (scene, progress, live avg / 1% low, frame time graph) and
        # the performance overlay with every item (FPS, frame time, GPU, CPU, RAM, VRAM).
        'TLG_BENCH': '1', 'TLG_BENCH_TITLE': f'inFAMOUS Second Son benchmark: {(a.camera or a.route).stem}',
        'TLG_SHOW_FPS': '1', 'TLG_OVERLAY_ITEMS': '127',
        # Fixed random seeds at gameplay (port/src/iss_bench_seed.h): the game's libc rand() and
        # Wwise; 0 leaves the game's own (clock) seeds.
        **({'TLG_BENCH_SEED': str(a.seed)} if a.seed else {}),
        # Stress: more pedestrians, traffic and parked cars (port/src/iss_bench_density.h).
        **({'TLG_BENCH_DENSITY': str(a.density)} if a.density else {}),
        **({'TLG_BENCH_TRAFFIC': str(a.traffic)} if a.traffic else {}),
        # Delsin's actions at route times: teleport / snap / walk (port/src/iss_bench_actions.h).
        **({'ISS_BENCH_ACTIONS': str(Path(a.actions).resolve())} if a.actions else {}),
        # Delsin keeps full health (port/src/iss_bench_actions.h, CURRENT_HIT_POINTS +0xc04)
        **({'ISS_BENCH_GOD': '1'} if a.god else {}),
    })
    if v2:
        # Renderer v2: the launcher's own defaults for it (gpu_v2/defaults.env, the shader index's game folder, native
        # passes), and its per-frame CSV instead of the classic TLG_PERF_FRAMES trace. Explicit variables still win.
        if install is None:   # a packaged build's launcher applies its own gpu_v2/defaults.env
            settings = dict(LAUNCHER.DEFAULT_SETTINGS, game_dir=str(a.game))
            for key, value in LAUNCHER.renderer_v2_env(settings).items():
                env.setdefault(key, value)
        env.pop('TLG_PERF_FRAMES', None)
        env['ISS_FRAME_LOG'] = str(frame_log)
        # The default is off (smoke regression of 11-24: gpu_v2/defaults.env); the GPU-busy columns of the results need level 1.
        env.setdefault('ISS_GPU_PROFILE', '1')
    present_env, absent = fps_env(a.fps, a.vsync == 'on')
    for key in absent:
        env.pop(key, None)       # nothing from the shell may limit an uncapped run
    env.update(present_env)
    if probe is not None:
        env['TLG_PROBE'] = str(probe)
    shots = results / f'{stamp}-run{n}-checkpoints'
    if a.checkpoint_ms > 0:
        shots.mkdir(exist_ok=True)
        env.update({'TLG_PAD_CHECKPOINT_MS': str(a.checkpoint_ms), 'TLG_DUMP_DIR': str(shots),
                    'TLG_FRAME_DUMP_TRIGGER': str(user / 'checkpoint.trigger')})
    for item in a.env:
        key, _, value = item.partition('=')
        env[key] = value
    cwd = PORT
    if install is not None:
        # A packaged build (frozen launcher + out/, e.g. the benchmark install): the game starts as the launcher's Play does
        # (--play), with the game's own log under <install>/out/logs. --probe replaces the install's renderer v2 executable.
        launcher_exe = install / 'inFAMOUS Second Son.exe'
        if not launcher_exe.is_file():
            raise SystemExit(f'no launcher {launcher_exe} in the install')
        if probe is not None and _norm(probe) != _norm(install / 'out' / PROBE_NAME):
            if not (install / INSTALL_MARKER).is_file():
                raise SystemExit(f'{install} is not marked as a benchmark install (no {INSTALL_MARKER}): --probe would replace its game executable, so the benchmark will not touch it')
            shutil.copy2(probe, install / 'out' / PROBE_NAME)
        if a.appdata:
            env['APPDATA'] = str(Path(a.appdata).resolve())
        env['TLG_USER_DIR'] = str(user)
        env.pop('TLG_PROBE', None)
        command, cwd = [str(launcher_exe), '--play', '--game', str(a.game)], install
    elif WIN:
        env['PATH'] = str(Path(a.msys) / 'clang64' / 'bin') + os.pathsep + env['PATH']
        command = [sys.executable, str(PORT / 'run.py')]
    else:
        command = ['bash', str(PORT / 'run.sh')]
    print(f'run {n + 1}/{a.runs}: starting the game ({PROBE_NAME}, log {log})', flush=True)
    run_started = time.time()
    with open(log, 'w', encoding='utf-8', errors='replace') as out:
        proc = subprocess.Popen(command, cwd=cwd, env=env, stdout=out, stderr=subprocess.STDOUT,
                                stdin=subprocess.DEVNULL, **({} if WIN else {'start_new_session': True}))
    start = finish = start_ms = finish_ms = None
    cpu_start = cpu_end = None
    effective, accelerated = {}, False
    focused = not a.focus
    deadline = time.time() + a.timeout
    try:
        while time.time() < deadline:
            time.sleep(1)
            if stop_requested(user.parent):
                raise SystemExit('stopped on request')   # the finally below ends this run's own game
            if not focused and focus_game_window():
                focused = True
                print('  game window in the foreground', flush=True)
            game_log = latest_game_log(install, run_started) if install is not None else log
            text = game_log.read_text(errors='replace') if game_log else ''
            if start is None and (m := START.search(text)):
                start, start_ms = int(m.group(1)), (int(m.group(2)) if m.group(2) else None)
                print(f'  gameplay reached, route started at flip {start}', flush=True)
                cpu_start = (time.time(), process_cpu_seconds(game_pids()))
                effective = effective_settings(text, a.clock)
                effective['vblank_hz'] = int(env['BB_VBLANK_HZ']) if env.get('BB_VBLANK_HZ', '').isdigit() else None
                problems, accelerated = verify_config(a.fps, a.vsync == 'on', effective, a.allow_accelerated)
                print(f"  effective: clock {effective['clock']}, engine {effective['engine_fps'] or 'own rate (60)'} FPS, frame limit {effective['fps_limit']} "
                      f"({effective['fps_limit_source']}), present mode {effective['present_mode']}, renderer {effective['renderer']}", flush=True)
                if problems and not a.allow_mismatch:
                    raise SystemExit('the requested configuration is not what the game runs: ' + '; '.join(problems) +
                                     ' (--allow-mismatch records the run as it is; --allow-accelerated accepts a faster-than-real-time engine)')
            if (m := FINISH.search(text)):
                finish, finish_ms = int(m.group(1)), (int(m.group(2)) if m.group(2) else None)
                cpu_end = (time.time(), process_cpu_seconds(game_pids()))
                break
            if proc.poll() is not None:
                raise SystemExit(f'the game exited ({proc.returncode}) before the route finished; see {log}')
        else:
            raise SystemExit(f'timed out after {a.timeout} s (route started: {start is not None}); see {log}')
        time.sleep(3)  # a few more frames so the window's last ones are written
    finally:
        kill_game(proc)
    if v2:
        if start_ms is None or finish_ms is None:
            raise SystemExit(f'the game log has no unix_ms on the pad replay lines (an older build?); see {log}')
        if not frame_log.is_file():
            raise SystemExit(f'no frame log {frame_log} (ISS_FRAME_LOG); see {log}')
        v2_rows, last_ms = v2_route_rows(frame_log, start_ms, finish_ms)
        guest_stats = guest_frame_stats(str(frame_log) + '.guest.csv', int(v2_rows[0]['t_us']) if v2_rows else 0,
                                        int(v2_rows[-1]['t_us']) if v2_rows else 0, len(v2_rows), effective.get('engine_fps'),
                                        (finish_ms - start_ms) / 1000, route_len_s=a.route_len_s, clock=effective.get('clock'))
        intervals = [int(r['interval_us']) / 1000 for r in v2_rows]
        if last_ms < finish_ms - 1500:
            print(f'  warning: the frame log ends {finish_ms - last_ms} ms before the route end')
        traces = [frame_log]
    else:
        traces = sorted((user / 'perf-traces').glob('session-*/frames.csv'))
        if not traces:
            raise SystemExit(f'no frames.csv under {user / "perf-traces"}')
        rows = [r for r in csv.DictReader(l for l in open(traces[-1]) if not l.startswith('#'))]
        intervals = [int(r['interval_ns']) / 1e6 for r in rows if start < int(r['frame']) <= finish]
        last = int(rows[-1]['frame']) if rows else 0
        if last < finish:
            print(f'  warning: frames.csv ends at frame {last}, before the route end ({finish})')
    if len(intervals) < 100:
        raise SystemExit(f'only {len(intervals)} frames in the route window; see {log}')
    # Shader compiles during the route: the Frame stats lines after the route started.
    game_log = latest_game_log(install, run_started) if install is not None else log
    text = game_log.read_text(errors='replace')
    if install is not None:
        shutil.copy(game_log, results / f'{stamp}-run{n}-game.log')
    route_part = text[START.search(text).end():FINISH.search(text).start()]
    compiles = sum(int(x) for x in re.findall(r'(\d+) shader/pipeline compiles', route_part))
    shutil.copy(traces[-1], results / f'{stamp}-run{n}-frames.csv')
    m = metrics(intervals, compiles, v2_rows if v2 else None)
    if v2:
        m.update(guest_stats)
    m['route_frames'] = len(intervals) if v2 else finish - start   # v2: game frames shown in the route
    if cpu_start and cpu_end and cpu_start[1] is not None and cpu_end[1] is not None and cpu_end[0] > cpu_start[0]:
        used = cpu_end[1] - cpu_start[1]      # about 1 s resolution at each end of the route
        m['cpu_cores'] = round(used / (cpu_end[0] - cpu_start[0]), 2)
        m['cpu_ms_per_frame'] = round(used * 1000 / len(intervals), 2)
    if a.camera_len_m and m.get('wall_seconds'):
        m['camera_m_per_real_s'] = round(a.camera_len_m / m['wall_seconds'], 2)     # equal in every configuration when the clock is right
    diag = detect_diagnostics(env)
    cfg = {'route': (a.camera or a.route).stem, 'fps_config': a.fps, 'vsync': a.vsync, 'engine_fps': effective.get('engine_fps'),
           'fps_limit': effective.get('fps_limit'), 'fps_limit_source': effective.get('fps_limit_source'),
           'present_mode': effective.get('present_mode'), 'renderer': effective.get('renderer'), 'build': effective.get('build'),
           'accelerated': accelerated, 'save': a.save.name, 'save_kind': a.save_kind, 'save_sha256': a.save_sha256,
           'cache': cache_before, 'god': bool(a.god), 'density': a.density, 'traffic': a.traffic, 'diagnostics': diag,
           'ini': {**ini_values(config, CONFIG_KEYS), **ini_values(user / 'tlg.ini', CONFIG_KEYS)},
           'game_exe_sha256': sha256_file(install / 'out' / PROBE_NAME) if install is not None and (install / 'out' / PROBE_NAME).is_file() else None,
           'hardware': hardware_record(), 'launcher_settings': launcher_settings_record(a.appdata), 'mods': mods_record(user)}
    m['config'] = cfg
    cfg['display'] = display_record()
    cfg['id'] = config_id(cfg)
    cfg['clock'] = effective.get('clock')
    m.update({'clock': cfg['clock'], 'fps_config': a.fps, 'engine_fps': cfg['engine_fps'], 'fps_limit': cfg['fps_limit'], 'present_mode': cfg['present_mode'],
              'renderer': cfg['renderer'], 'cache': cache_before, 'cfg': cfg['id'], 'clean': not diag and not accelerated})
    if a.checkpoint_ms > 0:
        m['checkpoints'] = (checkpoints.collect_png(user, shots, since=run_started) if v2
                            else checkpoints.convert(shots))
        shots_png = sorted(shots.glob('checkpoint-*.png'))
        if shots_png and checkpoints.Image is not None:   # the game-only capture is what is presented: the output resolution
            m['config']['output_resolution'] = m['output_resolution'] = 'x'.join(map(str, checkpoints.Image.open(shots_png[0]).size))
    # Segments of 600 frames (10 s of game time): with the route on game frames each segment is
    # the same stretch of the route in every run, so builds compare segment by segment.
    m['segments_fps'] = [round(len(c) / (sum(c) / 1000), 1)
                         for c in (intervals[i:i + 600] for i in range(0, len(intervals), 600)) if len(c) > 60]
    return m


def camera_length_m(path):
    """Length (m) of the camera path's polyline (points: t x y z ... in cm)."""
    pts = []
    for line in path.read_text().splitlines():
        parts = line.split()
        if len(parts) == 7 and not line.lstrip().startswith('#'):
            try:
                pts.append((float(parts[1]), float(parts[2]), float(parts[3])))
            except ValueError:
                pass
    return sum(((a[0]-b[0])**2 + (a[1]-b[1])**2 + (a[2]-b[2])**2) ** 0.5 for a, b in zip(pts, pts[1:])) / 100


def route_length_s(route):
    """Nominal length (s) of a route file: its last sample's time."""
    last = 0
    for line in Path(route).read_text().splitlines():
        parts = line.split()
        if len(parts) == 8 and parts[0].isdigit():
            last = max(last, int(parts[0]))
    return last / 1000


def camera_duration(path):
    """Seconds of a camera path (the time of its last point)."""
    last = 0.0
    for line in path.read_text().splitlines():
        parts = line.split()
        if len(parts) == 7 and not line.lstrip().startswith('#'):
            try:
                last = max(last, float(parts[0]))
            except ValueError:
                pass
    if last <= 0:
        raise SystemExit(f'no path points in {path}')
    return last


def cmd_run(a):
    a.game, a.save, a.route = Path(a.game).resolve(), Path(a.save).resolve(), Path(a.route).resolve()
    if a.camera:
        # Camera on rails: the path drives the camera; the route is only the clock (neutral
        # input for as long as the path lasts) that starts it at gameplay.
        a.camera = Path(a.camera).resolve()
        duration = camera_duration(a.camera)
        a.route = Path(a.work).resolve() / f'{a.camera.stem}.route'
        check_work_dir(Path(a.work).resolve(), Path(a.install) if a.install else None)
        a.route.parent.mkdir(parents=True, exist_ok=True)
        idle = '0 128 128 128 128 0 0'
        a.route.write_text(f'0 {idle}\n{int(duration * 1000) + 1000} {idle}\n')
        a.camera_len_m = camera_length_m(a.camera)
        a.env = [f'ISS_BENCH_CAMERA={a.camera}', *a.env]
    if not (a.game / 'eboot.bin').is_file():
        raise SystemExit(f'no eboot.bin in {a.game}')
    work = Path(a.work).resolve()
    check_work_dir(work, Path(a.install) if a.install else None)
    user, results = work / 'user', work / 'results'
    results.mkdir(parents=True, exist_ok=True)
    a.route_len_s = route_length_s(a.route)
    a.camera_len_m = getattr(a, 'camera_len_m', None)
    a.save_kind, a.save_sha256 = save_identity(a.save)   # the save is only read; every run unpacks its own copy into <work>/user
    stamp = datetime.datetime.now().strftime('%Y%m%d-%H%M%S')
    commit = commit_id()
    if a.warmup:
        print('warm-up run (not measured): fills the shader cache')
        one_run(a, 0, user, results, stamp + '-warmup')
    runs = []
    for n in range(a.runs):
        if stop_requested(work):
            raise SystemExit('stopped on request')
        if n or a.warmup:
            settle_between_runs(a.settle)
        m = one_run(a, n, user, results, stamp)
        runs.append(m)
        print(f'  avg {m["avg_fps"]} FPS, 1% low {m["low1_fps"]}, 0.1% low {m["low01_fps"]}, '
              f'p99 {m["p99_ms"]} ms, max {m["max_ms"]} ms, stutters >50 ms {m["stutters_50ms"]}, '
              f'compiles {m["compiles"]}, route frames {m["route_frames"]}', flush=True)
        print('  per 10 s of the route:', ' '.join(f'{x:.0f}' for x in m['segments_fps']), flush=True)
        print(f"  min {m['min_fps']} / max {m['max_fps']} FPS; frames <=16.667 ms {m['pct60']}% (+5% tol {m['pct60_tol']}%), <=8.333 ms {m['pct120']}%; "
              f"over 50 ms {m['stutters_50ms']}, over 100 ms {m['stutters_100ms']}", flush=True)
        if 'gpu_util' in m:
            print(f"  GPU busy {m['gpu_busy_ms_mean']} ms/frame (p99 {m['gpu_busy_ms_p99']}), utilisation {m['gpu_util']}% idle {m['gpu_idle']}%; "
                  f"peak RAM {m['peak_ram_mb']} MB, VRAM {m['peak_vram_mb']} MB; shader compiles {m['shader_compiles']} ({m['shader_compile_ms']} ms)"
                  + (f"; CPU {m['cpu_cores']} cores, {m['cpu_ms_per_frame']} ms/frame" if 'cpu_cores' in m else ''), flush=True)
        if m.get('camera_m_per_real_s'):
            print(f"  camera {m['camera_m_per_real_s']} m per real second; streaming: {m.get('stream_file_mb')} MB read in {m.get('stream_file_opens')} opens, {m.get('upload_mb')} MB uploaded, {m.get('image_creates')} images created", flush=True)
        if 'guest_frames' in m:
            print(f"  game frames {m['guest_frames']} ({m.get('guest_fps')}/s) vs presented {m['presented_frames']} ({m.get('presented_fps')}/s), repeats {m.get('repeat_share')}%; "
                  f"simulated {m.get('sim_seconds')} s in {m.get('wall_seconds')} s real (ratio {m.get('sim_ratio')})", flush=True)
        print(f"  configuration {m['cfg']}: {m['fps_config']} (engine {m['engine_fps']} FPS, limit {m['fps_limit']}, present {m['present_mode']}), "
              f"{m['renderer']}, cache {m['cache']}, save {a.save_kind}{'' if m['clean'] else ', NOT CLEAN (diagnostics or accelerated)'}", flush=True)
        shots = results / f'{stamp}-run{n}-checkpoints'
        reference = work / 'reference' / f'{(a.camera or a.route).stem}__{a.save.stem}'
        if m.get('checkpoints'):
            if (a.set_reference and n == 0) or not reference.exists():
                checkpoints.save_reference(shots, reference)
                print(f'  checkpoint pictures saved as the route reference ({reference})')
            scores = checkpoints.compare(reference, shots)
            m['route_scores'] = scores
            worst = max((x for x in scores if x is not None), default=None)
            m['route_deviation'] = worst
            limit = checkpoints.DEVIATION if a.camera else checkpoints.DEVIATION_ROUTE
            m['route_ok'] = worst is not None and worst <= limit and None not in scores
            print(f'  route check vs reference: {"OK" if m["route_ok"] else "DEVIATED"} '
                  f'(per checkpoint {scores}; limit {limit}); pictures: {shots / "sheet.jpg"}',
                  flush=True)
    meta = {'time': stamp, 'label': a.label, 'commit': commit, 'route': a.route.stem,
            'save': a.save.name, 'env': ' '.join(a.env), 'save_kind': a.save_kind, 'save_sha256': a.save_sha256}
    history = results / 'history.csv'
    if history.exists():   # a history written with other columns is kept as it is and a new one starts
        with open(history, newline='') as f:
            old_header = next(csv.reader(f), [])
        if old_header != FIELDS:
            history.rename(results / f'history-{stamp}.old.csv')
    new = not history.exists()
    with open(history, 'a', newline='') as f:
        w = csv.DictWriter(f, FIELDS, extrasaction='ignore')
        if new:
            w.writeheader()
        for n, m in enumerate(runs):
            w.writerow({**meta, 'run': n + 1, **m})
    (results / f'{stamp}.json').write_text(json.dumps({**meta, 'runs': runs}, indent=2))
    if len(runs) > 1:
        print(f'\n{len(runs)} runs: avg FPS {statistics.mean(r["avg_fps"] for r in runs):.1f} '
              f'(+/- {statistics.stdev(r["avg_fps"] for r in runs):.1f}), '
              f'1% low {statistics.mean(r["low1_fps"] for r in runs):.1f}')
    print(f'results: {results / (stamp + ".json")}  history: {history}')
    return runs


def cmd_history(a):
    """One line per benchmark invocation (the mean of its runs). The change against the first result is computed only against
    a result of the SAME configuration (same cfg id: workload, save, renderer, frame-rate set-up, present mode); lines of
    other configurations show '-': substantially different workloads are never compared as if equivalent."""
    history = Path(a.work).resolve() / 'results' / 'history.csv'
    if not history.exists():
        raise SystemExit(f'no history yet ({history})')
    rows = list(csv.DictReader(open(history)))
    groups = {}
    for r in rows:
        groups.setdefault((r['time'], r['label'], r['commit'], r['route'], r['env'], r.get('cfg') or '?'), []).append(r)
    keys = list(groups)[-a.last:]
    first = {}
    print(f'{"time":15} {"commit":14} {"label":18} {"route":9} {"cfg":8} {"fps":8} {"save":8} {"runs":>4} {"avg":>6} {"1%low":>6} '
          f'{"0.1%":>6} {"p99ms":>6} {">50ms":>6}  vs first (same cfg)')
    for k in keys:
        g = groups[k]
        mean = lambda f: statistics.mean(float(r[f]) for r in g)
        avg = mean('avg_fps')
        cfg = k[5]
        first.setdefault(cfg, avg)
        delta = '-' if cfg == '?' else f'{(avg / first[cfg] - 1) * 100:+.1f}%'
        print(f'{k[0]:15} {k[2]:14} {k[1][:18]:18} {k[3][:9]:9} {cfg:8} {(g[0].get("fps_config") or "?")[:8]:8} '
              f'{(g[0].get("save_kind") or "?")[:8]:8} {len(g):>4} {avg:>6.1f} '
              f'{mean("low1_fps"):>6.1f} {mean("low01_fps"):>6.1f} {mean("p99_ms"):>6.1f} '
              f'{mean("stutters_50ms"):>6.0f}  {delta}')


def cmd_suite(a, parser):
    """Runs every scenario of scenarios.json (a save plus the options of `run`) and prints a table."""
    spec = json.loads((HERE / 'scenarios.json').read_text(encoding='utf-8'))
    saves_dir = Path(a.saves).resolve()
    rows = []
    for sc in spec['scenarios']:
        if a.only and sc['name'] not in a.only:
            continue
        if stop_requested(a.work):
            print('stopped on request')
            raise SystemExit(1)
        save = saves_dir / spec['saves'][sc['save']]
        if not save.is_file():   # the saves that ship with the benchmark (saves/benchmark.zip)
            save = HERE / 'saves' / spec['saves'][sc['save']]
        if not save.is_file():
            print(f"== {sc['name']}: skipped, no save {save}")
            continue
        argv = ['run', '--game', str(a.game), '--save', str(save), '--work', a.work, '--runs', str(a.runs),
                '--label', f"{a.label + ' ' if a.label else ''}{sc['name']}".strip(), '--renderer', a.renderer]
        if a.probe:
            argv += ['--probe', a.probe]
        if a.install:
            argv += ['--install', a.install]
        argv += ['--fps', a.fps, '--vsync', a.vsync, '--clock', a.clock]
        for flag, on in (('--allow-accelerated', a.allow_accelerated), ('--allow-mismatch', a.allow_mismatch)):
            if on:
                argv.append(flag)
        if a.appdata:
            argv += ['--appdata', a.appdata]
        for item in sc.get('args', []):  # paths in the scenario are relative to this folder
            argv.append(str(HERE / item) if (HERE / item).exists() and not item.startswith('-') else item)
        print(f"\n== {sc['name']}: {sc.get('about', '')}", flush=True)
        try:
            runs = cmd_run(parser.parse_args(argv))
        except SystemExit as error:
            print(f"   failed: {error}")
            rows.append((sc['name'], None))
            continue
        rows.append((sc['name'], runs))
    print(f"\n{'scenario':24} {'runs':>4} {'avg':>6} {'+/-':>5} {'1%low':>6} {'0.1%':>6} {'p99ms':>6} {'>50ms':>6}")
    for name, runs in rows:
        if not runs:
            print(f'{name:24} failed')
            continue
        mean = lambda f: statistics.mean(r[f] for r in runs)
        spread = statistics.stdev(r['avg_fps'] for r in runs) if len(runs) > 1 else 0.0
        print(f"{name:24} {len(runs):>4} {mean('avg_fps'):>6.1f} {spread:>5.1f} {mean('low1_fps'):>6.1f} "
              f"{mean('low01_fps'):>6.1f} {mean('p99_ms'):>6.1f} {mean('stutters_50ms'):>6.0f}")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest='cmd', required=True)
    default_work = os.environ.get('ISS_BENCH_DIR', str(REPO / 'bench'))
    r = sub.add_parser('run', help='run the benchmark')
    r.add_argument('--game', default=os.environ.get('TLG_GAME_DIR'), required='TLG_GAME_DIR' not in os.environ,
                   help='game folder (eboot.bin); default $TLG_GAME_DIR')
    r.add_argument('--save', default=os.environ.get('ISS_BENCH_SAVE'), required='ISS_BENCH_SAVE' not in os.environ,
                   help='save .zip (savedata/...), as the launcher exports; default $ISS_BENCH_SAVE')
    renderer_default = 'v2' if LAUNCHER.V2_PROBE.is_file() else 'classic'
    r.add_argument('--renderer', choices=('v2', 'classic'), default=renderer_default,
                   help=f'renderer to measure (default {renderer_default}: v2 when its probe is built)')
    r.add_argument('--probe', help='the game executable (e.g. an RC build of tlg-probe-v2.exe); overrides --renderer\'s')
    r.add_argument('--install', help='a packaged build (launcher exe + out/): start the game as its Play button does, '
                                    'instead of port/run.py (use the benchmark install only: --probe is copied into it)')
    r.add_argument('--appdata', help='APPDATA for the launcher (its settings.json), to keep the player\'s untouched')
    r.add_argument('--fps', choices=sorted(FPS_CONFIGS), default=DEFAULT_FPS,
                   help='frame-rate configuration: uncapped (default: no limiter), 60 (limit 60) or 120 (limit 120); the engine always runs at its own 60')
    r.add_argument('--clock', choices=sorted(CLOCKS), default=DEFAULT_CLOCK, help='route clock: wall = the process clock the game reads (default, qualified); frames = guest frames x 1/engine rate (wrong above and below 60 FPS)')
    r.add_argument('--vsync', choices=('off', 'on'), default='off', help='V-Sync (default off: a present mode that does not wait for the display)')
    r.add_argument('--allow-accelerated', action='store_true', help='accept a configuration whose engine rate is below its flip rate (the game then runs faster than real time; the result is marked not clean)')
    r.add_argument('--allow-mismatch', action='store_true', help='record the run even when the log shows other frame-rate settings than requested')
    r.add_argument('--route', default=str(HERE / 'routes' / 'city_run.route'))
    r.add_argument('--camera', help='camera path (cameras/*.cam): GTA V style flythrough on rails')
    r.add_argument('--runs', type=int, default=3)
    r.add_argument('--label', default='', help='a name for this build/setting in the history')
    r.add_argument('--warmup', action='store_true', help='one unmeasured run first (cold cache)')
    r.add_argument('--cold', action='store_true', help='clear the shader cache before the first run')
    r.add_argument('--config', help='graphics options file (tlg.ini) to copy for every run; default: defaults')
    r.add_argument('--seed', type=int, default=1234,
                   help="fixed seed for the game's random generators at gameplay (0: the game's own)")
    r.add_argument('--settle', type=float, default=0, metavar='S',
                   help='seconds to wait between runs, after the previous game has exited (default 0)')
    r.add_argument('--no-focus', dest='focus', action='store_false',
                   help="don't bring the game window to the foreground (Windows throttles background windows)")
    r.add_argument('--density', type=float, default=0,
                   help='stress: pedestrians and parked cars times this (e.g. 2, 3); 0: the game\'s own')
    r.add_argument('--traffic', type=float, default=0,
                   help='stress: moving traffic times this (experimental: it crashed the game once)')
    r.add_argument('--actions', help='file of Delsin actions (teleport/snap/walk) at route times')
    r.add_argument('--god', action='store_true', help="Delsin's health refilled (fight scenarios)")
    r.add_argument('--no-hdr', dest='hdr', action='store_false',
                   help='do not allow HDR (the launcher allows it: BB_HDR=1)')
    r.add_argument('--env', action='append', default=[], metavar='KEY=VALUE',
                   help='extra environment for the game (A/B tests), repeatable')
    r.add_argument('--checkpoint-ms', type=int, default=10000,
                   help='a picture every N ms of the route, compared with the reference (0: off)')
    r.add_argument('--set-reference', action='store_true',
                   help="this invocation's first run becomes the route's reference pictures")
    r.add_argument('--timeout', type=int, default=420, help='seconds per run until the route ends')
    r.add_argument('--msys', default=os.environ.get('MSYS2_ROOT', r'C:\msys64'))
    r.add_argument('--work', default=default_work, help='saves copy, cache and results; default ./bench')
    q = sub.add_parser('suite', help='run every scenario of scenarios.json (the full benchmark)')
    q.add_argument('--game', default=os.environ.get('TLG_GAME_DIR'), required='TLG_GAME_DIR' not in os.environ)
    q.add_argument('--saves', default=os.environ.get('ISS_BENCH_SAVES', str(REPO / 'bench' / 'saves')),
                   help='folder with the saves the scenarios name (heavy.zip, full100.zip, ...)')
    q.add_argument('--runs', type=int, default=2)
    q.add_argument('--renderer', choices=('v2', 'classic'), default=renderer_default)
    q.add_argument('--probe', help='the game executable (e.g. an RC build of tlg-probe-v2.exe)')
    q.add_argument('--install', help='a packaged build to run (see run --help)')
    q.add_argument('--fps', choices=sorted(FPS_CONFIGS), default=DEFAULT_FPS)
    q.add_argument('--vsync', choices=('off', 'on'), default='off')
    q.add_argument('--clock', choices=sorted(CLOCKS), default=DEFAULT_CLOCK)
    q.add_argument('--allow-accelerated', action='store_true')
    q.add_argument('--allow-mismatch', action='store_true')
    q.add_argument('--appdata', help='APPDATA for the launcher (see run --help)')
    q.add_argument('--label', default='')
    q.add_argument('--only', nargs='*', help='scenario names to run (default: all)')
    q.add_argument('--work', default=default_work)
    h = sub.add_parser('history', help='show past results')
    h.add_argument('--last', type=int, default=20)
    h.add_argument('--work', default=default_work)
    a = ap.parse_args()
    if a.cmd == 'suite':
        cmd_suite(a, ap)
    else:
        {'run': cmd_run, 'history': cmd_history}[a.cmd](a)


if __name__ == '__main__':
    main()
