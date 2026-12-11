# SPDX-License-Identifier: GPL-2.0-or-later
"""Regenerate exact bundled-default byte identities before release-contract review."""
import hashlib
import json
from pathlib import Path

def generate(base):
    base = Path(base)
    result = {}
    for path in sorted(base.rglob('*')):
        if path.is_symlink():
            raise ValueError('Linked bundled default')
        if path.is_file() and path != base / 'manifest.json':
            result[path.relative_to(base).as_posix()] = hashlib.sha256(path.read_bytes()).hexdigest()
    (base / 'manifest.json').write_text(json.dumps(result, indent=2) + '\n',
                                      encoding='utf-8', newline='\n')
    return result

if __name__ == '__main__':
    generate(Path(__file__).with_name('defaults'))
