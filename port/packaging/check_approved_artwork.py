# SPDX-License-Identifier: GPL-2.0-or-later
"""Public-release artwork gate. Build tooling only; never starts a launcher/game.

Files being present is insufficient: require default activation, reviewed runtime
qualification and matching compiled launchers. No player switch or marker is used.
"""
import ast
import hashlib
import json
import marshal
from pathlib import Path
import dis

INPUTS = ('approved_prompts.py','prompt_font.py','touchpad_prompts.py',
          'prompt_style.py','graffiti_bindings.py','graffiti_cues.py',
          'keyboard_scancode_assets.json','sdl_key_names.json','letter-contours.json','prompt_drawing.py')
CHECKS = ('default_clean_install','default_upgrade','bindings','colors_and_alpha',
          'pause_map_gameplay_power_tutorials','specialized_graffiti_priority',
          'playstation_exceptions','installed_language_resource_coverage',
          'qt_and_recomp_direct_play_paths')
# Release support policy (user-approved 2026-12-02): the Qt launcher (Qt Play and RecompLauncher/direct
# --play via the same executable) is the qualified primary path for both games. The Classic launcher
# stays in the package as a legacy, unsupported option: it is never attested as artwork-qualified and
# must not carry a private artwork module, but it does not block primary qualification.
PRIMARY_LAUNCHER = 'inFAMOUS Second Son'
CLASSIC_LAUNCHER = 'inFAMOUS Second Son (classic)'
SUPPORT_POLICY = {'primary_launchers': [PRIMARY_LAUNCHER], 'classic': 'unsupported-legacy'}


