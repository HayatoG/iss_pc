# SPDX-License-Identifier: GPL-2.0-or-later
"""Map semantic tutorial keys through verified CPU relocations; retain translated strings.

Only the six graffiti instruction keys are redirected. A bounded appended CPU item
avoids truncating translations or overwriting neighbouring strings. Existing xpps
readers validate item ownership and relocation sites. No image or glyph is authored.
"""
import struct
from types import SimpleNamespace
from xpps import kcap, knli
from graffiti_bindings import cue

VERSION = 1
KEYS = {('u_stencil_' + name): action for action, names in (
    ('tilt', ('sideways', 'sideways_can', 'sideways_controller')),
    ('shake', ('shake', 'shake_can', 'shake_controller')))
    for name in names}
MAX_POOL = 8192


def view(data):
    k = kcap.parse(data)
    if k.version != 13 or k.doff + k.dsize != len(data):
        raise ValueError('Unsupported/truncated tutorial package')
    if k.bss_items():
        raise ValueError('Tutorial package BSS requires separate qualification')
    return SimpleNamespace(k=k, mm=data, doff=k.doff, size=k.dsize,
        valid=lambda off, size=1: 0 <= off and off + size <= k.dsize,
        read=lambda off, size: bytes(data[k.doff+off:k.doff+off+size]))


def mapping(data):
    p = view(data);links = knli.read_links(p)
    if links.stats.get('bad_tag') or links.stats.get('chunk_past_end') or links.stats.get('reloc_out_of_data'):
        raise ValueError('Invalid tutorial link metadata')
    found = []
    for pos in sorted(links.positions(knli.RELOC_CPU)):
        target = struct.unpack_from('<Q', data, p.doff + pos)[0]
        owner = p.k.item_at(target)
        if owner is None or owner.type != 0:
            continue
        start = p.doff + target;end = data.find(b'\0', start, min(start+96, p.doff+owner.end))
        if end < 0:
            continue
        key = bytes(data[start:end]).decode('ascii', errors='ignore')
        if key not in KEYS:
            continue
        value = end + 1
        # String pairs use at most four alignment zeros, as existing tutorial reader.
        for _ in range(4):
            if value >= p.doff+owner.end or data[value]:
                break
            value += 1
        stop = data.find(b'\0', value, min(value+512, p.doff+owner.end))
        if stop < value:
            raise ValueError('Malformed tutorial translation')
        text = bytes(data[value:stop]).decode('utf-8', errors='strict')
        found.append(dict(key=key, action=KEYS[key], pointer=pos, target=target,
                          text=text, owner=owner.index))
    counts = {key: sum(row['key'] == key for row in found) for key in KEYS}
    if found and any(count != 1 for count in counts.values()):
        raise ValueError('Incomplete or ambiguous tutorial resource family')
    return p, found


def patch(data, labels):
    if labels.get('__style') == 'playstation':
        return bytes(data), []
    p, rows = mapping(data)
    if not rows:  # First Light's audited installed packs have no stencil resources.
        return bytes(data), []
    if p.k.table_extra != 1:
        raise ValueError('Unqualified tutorial table variant')
    pool = bytearray();changes=[]
    pool_off = (p.k.dsize + 15) & ~15
    for row in rows:
        label = cue(row['action'], labels)
        if not label or len(label.encode('utf8')) > 192:
            raise ValueError('Invalid control cue')
        # Preserve every byte of the accurate translated instruction, including accents.
        text = row['text'] + ' [' + label + ']'
        target = pool_off + len(pool)
        pool.extend(row['key'].encode('ascii') + b'\0' + text.encode('utf8') + b'\0')
        changes.append(dict(row, replacement=text, new_target=target))
    if len(pool) > MAX_POOL:
        raise ValueError('Tutorial cue allocation budget exceeded')
    # Existing offsets remain relative to doff. Extend the table before payload and
    # move doff by a 256-byte multiple, preserving all existing alignment residues.
    old=p.k;head=kcap.TABLE_HEAD;sec=kcap.SECTION;item=kcap.ITEM
    if old.table_off + old.table_size != old.doff:
        raise ValueError('Unqualified table/payload gap')
    cursor=old.table_off+head.size
    sections=bytes(data[cursor:cursor+len(old.sections)*sec.size]);cursor+=len(sections)
    items=bytes(data[cursor:cursor+len(old.items)*item.size]);cursor+=len(items)
    extra=bytes(data[cursor:old.doff])
    if len(extra)!=16:
        raise ValueError('Unexpected table trailer')
    cpu_flags={s.flags for s in old.sections if any(old.items[i].type==0 for i in range(s.first_item,s.first_item+s.count))}
    if len(cpu_flags)!=1:
        raise ValueError('Ambiguous CPU section allocation policy')
    table=head.pack(0,len(old.sections)+1,0,len(old.items)+1,0,1)
    table+=sections+sec.pack(cpu_flags.pop(),len(pool),pool_off,0,0,len(old.items),1)
    table+=items+item.pack(len(pool),pool_off,16)+extra
    new_doff=old.doff+((len(table)-old.table_size+255)//256)*256
    prefix=bytearray(data[:old.table_off]);prefix.extend(table)
    prefix.extend(bytes(new_doff-len(prefix)))
    # Table size excludes the padding; old readers permit the existing header gap.
    struct.pack_into('<I',prefix,0x1c,len(table))
    body=bytearray(data[old.doff:]);body.extend(bytes(pool_off-len(body)));body.extend(pool)
    struct.pack_into('<II',prefix,0x28,new_doff,len(body))
    for row in changes:
        struct.pack_into('<Q',body,row['pointer'],row['new_target'])
    out=bytes(prefix+body)
    _,check=mapping(out)
    if {r['key']:r['text'] for r in check}!={r['key']:r['replacement'] for r in changes}:
        raise ValueError('Tutorial pointer round-trip failed')
    return out,changes
