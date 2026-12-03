# SPDX-License-Identifier: GPL-2.0-or-later
"""Fail-closed source review gate. Reads only; never applies an overlay or approves a receipt.

The receipt is created by the integrator after reviewing combined source, not by this tool.
It pins the full source closure and Claude-owned inputs before release staging.
"""
import argparse
import hashlib
import json
from pathlib import Path, PurePosixPath

class IntegrationError(ValueError):
    pass

CLAUDE_PATHS = (
    'scripts/benchmark/benchmark.py', 'scripts/benchmark/README.md',
    'scripts/benchmark/checkpoints.py', 'port/tests/test_bench_config.py',
    'port/src/runtime_pad.c', 'port/src/probe.c', 'port/src/runtime_file.c',
    'port/gpu/shim/tlg_overlay.cpp', 'port/gpu/shim/tlg_overlay.h',
    'port/gpu/shim/tlg_settings.cpp',
)

def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()

def safe_file(root, name):
    if not isinstance(name,str) or '\\' in name or ':' in name:
        raise IntegrationError('Invalid source path')
    p=PurePosixPath(name)
    if p.is_absolute() or not p.parts or any(x in ('..','.') for x in name.split('/')) or '' in name.split('/'):
        raise IntegrationError('Invalid source path')
    root=Path(root).resolve();target=root.joinpath(*p.parts)
    for part in [target,*target.parents]:
        if part==root:break
        if part.is_symlink() or getattr(part,'is_junction',lambda:False)():
            raise IntegrationError('Linked source path: '+name)
    if not target.resolve().is_relative_to(root) or not target.is_file():
        raise IntegrationError('Missing or escaping source path: '+name)
    return target

def check_overlay(candidate, authority, paths=None):
    """An old cumulative bundle must never replace a different Claude-owned input."""
    if paths is None:
        try:
            policy=json.loads(Path(__file__).with_name('integration-policy.json').read_text(encoding='utf-8'))
            paths=set(policy['claude_owned_paths'])|set(CLAUDE_PATHS)
        except (OSError,KeyError,TypeError,json.JSONDecodeError) as error:
            raise IntegrationError('Missing/invalid source policy') from error
    for name in paths:
        expected=digest(safe_file(authority,name))
        target=Path(candidate)/name
        if (target.exists() or target.is_symlink() or getattr(target,'is_junction',lambda:False)()) and digest(safe_file(candidate,name))!=expected:
            raise IntegrationError('Stale/conflicting Claude-owned payload: '+name)

def verify_review(port, contract, receipt=None):
    port=Path(port).resolve();root=port.parent
    try:
        policy=json.loads(safe_file(root,'port/packaging/integration-policy.json').read_text(encoding='utf-8'))
        data=json.loads(Path(receipt or port/'packaging/integration-review.json').read_text(encoding='utf-8'))
        if policy['schema']!=1 or data['schema']!=1 or data['status']!='reviewed-combined-source' or not data['reviewer'] or not data['reviewed_utc']:
            raise IntegrationError('Combined source review required')
        if data['contract_sha256']!=hashlib.sha256(json.dumps(contract,sort_keys=True,separators=(',',':')).encode()).hexdigest():
            raise IntegrationError('Release contract changed after review')
        rows=data['files']
        if not isinstance(rows,list) or len(rows)>10000:raise IntegrationError('Invalid review inventory')
        hashes={}
        for row in rows:
            name=row['path'];key=name.casefold()
            if key in hashes:raise IntegrationError('Duplicate source path')
            hashes[key]=row['sha256']
            if digest(safe_file(root,name))!=row['sha256']:raise IntegrationError('Source changed after review: '+name)
        owned=set(policy.get('claude_owned_paths',CLAUDE_PATHS))|set(CLAUDE_PATHS)
        required=set(policy['required_source_paths'])|owned
        if {n.casefold() for n in required}!=set(hashes):raise IntegrationError('Incomplete combined source inventory')
        if set(data['claude_authority'])!=owned:raise IntegrationError('Incomplete Claude authority inventory')
        for name,value in data['claude_authority'].items():
            if hashes[name.casefold()]!=value:raise IntegrationError('Claude authority mismatch: '+name)
        for name,value in policy['immutable_artwork'].items():
            if hashes.get(name.casefold())!=value:raise IntegrationError('Approved artwork changed: '+name)
    except (OSError,KeyError,TypeError,json.JSONDecodeError) as error:
        raise IntegrationError('Missing/invalid integration review: '+str(error)) from error
    return data

if __name__=='__main__':
    ap=argparse.ArgumentParser(description=__doc__);ap.add_argument('--candidate',required=True);ap.add_argument('--authoritative-root',required=True)
    args=ap.parse_args();check_overlay(args.candidate,args.authoritative_root)
    print('Claude-owned overlay inputs match; this does not approve a release or merge.')
