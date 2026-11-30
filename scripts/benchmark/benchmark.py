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
START = re.compile(r'pad replay started at flip (\d+)')
FINISH = re.compile(r'pad replay finished at flip (\d+)')
FIELDS = ['time', 'label', 'commit', 'route', 'save', 'run', 'frames', 'seconds', 'avg_fps',
          'median_fps', 'low1_fps', 'low01_fps', 'p99_ms', 'max_ms', 'stutters_50ms',
          'stutters_100ms', 'compiles', 'route_frames', 'route_deviation', 'route_ok', 'env']


def git(*args):
    try:
        return subprocess.run(['git', '-C', str(REPO), *args], capture_output=True, text=True,
                              check=True).stdout.strip()
    except (OSError, subprocess.CalledProcessError):
        return ''


def commit_id():
    head = git('rev-parse', '--short', 'HEAD') or 'unknown'
    return head + ('-dirty' if git('status', '--porcelain', '--untracked-files=no') else '')


def kill_game(proc):
    """Closes the window first (a normal close finalizes frames.csv), then forces it."""
    if WIN:
        subprocess.run(['taskkill', '/IM', 'tlg-probe.exe'], capture_output=True)
        for _ in range(30):
            if proc.poll() is not None:
                break
            time.sleep(0.5)
        subprocess.run(['taskkill', '/F', '/IM', 'tlg-probe.exe'], capture_output=True)
    else:
        subprocess.run(['pkill', '-TERM', '-f', 'tlg-probe'], capture_output=True)
        time.sleep(10)
        subprocess.run(['pkill', '-KILL', '-f', 'tlg-probe'], capture_output=True)
    try:
        proc.wait(30)
    except subprocess.TimeoutExpired:
        proc.kill()


def game_alive():
    if not WIN:
        return subprocess.run(['pgrep', '-f', 'tlg-probe'], capture_output=True).returncode == 0
    out = subprocess.run(['tasklist', '/FI', 'IMAGENAME eq tlg-probe.exe', '/NH'], capture_output=True,
                         text=True, errors='replace').stdout
    return 'tlg-probe.exe' in out.lower()


def settle_between_runs(seconds):
    """Before the next run of a batch: the previous game fully gone, then an optional pause.
    (2026-11-30: the 25 FPS second runs of city-flight were not fixed by any pause; their window
    started without the foreground. focus_game_window fixed them: 29.4 +/- 0.2 over 3 runs.)"""
    for _ in range(120):
        if not game_alive():
            break
        time.sleep(0.5)
    if seconds > 0:
        time.sleep(seconds)


def focus_game_window():
    """Gives the game's window the foreground (Windows only). Returns True when it has it.
    Windows refuses SetForegroundWindow from a background process unless the last input came from
    it, so a harmless Alt press and release comes first (the usual workaround)."""
    if not WIN:
        return True
    import ctypes
    from ctypes import wintypes
    user32, kernel32 = ctypes.windll.user32, ctypes.windll.kernel32
    found = []

    def visit(hwnd, _):
        if not user32.IsWindowVisible(hwnd):
            return True
        pid = wintypes.DWORD()
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
        handle = kernel32.OpenProcess(0x1000, False, pid.value)  # PROCESS_QUERY_LIMITED_INFORMATION
        if handle:
            buf = ctypes.create_unicode_buffer(1024)
            size = wintypes.DWORD(len(buf))
            if kernel32.QueryFullProcessImageNameW(handle, 0, buf, ctypes.byref(size)) and \
                    buf.value.lower().endswith('tlg-probe.exe'):
                found.append(hwnd)
            kernel32.CloseHandle(handle)
        return True

    proto = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    user32.EnumWindows(proto(visit), 0)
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


def prepare_user(user, save, cold):
    user.mkdir(parents=True, exist_ok=True)
    for name in ('savedata', 'savedata_backups', 'perf-traces'):
        shutil.rmtree(user / name, ignore_errors=True)
    if cold:
        shutil.rmtree(user / 'cache', ignore_errors=True)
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


