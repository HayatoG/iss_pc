# SPDX-License-Identifier: GPL-2.0-or-later
"""The launcher benchmark's results, no Qt: kept in <user>/benchmark/results.json (newest first), each
with the hardware it ran on. The launcher's results screen lists them, and every game log starts with
the latest one and this PC's hardware (header_lines), so a log sent with a problem report says what
the PC does in the benchmark.
"""
import datetime
import json
import os
import platform
import sys
from pathlib import Path

KEEP = 30


def results_path(user_base):
    """user_base: the launcher's user folder (userdata.user_dir), where the benchmark works."""
    return Path(user_base) / 'benchmark' / 'results.json'


def load(user_base):
    try:
        data = json.loads(results_path(user_base).read_text(encoding='utf-8'))
    except (OSError, ValueError):
        return []
    return [r for r in data.get('results', []) if isinstance(r, dict)] if isinstance(data, dict) else []


def add(user_base, record):
    """Puts the record first and keeps the newest KEEP; returns the list."""
    results = [record] + load(user_base)
    results = results[:KEEP]
    path = results_path(user_base)
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp = path.with_suffix('.tmp')
    tmp.write_text(json.dumps({'results': results}, indent=1, ensure_ascii=False), encoding='utf-8')
    os.replace(tmp, path)
    return results


def _report():
    try:
        from qt import report   # the support report's hardware probes (plain Python, no Qt)
    except ImportError:
        import report           # imported from inside qt/ (tests)
    return report


def quick_hardware():
    """CPU, RAM and OS: fast (registry, /proc, one system call). No GPU: that needs vulkaninfo."""
    hw = {'cpu': '', 'ram_gb': None, 'os': ''}
    try:
        rep = _report()
        hw['cpu'] = rep.cpu_info()['name']
        ram = rep.ram_bytes()
        hw['ram_gb'] = round(ram / 2 ** 30, 1) if ram else None
        hw['os'] = rep.os_text()
    except Exception:
        hw['cpu'] = hw['cpu'] or platform.processor()
        hw['os'] = hw['os'] or f'{platform.system()} {platform.release()}'
    return hw


def full_hardware():
    """quick_hardware plus the GPU (name, VRAM, driver, Vulkan): seconds (vulkaninfo), call it off
    the UI thread."""
    hw = quick_hardware()
    try:
        gpu = _report().gpu_info()
    except Exception:
        gpu = None
    if gpu:
        hw.update({'gpu': gpu.get('name', ''), 'vram_gb': round(gpu['vram_gb'], 1) if gpu.get('vram_gb') else None,
                   'driver': gpu.get('driver', ''), 'vulkan': gpu.get('vulkan', '')})
    return hw


def make_record(mode, scenario, fields, hardware, version=''):
    """fields: the suite's table row (scenario, runs, avg, +/-, 1% low, 0.1% low, p99 ms, >50 ms)."""
    _, _, avg, _, low1, low01, p99, stutters = fields
    num = lambda s: float(s) if '.' in s else int(s)   # noqa: E731
    return {'time': datetime.datetime.now().isoformat(timespec='seconds'), 'mode': mode, 'scenario': scenario,
            'avg': num(avg), 'low1': num(low1), 'low01': num(low01), 'p99': num(p99), 'stutters': num(stutters),
            'version': version, 'hardware': hardware}


def _num(value, digits=1):
    return round(value, digits) if isinstance(value, (int, float)) and not isinstance(value, bool) else None


def make_record_from_run(mode, scenario, meta, run, hardware, version=''):
    """The record of a launcher benchmark from the runner's own results/<stamp>.json (meta: the file, run: its last run). Keeps the
    runner's provenance (FPS configuration, save identity, effective limiter / present mode / clock, display, resolution, clean
    flag and the extra metrics) instead of recomputing anything from the summary row; a field the runner did not report stays
    absent (never zero) so the results screen shows it as unknown."""
    config = run.get('config') if isinstance(run.get('config'), dict) else {}
    display = config.get('display') if isinstance(config.get('display'), dict) else {}
    record = {'time': datetime.datetime.now().isoformat(timespec='seconds'), 'mode': mode, 'scenario': scenario,
              'avg': _num(run.get('avg_fps')), 'low1': _num(run.get('low1_fps')), 'low01': _num(run.get('low01_fps')),
              'p99': _num(run.get('p99_ms')), 'stutters': run.get('stutters_50ms'), 'version': version, 'hardware': hardware,
              'runner': 2}
    optional = {
        'min_fps': _num(run.get('min_fps')), 'max_fps': _num(run.get('max_fps')), 'stutters100': run.get('stutters_100ms'),
        'pct60': run.get('pct60'), 'pct120': run.get('pct120'), 'worst_ms': _num(run.get('max_ms')),
        'fps_config': run.get('fps_config') or config.get('fps_config'), 'cfg': run.get('cfg') or config.get('id'),
        'save_kind': config.get('save_kind') or meta.get('save_kind'), 'save_sha': (config.get('save_sha256') or meta.get('save_sha256') or '')[:12] or None,
        'clean': run.get('clean'), 'clock': run.get('clock') or config.get('clock'), 'fps_limit': config.get('fps_limit'),
        'present_mode': run.get('present_mode') or config.get('present_mode'), 'vsync': config.get('vsync'),
        'renderer': run.get('renderer') or config.get('renderer'), 'cache': run.get('cache') or config.get('cache'),
        'output_resolution': run.get('output_resolution') or config.get('output_resolution'),
        'refresh_hz': display.get('refresh_hz'), 'build': config.get('build'),
        'gpu_util': run.get('gpu_util'), 'gpu_idle': run.get('gpu_idle'), 'gpu_busy_ms': run.get('gpu_busy_ms_mean'),
        'peak_ram_mb': run.get('peak_ram_mb'), 'peak_vram_mb': run.get('peak_vram_mb'), 'shader_compiles': run.get('shader_compiles'),
        'cpu_ms_per_frame': run.get('cpu_ms_per_frame'), 'wall_seconds': run.get('wall_seconds'),
        'route_ok': run.get('route_ok'), 'diagnostics': config.get('diagnostics') or None,
    }
    record.update({k: v for k, v in optional.items() if v is not None})
    return record


