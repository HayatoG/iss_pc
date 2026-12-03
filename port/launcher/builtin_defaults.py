# SPDX-License-Identifier: GPL-2.0-or-later
"""Recovered distribution defaults: create missing files only, never selections updates."""
import hashlib
import json
import os
from pathlib import Path
import tempfile

_done=set()


def _publish_missing(target, data):
    target.parent.mkdir(parents=True,exist_ok=True)
    fd,name=tempfile.mkstemp(prefix='.iss-default-',dir=target.parent)
    try:
        with os.fdopen(fd,'wb') as stream:
            stream.write(data);stream.flush();os.fsync(stream.fileno())
        try:
            os.link(name,target)  # atomic no-replace publication on supported filesystems
        except FileExistsError:
            return
        except OSError:
            if os.name=='nt':
                try:os.rename(name,target)  # Windows rename refuses an existing destination
                except FileExistsError:return
            else:
                raise  # Do not fall back to replacing a player's file.
    finally:
        Path(name).unlink(missing_ok=True)


def seed_missing(port, user, *, first_light=False):
    port=Path(port).resolve();user=Path(user).resolve()
    key=(str(port),str(user),first_light)
    if key in _done:return
    base=port/'defaults'
    if not base.is_dir():base=port/'packaging/defaults'
    manifest=json.loads((base/'manifest.json').read_text(encoding='utf-8'))
    family='first-light' if first_light else 'second-son'
    targets={'PUT-YOUR-DLC-HERE.txt':'dlc/PUT-YOUR-DLC-HERE.txt'}
    if not first_light:
        targets.update({'default-selections.json':'mods.json',
            **{name:'mods/'+name for name in ('iss_godmode.xml','iss_infinite_energy.xml','iss_video_dash_endless.xml')}})
    for name,relative in targets.items():
        target=user/relative
        # Broken links and user-managed links/files are also existing choices.
        if os.path.lexists(target):continue
        for parent in target.parents:
            if parent==user:break
            if parent.is_symlink() or getattr(parent,'is_junction',lambda:False)():
                raise OSError('Defaults will not follow a user subdirectory link')
        asset=family+'/'+name
        data=(base/asset).read_bytes()
        if hashlib.sha256(data).hexdigest()!=manifest[asset]:raise ValueError('Default checksum: '+asset)
        _publish_missing(target,data)
    _done.add(key)
