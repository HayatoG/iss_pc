# SPDX-License-Identifier: GPL-2.0-or-later
"""Copy only contract-owned immutable data; never writes player settings/saves."""
import argparse
import hashlib
import json
from pathlib import Path
import shutil
from validate_release import safe_name, validate_defaults
from integration_guard import verify_review

def stage(port,destination,contract):
    port=Path(port);destination=Path(destination)
    verify_review(port,contract)  # Before any staging writes; no receipt is auto-created.
    defaults = port / 'packaging/defaults'
    names = {'defaults/' + p.relative_to(defaults).as_posix()
             for p in defaults.rglob('*') if p.is_file()}
    validate_defaults(lambda name: (port / 'packaging' / name).read_bytes(), names)
    if destination.is_symlink() or getattr(destination,'is_junction',lambda:False)():raise ValueError('Release root link')
    for row in contract['copy_files']:
        safe_name(row['destination'])
        source=(port/row['source']).resolve()
        # Source may be ../scripts/benchmark within the repository, never arbitrary external files.
        if not source.is_relative_to(port.resolve().parent):raise ValueError('Source outside repository')
        data=source.read_bytes()
        if hashlib.sha256(data).hexdigest()!=row['sha256']:raise ValueError('Unqualified source: '+str(source))
        target=destination/row['destination']
        for parent in (target,*target.parents):
            if parent==destination:break
            if parent.is_symlink() or getattr(parent,'is_junction',lambda:False)():raise ValueError('Release destination link')
        target.parent.mkdir(parents=True,exist_ok=True)
        if target.is_symlink():raise ValueError('Release destination link')
        if target.exists() and target.read_bytes()!=data:raise ValueError('Conflicting staged file: '+str(target))
        if not target.exists():target.write_bytes(data)

if __name__=='__main__':
    ap=argparse.ArgumentParser();ap.add_argument('destination');ap.add_argument('--port',default=str(Path(__file__).resolve().parent.parent))
    ap.add_argument('--contract',default=str(Path(__file__).with_name('release-contract.json')))
    a=ap.parse_args();stage(a.port,a.destination,json.loads(Path(a.contract).read_text(encoding='utf-8')))
