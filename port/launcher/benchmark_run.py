# SPDX-License-Identifier: GPL-2.0-or-later
"""How the launcher runs the game's benchmark (scripts/benchmark/benchmark.py), no Qt, so it can be tested without a window.

The runner is Claude-owned and qualified as it is; this module only builds its command line, hands it a disposable copy of the
launcher settings, asks it to stop and reads its results. It never changes the player's settings, saves or caches:
  * the runner works in <user's parent>/bench (its own marked folder OUTSIDE the player data, a fresh copy of the benchmark save for every run);
  * the launcher settings it reads are a COPY in <work>-appdata (a sibling: the work folder must stay empty until the runner marks it), so even a --play inside the run cannot write the real ones;
  * stopping is a request file the runner polls (it then closes its own game by image path and pid), not a tree kill.
A packaged launcher has no Python for the player: it runs the script itself (`<launcher exe> --script <benchmark.py> ...`, the
same role the preparation scripts use) against its own out/ folder (`--install`).
"""
import json
import shutil
from pathlib import Path

SCENARIOS = {'walk': 'city-walk', 'flight': 'city-flight'}
FPS_CHOICES = ('uncapped', '60', '120')
DEFAULT_FPS = 'uncapped'
STOP_NAME = 'STOP'
SECOND_SON_ONLY = True   # the native benchmark hooks target Second Son US 1.07; First Light has none


def script_dir(port_dir, frozen=False):
    """The folder holding benchmark.py: <repo>/scripts/benchmark in a checkout (PORT_DIR = repo/port), <install>/scripts/benchmark
    in a packaged build (PORT_DIR = the install). None when there is none."""
    port_dir = Path(port_dir)
    for candidate in ((port_dir / 'scripts' / 'benchmark', port_dir.parent / 'scripts' / 'benchmark') if frozen
                      else (port_dir.parent / 'scripts' / 'benchmark', port_dir / 'scripts' / 'benchmark')):
        if (candidate / 'benchmark.py').is_file():
            return candidate
    return None


def runner_prefix(frozen, executable):
    """The command that runs a Python script: the packaged launcher itself (--script), else the running interpreter."""
    return [str(executable), '--script'] if frozen else [str(executable), '-u']


def normalise_fps(value):
    return value if value in FPS_CHOICES else DEFAULT_FPS


def work_dir(user_dir):
    # Beside the player's data, never inside it: the runner's save-isolation guard (benchmark.check_work_dir) refuses any work folder that
    # is, contains or lies inside <user>, and <user>/benchmark was exactly that (every launcher run failed with 'overlaps the player data
    # folder'). "bench" is the runner's own default folder name.
    return Path(user_dir).parent / 'bench'


def stop_path(work):
    return Path(work) / STOP_NAME


def clear_stop(work):
    try:
        stop_path(work).unlink()
    except OSError:
        pass


def request_stop(work):
    """Asks the runner to stop: it ends its own game (image path + pid) and exits. True when the request was written."""
    try:
        path = stop_path(work)
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text('stop requested by the launcher\n', encoding='utf-8')
        return True
    except OSError:
        return False


def prepare_appdata(work, settings_file):
    """A fresh copy of the launcher's settings.json under <work>-appdata/infamous-launcher (the runner's --appdata): the game
    started by the install's --play reads this copy, never the player's file. Returns the appdata folder or None (no settings)."""
    settings_file = Path(settings_file)
    if not settings_file.is_file():
        return None
    work = Path(work)
    root = work.with_name(work.name + '-appdata')   # beside the work folder: the runner refuses a non-empty folder it has not marked
    target = root / 'infamous-launcher'
    if root.is_symlink() or target.is_symlink():
        return None
    shutil.rmtree(root, ignore_errors=True)
    target.mkdir(parents=True)
    shutil.copy2(settings_file, target / 'settings.json')
    return str(root)


def build_command(prefix, script_folder, game_dir, work, scenario, fps, renderer='v2', install=None, appdata=None, label='launcher'):
    """The suite command for one scenario. Only qualified runner options are used; the unsafe overrides (--allow-mismatch,
    --allow-accelerated, --probe) are never sent, so a run that does not match its configuration fails instead of being recorded."""
    script = Path(script_folder) / 'benchmark.py'
    command = [*prefix, str(script), 'suite', '--only', scenario, '--runs', '1', '--game', str(game_dir), '--work', str(work),
               '--saves', str(Path(script_folder) / 'saves'), '--label', label, '--renderer', renderer,
               '--fps', normalise_fps(fps), '--vsync', 'off', '--clock', 'wall']
    if install:
        command += ['--install', str(install)]
    if appdata:
        command += ['--appdata', str(appdata)]
    return command


def parse_suite_row(line, scenario):
    """The suite's summary row of the scenario (scenario, runs, avg, +/-, 1% low, 0.1% low, p99 ms, >50 ms) or None."""
    fields = line.split()
    return fields if len(fields) == 8 and fields[0] == scenario else None


def latest_result(work, since, label_prefix='launcher'):
    """(meta, run) of the newest results/<stamp>.json written at or after `since` (epoch seconds) whose label starts with
    label_prefix; (None, None) when there is none or it cannot be read."""
    try:
        files = sorted((f for f in (Path(work) / 'results').glob('2*.json') if f.stat().st_mtime >= since),
                       key=lambda f: f.stat().st_mtime, reverse=True)
    except OSError:
        return None, None
    for f in files:
        try:
            meta = json.loads(f.read_text(encoding='utf-8'))
        except (OSError, ValueError):
            continue
        runs = meta.get('runs') if isinstance(meta, dict) else None
        if runs and str(meta.get('label', '')).startswith(label_prefix) and isinstance(runs[-1], dict):
            return meta, runs[-1]
    return None, None