def digest(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def frozen_state(path):
    # PyInstaller is an existing build dependency, never an end-user requirement.
    from PyInstaller.archive.readers import CArchiveReader
    reader=CArchiveReader(str(path))
    pyz=reader.open_embedded_archive(next(n for n in reader.toc if n.startswith('PYZ') and n.endswith('.pyz')))
    payload=pyz.extract('approved_prompts')
    code=marshal.loads(payload) if isinstance(payload,bytes) else payload
    ops=list(dis.get_instructions(code))
    enabled=next(ops[i-1].argval for i,op in enumerate(ops)
                 if op.opname=='STORE_NAME' and op.argval=='RUNTIME_COLOR_VALIDATED')
    return enabled,'approved_prompts_devtest' in pyz.toc


def verify_public_default(port,stage):
    port=Path(port);stage=Path(stage);launcher=port/'launcher'
    tree=ast.parse((launcher/'approved_prompts.py').read_text(encoding='utf-8'))
    node=next(n for n in tree.body if isinstance(n,ast.Assign) and any(isinstance(t,ast.Name) and t.id=='RUNTIME_COLOR_VALIDATED' for t in n.targets))
    if ast.literal_eval(node.value) is not True:
        raise ValueError('Approved artwork public default is not runtime-qualified; packaged PNGs alone do not meet the release requirement')
    evidence=json.loads((port/'packaging/approved-artwork-qualification.json').read_text(encoding='utf-8'))
    if evidence.get('schema')!=1 or evidence.get('status')!='qualified':
        raise ValueError('Approved artwork runtime qualification is pending')
    if evidence.get('support_policy')!=SUPPORT_POLICY:
        raise ValueError('Primary-launcher support policy (Classic unsupported) is not recorded')
    for name in INPUTS:
        if evidence.get('source_sha256',{}).get(name)!=digest(launcher/name):
            raise ValueError('Artwork qualification source changed: '+name)
    for game in ('second_son','first_light'):
        results=evidence.get('games',{}).get(game,{})
        if any(results.get(check) is not True for check in CHECKS):
            raise ValueError('Incomplete public artwork qualification: '+game)
    # Spanish failures are reports, English was not reverified: require both observations.
    if not {'english','spanish'} <= set(evidence.get('second_son_runtime_languages',[])):
        raise ValueError('Second Son English and Spanish runtime observations are required')
    assets=launcher/'approved_prompt_assets'
    if evidence.get('asset_manifest_sha256')!=digest(assets/'SHA256.json'):
        raise ValueError('Artwork qualification asset manifest changed')
    hashes=json.loads((assets/'SHA256.json').read_text(encoding='utf-8'))
    if sum(name.endswith('.png') for name in hashes)!=174:raise ValueError('Expected all174 approved PNGs')
    for name,expected in hashes.items():
        p=Path(name)
        if p.is_absolute() or '..' in p.parts or '\\' in name:raise ValueError('Invalid artwork manifest path')
        if digest(assets/name)!=expected or digest(stage/'_internal/approved_prompt_assets'/name)!=expected:
            raise ValueError('Missing/changed source or packaged artwork: '+name)
    for name in ('keyboard_scancode_assets.json','sdl_key_names.json','letter-contours.json','prompt_drawing.py','OFL-Barlow.txt'):
        if digest(launcher/name)!=digest(stage/'_internal'/name):raise ValueError('Missing/changed artwork dependency: '+name)
    # Handles the existing Windows and Linux frozen launcher names.
    suffix='.exe' if (stage/(PRIMARY_LAUNCHER+'.exe')).is_file() else ''
    name=PRIMARY_LAUNCHER+suffix
    if evidence.get('executable_sha256',{}).get(name)!=digest(stage/name):
        raise ValueError('Compiled launcher is not the runtime-qualified artifact: '+name)
    enabled,private=frozen_state(stage/name)
    if enabled is not True or private:raise ValueError('Public launcher retains disabled/private artwork selection: '+name)
    classic=stage/(CLASSIC_LAUNCHER+suffix)
    if classic.is_file():
        # Distributed but unsupported: no artwork attestation may exist for it, no private module may ship in it,
        # and the player-facing README must say it is a legacy unsupported option.
        if any(key.startswith(CLASSIC_LAUNCHER) for key in evidence.get('executable_sha256',{})):
            raise ValueError('The Classic launcher must not be attested as runtime-qualified')
        if frozen_state(classic)[1]:raise ValueError('Classic launcher retains a private artwork module')
        readme=stage/'README-player.md'
        text=readme.read_text(encoding='utf-8',errors='replace').lower() if readme.is_file() else ''
        if 'classic' not in text or 'unsupported' not in text:
            raise ValueError('The README must label the Classic launcher as a legacy unsupported option')
    if any(p.name=='ENABLE-UNVALIDATED-APPROVED-PROMPTS.txt' for p in stage.rglob('ENABLE-UNVALIDATED-APPROVED-PROMPTS.txt')):
        raise ValueError('Private artwork marker in public release')


BETA_SCOPE = 'experimental-beta-only'
OWNER_STABLE_SCOPE = 'stable-without-colour-qualification'


def _active_is_unconditional(launcher):
    """The approved artwork is the default for every profile: approved_prompts.active() just returns True (no marker, flag or setting)."""
    tree=ast.parse((launcher/'approved_prompts.py').read_text(encoding='utf-8'))
    fn=next((n for n in tree.body if isinstance(n,ast.FunctionDef) and n.name=='active'),None)
    if fn is None:return False
    body=[n for n in fn.body if not (isinstance(n,ast.Expr) and isinstance(getattr(n,'value',None),ast.Constant) and isinstance(n.value.value,str))]
    return len(body)==1 and isinstance(body[0],ast.Return) and isinstance(body[0].value,ast.Constant) and body[0].value.value is True


def verify_beta_default(port,stage):
    return _verify_authorized_default(port,stage,'beta_authorization',BETA_SCOPE,'Beta channel','beta')


def verify_owner_stable(port,stage,release):
    """A stable release the repository owner decided to publish without the runtime colour qualification. It claims no
    qualification: it requires the recorded decision, valid for that one release name, and the same checks as the beta."""
    return _verify_authorized_default(port,stage,'owner_stable_authorization',OWNER_STABLE_SCOPE,'Owner stable channel',
                                      'owner-stable',release)


def _verify_authorized_default(port,stage,key,scope,label,result,release=None):
    """Experimental-beta channel (ISS_RELEASE_CHANNEL=beta). It does NOT claim runtime colour qualification and never sets
    RUNTIME_COLOR_VALIDATED: it requires the owner's recorded beta authorization (an authorization, not a qualification),
    the approved artwork as the unconditional default, intact assets/dependencies and no private module or marker.
    A source that already claims RUNTIME_COLOR_VALIDATED = True must pass the full stable check instead."""
    port=Path(port);stage=Path(stage);launcher=port/'launcher'
    tree=ast.parse((launcher/'approved_prompts.py').read_text(encoding='utf-8'))
    node=next(n for n in tree.body if isinstance(n,ast.Assign) and any(isinstance(t,ast.Name) and t.id=='RUNTIME_COLOR_VALIDATED' for t in n.targets))
    if ast.literal_eval(node.value) is True:
        return verify_public_default(port,stage)
    evidence=json.loads((port/'packaging/approved-artwork-qualification.json').read_text(encoding='utf-8'))
    if evidence.get('schema')!=1 or evidence.get('status')=='qualified':
        raise ValueError(label+': the record must be a pending record (a qualified record must match RUNTIME_COLOR_VALIDATED)')
    auth=evidence.get(key)
    if not isinstance(auth,dict) or auth.get('scope')!=scope or not auth.get('authorized_by') or not auth.get('authorized_utc') \
       or auth.get('runtime_color_validated') is not False or not auth.get('basis'):
        raise ValueError(label+': the '+key.replace('_',' ')+' is missing or not truthful (scope, authorized_by, authorized_utc, runtime_color_validated=false, basis)')
    if release is not None and (not release or auth.get('release')!=release):
        raise ValueError(label+': the authorization is for release '+repr(auth.get('release'))+', not '+repr(release))
    if evidence.get('support_policy')!=SUPPORT_POLICY:
        raise ValueError('Primary-launcher support policy (Classic unsupported) is not recorded')
    if not _active_is_unconditional(launcher):
        raise ValueError(label+': approved artwork is not the unconditional default (approved_prompts.active)')
    assets=launcher/'approved_prompt_assets'
    hashes=json.loads((assets/'SHA256.json').read_text(encoding='utf-8'))
    if sum(name.endswith('.png') for name in hashes)!=174:raise ValueError('Expected all174 approved PNGs')
    for name,expected in hashes.items():
        p=Path(name)
        if p.is_absolute() or '..' in p.parts or '\\' in name:raise ValueError('Invalid artwork manifest path')
        if digest(assets/name)!=expected or digest(stage/'_internal/approved_prompt_assets'/name)!=expected:
            raise ValueError('Missing/changed source or packaged artwork: '+name)
    for name in ('keyboard_scancode_assets.json','sdl_key_names.json','letter-contours.json','prompt_drawing.py','OFL-Barlow.txt'):
        if digest(launcher/name)!=digest(stage/'_internal'/name):raise ValueError('Missing/changed artwork dependency: '+name)
    suffix='.exe' if (stage/(PRIMARY_LAUNCHER+'.exe')).is_file() else ''
    name=PRIMARY_LAUNCHER+suffix
    if frozen_state(stage/name)[1]:raise ValueError('Public launcher retains a private artwork module: '+name)
    classic=stage/(CLASSIC_LAUNCHER+suffix)
    if classic.is_file():
        if frozen_state(classic)[1]:raise ValueError('Classic launcher retains a private artwork module')
        readme=stage/'README-player.md'
        text=readme.read_text(encoding='utf-8',errors='replace').lower() if readme.is_file() else ''
        if 'classic' not in text or 'unsupported' not in text:
            raise ValueError('The README must label the Classic launcher as a legacy unsupported option')
    if any(p.name=='ENABLE-UNVALIDATED-APPROVED-PROMPTS.txt' for p in stage.rglob('ENABLE-UNVALIDATED-APPROVED-PROMPTS.txt')):
        raise ValueError('Private artwork marker in public release')
    return result


def verify_for_channel(port,stage,channel=None):
    """channel None = ISS_RELEASE_CHANNEL (default stable). Only the exact values "beta" (experimental) and "owner-stable"
    (ISS_RELEASE_NAME must match the recorded decision) leave the strict stable check."""
    import os
    channel=(os.environ.get('ISS_RELEASE_CHANNEL','stable') if channel is None else channel).strip().lower()
    if channel=='beta':
        print('Release channel: BETA (experimental): approved artwork is the default; runtime colour qualification is NOT claimed.')
        return verify_beta_default(port,stage)
    if channel=='owner-stable':
        release=os.environ.get('ISS_RELEASE_NAME','').strip()
        print('Release channel: STABLE by owner decision for '+repr(release)+': runtime colour qualification is NOT claimed.')
        return verify_owner_stable(port,stage,release)
    return verify_public_default(port,stage)