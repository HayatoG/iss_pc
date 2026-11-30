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
            + (f", build {r['version']}" if r.get('version') else ''))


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
