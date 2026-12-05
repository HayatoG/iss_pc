# SPDX-License-Identifier: GPL-2.0-or-later
"""Archive an already built stage, checking manifest/config both before and after."""
import argparse
import json
from pathlib import Path
import tempfile
import os
import zipfile
from validate_release import validate_stage,validate_zip
from integration_guard import verify_review
from check_approved_artwork import verify_for_channel

def archive_name(stage,path):
    """Members live under ONE top folder named like the stage (the upstream layout: Compress-Archive -Path <name>); the updater and the
    CI smoke test expect it."""
    return (Path(stage).name+'/'+Path(path).relative_to(stage).as_posix())

def make(stage,destination,contract,*,port=None):
    verify_review(port or Path(__file__).resolve().parent.parent,contract)
    stage=Path(stage);destination=Path(destination)
    verify_for_channel(port or Path(__file__).resolve().parent.parent,stage)
    if destination.resolve().is_relative_to(stage.resolve()):raise ValueError('Archive must be outside the stage')
    validate_stage(stage,contract)
    destination.parent.mkdir(parents=True,exist_ok=True)
    fd,name=tempfile.mkstemp(prefix=destination.name+'.',suffix='.part',dir=destination.parent);os.close(fd)
    try:
        with zipfile.ZipFile(name,'w',zipfile.ZIP_DEFLATED,compresslevel=1) as z:
            for p in sorted(stage.rglob('*')):
                if p.is_file():z.write(p,archive_name(stage,p))
        validate_zip(name,contract)
        os.replace(name,destination)
    finally:Path(name).unlink(missing_ok=True)

if __name__=='__main__':
    ap=argparse.ArgumentParser();ap.add_argument('stage');ap.add_argument('destination')
    ap.add_argument('--contract',default=str(Path(__file__).with_name('release-contract.json')))
    a=ap.parse_args();make(a.stage,a.destination,json.loads(Path(a.contract).read_text(encoding='utf-8')))
