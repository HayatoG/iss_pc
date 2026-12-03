# SPDX-License-Identifier: GPL-2.0-or-later
"""Fail-closed check of the renderer v2 defaults a package (or the source tree) carries. Uses only the Python stdlib; never runs a binary.

Why it exists (2026-12-02): a combined package was staged from a source gpu_v2/defaults.env that lacked lines the qualified release packages
carried (ISS_WAVE_BARRIERS=1, the smoke fix; ISS_GUEST_SYNC_BARRIERS, ISS_FRAMES_AHEAD, ISS_SUBMIT_INTERVAL_US, the lighting shader swap ...),
shipped a pinned CPU core and a disabled pipeline cache, and referenced a shader replacement file nobody packaged (the replacement is game-derived and is not distributed since 2026-12-02: the check now refuses it).
renderer-defaults.json (next to this file) lists what the qualified behaviour needs; this module checks it against a defaults.env and the files
beside it.

    python check_renderer_defaults.py stage <package folder>
    python check_renderer_defaults.py zip <package.zip>
    python check_renderer_defaults.py source <port folder>

validate_release.validate_files() calls check_files(), so every staged package and every release ZIP is checked."""
import argparse
import json
import sys
import zipfile
from pathlib import Path, PurePosixPath

MANIFEST = Path(__file__).with_name('renderer-defaults.json')


def load_manifest(path=None):
    data = json.loads(Path(path or MANIFEST).read_text(encoding='utf-8'))
    if data.get('schema') != 1:
        raise ValueError('renderer-defaults.json: unsupported schema')
    return data


def parse_env(text):
    """The ACTIVE lines of a defaults.env as {key: value}; the last assignment wins (as the launcher reads it). Comments and blanks are skipped."""
    active = {}
    for line in text.splitlines():
        line = line.strip()
        if not line or line.startswith('#'):
            continue
        key, sep, value = line.partition('=')
        if sep and key:
            active[key.strip()] = value.strip()
    return active


def check_env(text, manifest):
    """Problems of one defaults.env against the manifest (a list of strings; empty = fine)."""
    problems = []
    active = parse_env(text)
    for key, spec in manifest['required'].items():
        want = spec['value']
        if key not in active:
            problems.append(f'{key} is missing (required {want}: {spec["why"]})')
        elif active[key] != want:
            problems.append(f'{key}={active[key]} (required {want}: {spec["why"]})')
    for key, why in manifest['forbidden_active'].items():
        if key in active:
            problems.append(f'{key}={active[key]} must not be set by default ({why})')
    for key, spec in manifest['forbidden_values'].items():
        if active.get(key) in spec['values']:
            problems.append(f'{key}={active[key]} is not allowed ({spec["why"]})')
    return problems


def check_forbidden_files(names, manifest):
    """No shader replacement (or any other SPIR-V file) may ship: such a file is derived from the game's own shader code."""
    spec = manifest['forbidden_files']
    problems = []
    for name in sorted(names):
        if name.lower().endswith(tuple(spec['suffixes'])) or any(name.startswith(f + '/') or ('/' + f + '/') in name for f in spec['folders']):
            problems.append(f'{name} must not be packaged ({spec["why"]})')
    return problems


def check_files(read, names, defaults_name='gpu_v2/defaults.env', manifest=None):
    """Problems of a package (or tree) given by read() and its file names. Called by validate_release.validate_files."""
    manifest = manifest or load_manifest()
    names = set(names)
    if defaults_name not in names:
        return [f'{defaults_name} is missing']
    problems = check_env(read(defaults_name).decode('utf-8', 'replace'), manifest)
    problems += check_forbidden_files(names, manifest)
    return problems


def _stage_names(folder):
    folder = Path(folder)
    return {p.relative_to(folder).as_posix() for p in folder.rglob('*') if p.is_file()}


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('kind', choices=('stage', 'zip', 'source'))
    ap.add_argument('path')
    ap.add_argument('--manifest')
    a = ap.parse_args(argv)
    manifest = load_manifest(a.manifest)
    if a.kind == 'stage':
        root = Path(a.path)
        problems = check_files(lambda n: (root / n).read_bytes(), _stage_names(root), manifest=manifest)
    elif a.kind == 'source':
        root = Path(a.path)     # the port folder
        names = {'gpu_v2/' + n for n in _stage_names(root / 'gpu_v2')}
        problems = check_files(lambda n: (root / n).read_bytes(), names, manifest=manifest)
    else:
        with zipfile.ZipFile(a.path) as z:
            members = {x.filename: x for x in z.infolist() if not x.is_dir()}
            # a release ZIP holds one top folder (infamous-windows-x86_64/...): strip it
            tops = {PurePosixPath(n).parts[0] for n in members if len(PurePosixPath(n).parts) > 1}
            prefix = (tops.pop() + '/') if len(tops) == 1 and not any(n == 'gpu_v2/defaults.env' for n in members) else ''
            names = {n[len(prefix):] for n in members if n.startswith(prefix)}
            problems = check_files(lambda n: z.read(prefix + n), names, manifest=manifest)
    if problems:
        print('Renderer defaults check FAILED:')
        for p in problems:
            print('  - ' + p)
        return 1
    print('Renderer defaults check: all required qualified defaults are present and no shader replacement ships.')
    return 0


if __name__ == '__main__':
    sys.exit(main())
