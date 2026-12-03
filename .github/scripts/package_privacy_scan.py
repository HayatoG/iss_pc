#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Pre-publication privacy scan of the release packages (.zip / .tar.gz), nested zips included.

Fails (exit 1) when an archive contains the home folder of a non-CI user, a webhook URL, a credential, a personal save/
dump/log file or an optional extra denylist term (PRIVACY_EXTRA_DENYLIST, comma separated, supplied by the environment and
never stored in the repository). Matched text is never printed (a public CI log must not carry what it found): only the
category, the archive member, the offset and a short digest are reported.
Usage: package_privacy_scan.py <archive> [<archive> ...]
"""
import hashlib
import io
import os
import re
import sys
import tarfile
import zipfile

CI_USERS = r'runner|runneradmin|Public|Default|All Users|Administrator|Default User|Username|User|user|YourName|you|name|ana'
PATTERNS = {
    'windows-user-path': re.compile(rb'[A-Za-z]:[\\/]{1,2}Users[\\/]{1,2}(?!(?:' + CI_USERS.encode() + rb')[\\/ "\'\x00])[^\\/\s"\'\x00<>|?*:%$]{2,}'),
    'posix-home-path': re.compile(rb'(?:/home|/Users)/(?!(?:runner|user|ubuntu|username|you|ana)/)[A-Za-z_][A-Za-z0-9_.-]{1,31}/'),
    'discord-webhook': re.compile(rb'discord(?:app)?\.com/api/webhooks/\d{5,}/[\w-]{20,}'),
    'credential': re.compile(rb'(?:gh[pousr]_[A-Za-z0-9]{30,}|github_pat_[A-Za-z0-9_]{30,}|AKIA[0-9A-Z]{16}|xox[baprs]-[A-Za-z0-9-]{10,}|-----BEGIN (?:RSA |EC |OPENSSH |DSA |)PRIVATE KEY-----)'),
}
PERSONAL_NAMES = re.compile(r'(^|/)(savedata(_backups)?|trophies)/|(^|/)infamousss(auto|user)\d*(\.sce_sys)?(/|$)|\.(dmp|pdb|log)$|(^|/)gpu-crash|(^|/)(crashes|screenshots)/', re.I)
NESTED_ALLOWED = {'scripts/benchmark/saves/benchmark.zip'}   # the upstream benchmark fixture: bytes are scanned, its member names are not
MAX_MEMBER = 600 * 1024 * 1024


def digest(b):
    return hashlib.sha256(b).hexdigest()[:8]


def extra_terms():
    return [t.strip().lower().encode() for t in os.environ.get('PRIVACY_EXTRA_DENYLIST', '').split(',') if len(t.strip()) >= 3]


# Third-party runtime and libraries (Qt/PySide, the Python runtime, bundled DLLs) carry their own upstream build paths and key-format strings.
# They are checked for webhooks and the optional denylist only; everything we build (executables, launcher resources, data) gets every check.
THIRD_PARTY = re.compile(r'(^|/)(_internal/(PySide6|shiboken6)/|_internal/[^/]+\.(pyd|dll)$|_internal/base_library\.zip|out/[^/]+\.dll$|_internal/.*/[^/]+\.(pyd|dll)$|_internal/(libQt6[A-Za-z0-9]+|libpython3\.[0-9]+|libqopensslbackend)\.so(\.[0-9.]+)*$)', re.I)


def scan_bytes(name, data, findings, terms):
    third_party = bool(THIRD_PARTY.search(name.split('!')[0]))
    views = [('', data)]
    if data[:2] == b'MZ' or data[:4] == b'\x7fELF' or b'\x00' in data[:4096]:
        views += [('utf16:', data[0::2]), ('utf16:', data[1::2])]   # UTF-16LE text: ASCII letters on every second byte
    for prefix, view in views:
        for category, rx in PATTERNS.items():
            if third_party and category in ('windows-user-path', 'posix-home-path', 'credential'):
                continue
            for m in rx.finditer(view):
                findings.append((prefix + category, name, m.start(), digest(m.group(0))))
                if len(findings) > 200:
                    return
        low = view.lower() if terms else b''
        for t in terms:
            i = low.find(t)
            if i >= 0:
                findings.append((prefix + 'extra-denylist', name, i, digest(t)))


def scan_zip(label, zf, findings, terms, depth=0):
    for info in zf.infolist():
        if info.is_dir():
            continue
        name = f'{label}!{info.filename}' if label else info.filename
        if PERSONAL_NAMES.search(info.filename) and not (depth and any(label.split('!')[-1].endswith(a) for a in NESTED_ALLOWED)):
            findings.append(('personal-file-name', name, 0, digest(info.filename.encode())))
        if info.file_size > MAX_MEMBER:
            findings.append(('oversized-member', name, 0, '-'))
            continue
        data = zf.read(info)
        if info.filename.lower().endswith('.zip') and depth < 2:
            try:
                scan_zip(name, zipfile.ZipFile(io.BytesIO(data)), findings, terms, depth + 1)
            except zipfile.BadZipFile:
                pass
        scan_bytes(name, data, findings, terms)


def scan_archive(path, terms=None):
    findings, terms = [], extra_terms() if terms is None else terms
    if path.lower().endswith('.zip'):
        scan_zip('', zipfile.ZipFile(path), findings, terms)
    else:
        with tarfile.open(path, 'r:*') as tf:
            for m in tf:
                if not m.isfile():
                    continue
                if PERSONAL_NAMES.search(m.name):
                    findings.append(('personal-file-name', m.name, 0, digest(m.name.encode())))
                if m.size > MAX_MEMBER:
                    findings.append(('oversized-member', m.name, 0, '-'))
                    continue
                data = tf.extractfile(m).read()
                if m.name.lower().endswith('.zip'):
                    try:
                        scan_zip(m.name, zipfile.ZipFile(io.BytesIO(data)), findings, terms, 1)
                    except zipfile.BadZipFile:
                        pass
                scan_bytes(m.name, data, findings, terms)
    return findings


def main(argv):
    if not argv:
        print(__doc__)
        return 2
    bad = 0
    for path in argv:
        findings = scan_archive(path)
        print(f'{os.path.basename(path)}: {len(findings)} privacy finding(s)')
        for category, name, offset, short in findings[:40]:
            print(f'  [{category}] {name} @{offset} digest {short}')
        bad += bool(findings)
    print('PRIVACY SCAN FAILED: nothing is published' if bad else 'privacy scan clean (generic patterns, no extra denylist hits)')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))