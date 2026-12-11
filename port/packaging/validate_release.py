# SPDX-License-Identifier: GPL-2.0-or-later
"""Fail-closed distribution checks. Uses only Python stdlib; never runs a binary."""
import argparse
import hashlib
import json
from pathlib import Path, PurePosixPath
import stat
import zipfile
import sys
sys.path[:0]=[str(Path(__file__).resolve().parent)]
import check_renderer_defaults as renderer_defaults

class PackageError(ValueError):pass

PRIVATE={'user','savedata','savedata_backups','cache','mods','settings.json','tlg.ini','mods.json',
         'eboot.bin','sce_sys','sce_module','.git'}
MARKER='PACKAGING-SUPPORT-ONLY.json'

def digest(data):return hashlib.sha256(data).hexdigest()

def safe_name(name):
    p=PurePosixPath(name)
    if not name or '\\' in name or p.is_absolute() or any(x in ('.','..','') or ':' in x for x in name.split('/')):
        raise PackageError('Unsafe package path: '+name)
    if any(x.casefold() in PRIVATE for x in p.parts):raise PackageError('Player/game data in release: '+name)

def validate_config(data,contract):
    try:c=json.loads(data)
    except (ValueError,UnicodeError) as e:raise PackageError('Invalid recomplauncher.json') from e
    if not isinstance(c,dict) or c.get('format')!=1:raise PackageError('RecompLauncher format')
    if c.get('repo')!='HayatoG/iss_pc' or c.get('start')!=contract['start']:raise PackageError('Release launch contract')
    if c.get('config')!=contract['config']:raise PackageError('Player settings path contract')
    if 'min' in c:raise PackageError('Unsupported legacy min field')
    if any(x.get('always') for x in c.get('config',[])):raise PackageError('Unapproved forced player settings')
    # This exact document was validated against the recorded official schema.
    # Changes require schema requalification and a new contract, not a guessed hit.
    if digest(data)!=contract['recomplauncher_sha256']:raise PackageError('Unqualified RecompLauncher document change')
    return c

def validate_defaults(read, names):
    """Validate the inner defaults manifest against final staged bytes, not just outer pins."""
    manifest_name = 'defaults/manifest.json'
    if manifest_name not in names:
        raise PackageError('Missing bundled defaults manifest')
    try:
        entries = json.loads(read(manifest_name))
    except (ValueError, UnicodeError) as error:
        raise PackageError('Invalid bundled defaults manifest') from error
    if not isinstance(entries, dict) or not entries:
        raise PackageError('Empty/invalid bundled defaults manifest')
    expected = set()
    for asset, checksum in entries.items():
        if not isinstance(asset, str):
            raise PackageError('Invalid bundled default path')
        safe_name(asset)
        name = 'defaults/' + asset
        if not asset.startswith(('second-son/', 'first-light/')) or name == manifest_name:
            raise PackageError('Invalid bundled default family')
        expected.add(name)
        if name not in names or not isinstance(checksum, str) or digest(read(name)) != checksum:
            raise PackageError('Bundled default checksum: ' + asset)
    actual = {name for name in names if name.startswith('defaults/') and name != manifest_name}
    if expected != actual:
        raise PackageError('Unlisted bundled defaults')

def validate_files(read,names,contract,*,support=False,platform='windows'):
    names=set(names)
    for name in names:safe_name(name)
    if 'recomplauncher.json' not in names:raise PackageError('Missing recomplauncher.json')
    validate_config(read('recomplauncher.json'),contract)
    for name,expected in contract['managed_data'].items():
        if name not in names:raise PackageError('Missing distributable: '+name)
        if digest(read(name))!=expected:raise PackageError('Distributable checksum: '+name)
    problems=renderer_defaults.check_files(read,names)
    if problems:raise PackageError('Renderer defaults: '+'; '.join(problems))
    validate_defaults(read, names)
    if not support:
        if MARKER in names:raise PackageError('Support overlay is not a runnable release')
        required=contract['runtime_required'][platform]
        for name in required:
            if name not in names:raise PackageError('Missing qualified build artifact: '+name)
    if 'package-files.json' not in names:raise PackageError('Missing release update manifest')
    try:manifest=json.loads(read('package-files.json'));entries={r['path']:r for r in manifest['files']}
    except (ValueError,KeyError,TypeError) as e:raise PackageError('Invalid release update manifest') from e
    if manifest.get('schema')!=1 or len(entries)!=len(manifest['files']):raise PackageError('Invalid manifest schema/duplicates')
    if set(entries)!=names-{'package-files.json'}:raise PackageError('Unlisted/missing release files')
    for name,row in entries.items():
        data=read(name)
        if row.get('size')!=len(data) or row.get('sha256')!=digest(data):raise PackageError('Release hash: '+name)
    if 'recomplauncher.json' not in entries:raise PackageError('RecompLauncher is not update-manifest owned')

def validate_stage(stage,contract,*,support=False,platform='windows'):
    stage=Path(stage)
    files=[]
    for p in stage.rglob('*'):
        if p.is_symlink() or getattr(p,'is_junction',lambda:False)():raise PackageError('Link in release')
        if p.is_file():files.append(p.relative_to(stage).as_posix())
    return validate_files(lambda n:(stage/n).read_bytes(),files,contract,support=support,platform=platform)

def package_root_prefix(names):
    """The release layout is ONE top folder (Compress-Archive -Path <name> / tar <name>), as in every upstream package; a flat archive
    (files at the root) is also accepted. Returns the 'folder/' prefix to strip, or ''."""
    tops={n.split('/',1)[0] for n in names}
    return next(iter(tops))+'/' if len(tops)==1 and names and all('/' in n for n in names) else ''

def validate_zip(path,contract,*,support=False,platform='windows'):
    with zipfile.ZipFile(path) as z:
        entries=[x for x in z.infolist() if not x.is_dir()]
        if len({x.filename.casefold() for x in entries})!=len(entries):raise PackageError('Duplicate ZIP path')
        if any(stat.S_ISLNK(x.external_attr>>16) or x.flag_bits&1 for x in entries):raise PackageError('Link/encrypted ZIP')
        if z.testzip() is not None:raise PackageError('Corrupt ZIP')
        names=[x.filename for x in entries]; prefix=package_root_prefix(names)
        return validate_files(lambda n:z.read(prefix+n),[n[len(prefix):] for n in names],contract,support=support,platform=platform)

def main():
    ap=argparse.ArgumentParser();ap.add_argument('kind',choices=('stage','zip'));ap.add_argument('path')
    ap.add_argument('--contract',default=str(Path(__file__).with_name('release-contract.json')))
    ap.add_argument('--support-only',action='store_true');ap.add_argument('--platform',choices=('windows','linux'),default='windows')
    a=ap.parse_args();contract=json.loads(Path(a.contract).read_text(encoding='utf-8'))
    try:(validate_stage if a.kind=='stage' else validate_zip)(a.path,contract,support=a.support_only,platform=a.platform)
    except (OSError,ValueError,zipfile.BadZipFile) as e:ap.exit(1,'Package check failed: '+str(e)+'\n')
    print('Package contract OK'+(' (support-only, not runnable)' if a.support_only else ''))

if __name__=='__main__':main()