FPS_NAMES = {'uncapped': 'Uncapped', '60': '60 FPS cap', '120': '120 FPS cap', '30': '30 FPS cap'}
SAVE_NAMES = {'standard': 'Standard save', 'custom': 'Custom save'}


def config_text(r):
    """One line naming what a result measured (scenario, save, FPS configuration, V-Sync, resolution); an older result without
    the runner's provenance says so instead of guessing a configuration."""
    if not r.get('fps_config'):
        return 'configuration not recorded (older result)'
    parts = [FPS_NAMES.get(r['fps_config'], str(r['fps_config']))]
    if r.get('fps_limit') is not None and r['fps_config'] != 'uncapped':
        parts[0] += f" (limit {r['fps_limit']})"
    parts.append('V-Sync ' + ('on' if r.get('vsync') == 'on' else 'off'))
    if r.get('present_mode'):
        parts.append(str(r['present_mode']))
    parts.append(SAVE_NAMES.get(r.get('save_kind'), 'save not recorded') + (f" {r['save_sha']}" if r.get('save_kind') == 'custom' and r.get('save_sha') else ''))
    if r.get('output_resolution'):
        parts.append(str(r['output_resolution']) + (f" @ {r['refresh_hz']} Hz" if r.get('refresh_hz') else ''))
    if r.get('clean') is False:
        parts.append('NOT CLEAN (diagnostics or accelerated)')
    return ', '.join(parts)


def comparable(a, b):
    """Two results may be compared (delta shown) only when the runner's configuration ids match; legacy results never match."""
    return bool(a.get('cfg')) and a.get('cfg') == b.get('cfg')


def run_build(work):
    """The build of the latest benchmark run: the "Build: <commit>" line of the newest game log in
    <work>/results (benchmark.py writes <stamp>-runN.log there); '' when there is none."""
    import re
    try:
        logs = sorted(Path(work, 'results').glob('*-run*.log'), key=lambda p: p.stat().st_mtime)
        if not logs:
            return ''
        with open(logs[-1], encoding='utf-8', errors='replace') as f:
            head = f.read(64 * 1024)
    except OSError:
        return ''
    m = re.search(r'^Build:\s*(\S+)', head, re.M)
    return m.group(1) if m else ''


def gpu_text(hw):
    if not hw.get('gpu'):
        return ''
    text = hw['gpu'] + (f" ({hw['vram_gb']:g} GiB VRAM)" if hw.get('vram_gb') else '')
    if hw.get('driver'):
        text += f", driver {hw['driver']}"
    return text


def hardware_text(hw):
    parts = []
    if hw.get('cpu'):
        parts.append(f"CPU {hw['cpu']}")
    if hw.get('gpu'):
        parts.append(f'GPU {gpu_text(hw)}')
    if hw.get('ram_gb'):
        parts.append(f"RAM {hw['ram_gb']:g} GiB")
    if hw.get('os'):
        parts.append(hw['os'])
    return ' | '.join(parts)


MODE_NAMES = {'walk': 'Delsin running (city-walk)', 'flight': 'camera flying (city-flight)'}


def result_text(r):
    when = r.get('time', '').replace('T', ' ')[:16]
    return (f"{r.get('avg')} FPS average, 1% low {r.get('low1')}, 0.1% low {r.get('low01')} FPS, "
            f"p99 {r.get('p99')} ms, {r.get('stutters')} frames over 50 ms; "
            f"{MODE_NAMES.get(r.get('mode'), r.get('mode', '?'))}, {when}"
            + (f", build {r['version']}" if r.get('version') else '')
            + (f"; {config_text(r)}" if r.get('fps_config') else ''))


def header_lines(user_base, hardware=None):
    """The lines every game log starts with: this PC's hardware and the latest benchmark result
    (with the hardware it ran on when that differs, e.g. another GPU since). In English, as the
    rest of the log."""
    hw = dict(hardware or quick_hardware())
    results = load(user_base)
    latest = results[0] if results else None
    bench_hw = (latest or {}).get('hardware') or {}
    if not hw.get('gpu') and bench_hw.get('gpu') and bench_hw.get('cpu') == hw.get('cpu'):
        for key in ('gpu', 'vram_gb', 'driver', 'vulkan'):   # the GPU the benchmark found on this PC
            hw[key] = bench_hw.get(key)
    lines = [f'Hardware: {hardware_text(hw) or "unknown"}']
    if latest:
        lines.append(f'Benchmark: {result_text(latest)}')
        if hardware_text(bench_hw) and hardware_text(bench_hw) != hardware_text(hw):
            lines.append(f'Benchmark hardware: {hardware_text(bench_hw)}')
    else:
        lines.append('Benchmark: not run yet (launcher: Run benchmark)')
    return lines


if __name__ == '__main__':   # python bench_results.py <user folder>: prints the header
    print('\n'.join(header_lines(sys.argv[1] if len(sys.argv) > 1 else '.')))
