# SPDX-License-Identifier: GPL-2.0-or-later
"""Fetches the pinned shader tools of packaging/windows/shader-tools-pins.json into a package (packaging time only).

usage (MSYS2 CLANG64 shell, from port/): python packaging/windows/fetch_shader_tools.py <dest tools/shader-local>
For each archive: download the exact file name from the MSYS2 mirror, check its size and SHA-256, verify its
detached signature with the existing MSYS2 pacman keyring (no key import or retrieval), extract ONLY the listed
members, and check every extracted file's SHA-256. Any mismatch fails the packaging. Nothing is installed; the
player's computer never downloads anything.
"""
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
import urllib.parse
import urllib.request
from pathlib import Path

HERE = Path(__file__).resolve().parents[2]          # port/
MANIFEST = HERE / 'packaging' / 'windows' / 'shader-tools-pins.json'   # build-time pins (not shipped)


def sha256(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for chunk in iter(lambda: f.read(1 << 20), b''):
            h.update(chunk)
    return h.hexdigest()


def posix(path):
    """MSYS2 gpg/tar take drive paths in /c/... form (a drive-letter path reads as relative)."""
    text = Path(path).as_posix()
    return '/' + text[0].lower() + text[2:] if len(text) > 1 and text[1] == ':' else text


def download(url, dest, size):
    request = urllib.request.Request(url, headers={'User-Agent': 'iss_pc-packaging'})
    with urllib.request.urlopen(request, timeout=120) as response, open(dest, 'wb') as out:
        shutil.copyfileobj(response, out)
    if dest.stat().st_size != size:
        sys.exit(f'{dest.name}: {dest.stat().st_size} bytes, expected {size}')


def main():
    dest = Path(sys.argv[1])
    manifest = json.loads(MANIFEST.read_text(encoding='utf-8'))
    gpg, tar = shutil.which('gpg'), shutil.which('tar')
    if not gpg or not tar:
        sys.exit('gpg and tar (MSYS2) are required to verify and extract the pinned tools')
    dest.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        for archive in manifest['archives']:
            name = archive['name']
            url = manifest['mirror'] + urllib.parse.quote(name)
            path, sig = tmp / name, tmp / (name + '.sig')
            download(url, path, archive['bytes'])
            if sha256(path) != archive['sha256']:
                sys.exit(f'{name}: SHA-256 mismatch')
            request = urllib.request.Request(url + '.sig', headers={'User-Agent': 'iss_pc-packaging'})
            with urllib.request.urlopen(request, timeout=60) as response:
                sig.write_bytes(response.read(65536))
            status = subprocess.run([gpg, '--homedir', '/etc/pacman.d/gnupg', '--batch', '--no-auto-key-retrieve',
                                     '--status-fd', '1', '--verify', posix(sig), posix(path)],
                                    capture_output=True, text=True, timeout=60)
            lines = status.stdout.splitlines()
            if status.returncode or not any(' GOODSIG ' in l for l in lines) or \
                    not any(' VALIDSIG ' in l for l in lines) or \
                    not any(l.split()[1] in ('TRUST_FULLY', 'TRUST_ULTIMATE') for l in lines if l.startswith('[GNUPG:] TRUST_')):
                sys.exit(f'{name}: signature not verified by the MSYS2 keyring')
            out = tmp / 'x'
            out.mkdir(exist_ok=True)
            subprocess.run([tar, '--zstd', '-xf', posix(path), '-C', posix(out), *archive['files']],
                           check=True, timeout=120)
            for member in archive['files']:
                target = dest / Path(member).name
                shutil.copyfile(out / member, target)
                want = manifest['files'][target.name]
                if sha256(target) != want:
                    sys.exit(f'{target.name}: SHA-256 mismatch after extraction')
                print(f'shader tool {target.name} ok ({name})')
    missing = [n for n in manifest['files'] if not (dest / n).is_file()]
    if missing:
        sys.exit('missing shader tools: ' + ', '.join(missing))


if __name__ == '__main__':
    main()