def metrics(intervals_ms, compiles):
    frames = len(intervals_ms)
    total = sum(intervals_ms) / 1000
    worst = sorted(intervals_ms, reverse=True)
    def low(fraction):  # average FPS over the slowest fraction of frames
        part = worst[:max(1, int(frames * fraction))]
        return 1000 / statistics.mean(part)
    return {
        'frames': frames, 'seconds': round(total, 1),
        'avg_fps': round(frames / total, 1),
        'median_fps': round(1000 / statistics.median(intervals_ms), 1),
        'low1_fps': round(low(0.01), 1), 'low01_fps': round(low(0.001), 1),
        'p99_ms': round(worst[max(0, int(frames * 0.01) - 1)], 1), 'max_ms': round(worst[0], 1),
        'stutters_50ms': sum(i > 50 for i in intervals_ms),
        'stutters_100ms': sum(i > 100 for i in intervals_ms),
        'compiles': compiles,
    }


def one_run(a, n, user, results, stamp):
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
    if a.god:
        # Delsin's health refilled (the port's cheat), so a fight scenario is not cut short by his death
        with open(config, 'a', encoding='utf-8') as f:
            f.write('cheat_health=1\n')
    log = results / f'{stamp}-run{n}.log'
    env = dict(os.environ)
    # What the launcher's Play sets (infamous_run.build_env), so the benchmark measures what a
    # player sees: precise GPU readbacks (ISS_READBACKS=2; the probe alone defaults to relaxed and
    # the game's exposure meter, a GPU readback, then washes bright scenes out), the locked GPU
    # switches and the launcher's defaults. Explicit variables (--env, the shell) still win.
    for key, value in {**LAUNCHER.DEFAULT_ENV, **LAUNCHER.LOCKED_GPU_ENV,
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
        'TLG_PAD_FRAMES': '1',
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
    shots = results / f'{stamp}-run{n}-checkpoints'
    if a.checkpoint_ms > 0:
        shots.mkdir(exist_ok=True)
        env.update({'TLG_PAD_CHECKPOINT_MS': str(a.checkpoint_ms), 'TLG_DUMP_DIR': str(shots),
                    'TLG_FRAME_DUMP_TRIGGER': str(user / 'checkpoint.trigger')})
    for item in a.env:
        key, _, value = item.partition('=')
        env[key] = value
    if WIN:
        env['PATH'] = str(Path(a.msys) / 'clang64' / 'bin') + os.pathsep + env['PATH']
        command = [sys.executable, str(PORT / 'run.py')]
    else:
        command = ['bash', str(PORT / 'run.sh')]
    print(f'run {n + 1}/{a.runs}: starting the game (log {log})', flush=True)
    with open(log, 'w', encoding='utf-8', errors='replace') as out:
        proc = subprocess.Popen(command, cwd=PORT, env=env, stdout=out, stderr=subprocess.STDOUT,
                                stdin=subprocess.DEVNULL)
    start = finish = None
    focused = not a.focus
    deadline = time.time() + a.timeout
    try:
        while time.time() < deadline:
            time.sleep(1)
            if not focused and focus_game_window():
                focused = True
                print('  game window in the foreground', flush=True)
            text = log.read_text(errors='replace')
            if start is None and (m := START.search(text)):
                start = int(m.group(1))
                print(f'  gameplay reached, route started at flip {start}', flush=True)
            if (m := FINISH.search(text)):
                finish = int(m.group(1))
                break
            if proc.poll() is not None:
                raise SystemExit(f'the game exited ({proc.returncode}) before the route finished; see {log}')
        else:
            raise SystemExit(f'timed out after {a.timeout} s (route started: {start is not None}); see {log}')
        time.sleep(3)  # a few more frames so the window's last ones are written
    finally:
        kill_game(proc)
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
    text = log.read_text(errors='replace')
    route_part = text[START.search(text).end():FINISH.search(text).start()]
    compiles = sum(int(x) for x in re.findall(r'(\d+) shader/pipeline compiles', route_part))
    shutil.copy(traces[-1], results / f'{stamp}-run{n}-frames.csv')
    m = metrics(intervals, compiles)
    m['route_frames'] = finish - start
    if a.checkpoint_ms > 0:
        m['checkpoints'] = checkpoints.convert(shots)
    # Segments of 600 frames (10 s of game time): with the route on game frames each segment is
    # the same stretch of the route in every run, so builds compare segment by segment.
    m['segments_fps'] = [round(len(c) / (sum(c) / 1000), 1)
                         for c in (intervals[i:i + 600] for i in range(0, len(intervals), 600)) if len(c) > 60]
    return m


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
        a.route.parent.mkdir(parents=True, exist_ok=True)
        idle = '0 128 128 128 128 0 0'
        a.route.write_text(f'0 {idle}\n{int(duration * 1000) + 1000} {idle}\n')
        a.env = [f'ISS_BENCH_CAMERA={a.camera}', *a.env]
    if not (a.game / 'eboot.bin').is_file():
        raise SystemExit(f'no eboot.bin in {a.game}')
    work = Path(a.work).resolve()
    user, results = work / 'user', work / 'results'
    results.mkdir(parents=True, exist_ok=True)
    stamp = datetime.datetime.now().strftime('%Y%m%d-%H%M%S')
    commit = commit_id()
    if a.warmup:
        print('warm-up run (not measured): fills the shader cache')
        one_run(a, 0, user, results, stamp + '-warmup')
    runs = []
    for n in range(a.runs):
        if n or a.warmup:
            settle_between_runs(a.settle)
        m = one_run(a, n, user, results, stamp)
        runs.append(m)
        print(f'  avg {m["avg_fps"]} FPS, 1% low {m["low1_fps"]}, 0.1% low {m["low01_fps"]}, '
              f'p99 {m["p99_ms"]} ms, max {m["max_ms"]} ms, stutters >50 ms {m["stutters_50ms"]}, '
              f'compiles {m["compiles"]}, route frames {m["route_frames"]}', flush=True)
        print('  per 10 s of the route:', ' '.join(f'{x:.0f}' for x in m['segments_fps']), flush=True)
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
            'save': a.save.name, 'env': ' '.join(a.env)}
    history = results / 'history.csv'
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
    history = Path(a.work).resolve() / 'results' / 'history.csv'
    if not history.exists():
        raise SystemExit(f'no history yet ({history})')
    rows = list(csv.DictReader(open(history)))
    groups = {}
    for r in rows:  # one line per benchmark invocation: the mean of its runs
        groups.setdefault((r['time'], r['label'], r['commit'], r['route'], r['env']), []).append(r)
    keys = list(groups)[-a.last:]
    base = None
    print(f'{"time":15} {"commit":14} {"label":18} {"route":9} {"runs":>4} {"avg":>6} {"1%low":>6} '
          f'{"0.1%":>6} {"p99ms":>6} {">50ms":>6}  vs first')
    for k in keys:
        g = groups[k]
        mean = lambda f: statistics.mean(float(r[f]) for r in g)
        avg = mean('avg_fps')
        base = base or avg
        delta = f'{(avg / base - 1) * 100:+.1f}%'
        print(f'{k[0]:15} {k[2]:14} {k[1][:18]:18} {k[3][:9]:9} {len(g):>4} {avg:>6.1f} '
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
        save = saves_dir / spec['saves'][sc['save']]
        if not save.is_file():   # the saves that ship with the benchmark (saves/benchmark.zip)
            save = HERE / 'saves' / spec['saves'][sc['save']]
        if not save.is_file():
            print(f"== {sc['name']}: skipped, no save {save}")
            continue
        argv = ['run', '--game', str(a.game), '--save', str(save), '--work', a.work, '--runs', str(a.runs),
                '--label', f"{a.label + ' ' if a.label else ''}{sc['name']}".strip()]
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
