# SPDX-License-Identifier: GPL-2.0-or-later
"""Queued qualification, NOT a benchmark. Requires built settings-preservation-test.

Run only in an authorized compilation/runtime qualification window.
"""
import argparse
from concurrent.futures import ThreadPoolExecutor
import importlib.util
import os
from pathlib import Path
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('native_test', type=Path)
    args = parser.parse_args()
    spec = importlib.util.spec_from_file_location('ini_atomic', Path(__file__).resolve().parents[1]/'launcher/ini_atomic.py')
    ini = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(ini)
    with tempfile.TemporaryDirectory(prefix='iss-cross-writer-') as d:
        p = Path(d)/'tlg.ini'
        ini.write_ini(p, {'renderer': 2, 'native_passes': 1, 'adv_keep': 'initial'})
        def game():
            subprocess.run([str(args.native_test.resolve()), '--save', str(p)], check=True,
                           creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0))
        def launcher():
            ini.write_ini(p, {'adv_keep': 'latest', 'adv_new': 42})
        with ThreadPoolExecutor(max_workers=2) as pool:
            a, b = pool.submit(game), pool.submit(launcher)
            a.result(); b.result()
        values = dict(line.split('=', 1) for line in p.read_text().splitlines() if ini.key_of(line))
        assert values['renderer'] == '2' and values['native_passes'] == '1'
        assert values['vsync'] == '1'
        assert values['adv_keep'] == 'latest' and values['adv_new'] == '42'
        assert len(values) == sum(bool(ini.key_of(line)) for line in p.read_text().splitlines())
        game(); launcher()  # Repeat across fresh opens, retaining current unrelated values.
    print('cross-language cooperating writers qualified')


if __name__ == '__main__':
    main()
