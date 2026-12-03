# SPDX-License-Identifier: GPL-2.0-or-later
"""Use the renderer's motion-key contract, never ordinary action labels as motion keys."""
import os

VERSION = 1
ENV_KEYS = ('TLG_GRAFFITI_TILT_RIGHT', 'TLG_GRAFFITI_TILT_LEFT', 'TLG_GRAFFITI_SHAKE')
# Audited RC6 runtime_pad.c:1126 /686. These motion keys are outside key_map.
LEGACY = ('T', 'G', 'Y')


def from_probe(output, environment=None):
    env = os.environ if environment is None else environment
    lines = [line for line in output.splitlines() if line.startswith('GraffitiKeys: ')]
    if not lines:
        if any(key in env for key in ENV_KEYS):
            raise ValueError('This renderer does not advertise configurable graffiti keys')
        return dict(zip(('right', 'left', 'shake'), LEGACY), capability='legacy-fixed')
    if len(lines) != 1:
        raise ValueError('Ambiguous graffiti binding report')
    fields = lines[0].removeprefix('GraffitiKeys: ').split('|')
    if len(fields) != 4 or fields[0] != 'v1':
        raise ValueError('Unsupported graffiti binding report')
    if any(not value or value == 'none' or len(value) > 64 or '\x00' in value for value in fields[1:]):
        raise ValueError('Disabled or invalid required graffiti binding')
    return dict(zip(('right', 'left', 'shake'), fields[1:]), capability='runtime-v1')


def cue(action, labels):
    if labels.get('__style') == 'playstation':
        return None
    if labels.get('__style') == 'xbox':
        # runtime_pad sample_motion: BOTH stick clicks enable sensor mode; south shakes.
        return 'LS+RS' if action == 'tilt' else labels.get('cross', 'A')
    bindings = labels.get('__graffiti_bindings')
    if not isinstance(bindings, dict) or not all(bindings.get(k) for k in ('right', 'left', 'shake')):
        raise ValueError('Missing authoritative motion bindings')
    return (bindings['right'] + '/' + bindings['left']) if action == 'tilt' else bindings['shake']
