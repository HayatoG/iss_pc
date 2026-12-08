"""The 1.07 fingerprint must not depend on the dump's container: a SELF and an already decrypted ELF
of the same executable. The expected side is prepare.parse_self's unwrapping of a synthetic SELF."""
import hashlib
import os
import struct
import sys
import unittest
from pathlib import Path

ROOT = Path(os.environ.get('CODE_HASH_TEST_PORT', Path(__file__).resolve().parents[1]))
sys.path.insert(0, str(ROOT / 'scripts'))
import mod_patches
import prepare

# (p_type, offset, size, carried by the SELF), the layout of the 1.07 eboot in small.
SEGMENTS = ((1, 0x400, 0x200, True), (0x61000010, 0x600, 0x100, True), (1, 0x700, 0x100, True),
            (0x61000000, 0x800, 0x100, True), (0x6fffff00, 0x900, 0x34, True),
            (0x6fffff01, 0x934, 0x4c, False))
END = 0x980


def plain_elf():
    """A decrypted ELF: every segment present, and bytes in the gap after the program headers."""
    elf = bytearray(END)
    elf[:64] = struct.pack('<16sHHIQQQIHHHHHH', b'\x7fELF\x02\x01\x01', 0xfe10, 62, 1, 0, 64, 0, 0,
                           64, 56, len(SEGMENTS), 0, 0, 0)
    for i, (kind, offset, size, _) in enumerate(SEGMENTS):
        struct.pack_into('<IIQQQQQQ', elf, 64 + i * 56, kind, 5, offset, offset, offset, size, size, 16)
        elf[offset:offset + size] = bytes([i + 1]) * size
    elf[0x3f0:0x400] = b'\xee' * 16
    return bytes(elf)


def wrapped_self(elf):
    """The same executable as a SELF that carries only the marked segments."""
    carried = [(offset, size) for _, offset, size, keep in SEGMENTS if keep]
    inner = elf[:64 + len(SEGMENTS) * 56]
    base = 32 + len(carried) * 32
    data_at = base + len(inner)
    head = bytearray(32)
    head[:4] = b'O\x15=\x1d'
    struct.pack_into('<H', head, 24, len(carried))
    table, blobs = b'', b''
    for index, (kind, offset, size, keep) in enumerate(SEGMENTS):
        if keep:
            table += struct.pack('<QQQQ', 0x800 | index << 20, data_at + len(blobs), size, size)
            blobs += elf[offset:offset + size]
    return bytes(head) + table + inner + blobs


class CodeHashTests(unittest.TestCase):
    def setUp(self):
        self.plain = plain_elf()
        self.unwrapped = bytes(prepare.parse_self(wrapped_self(self.plain))[0])

    def test_both_containers_give_one_fingerprint(self):
        self.assertNotEqual(self.unwrapped, self.plain)
        self.assertEqual(mod_patches.code_sha256(self.plain), mod_patches.code_sha256(self.unwrapped))

    def test_unwrapped_self_keeps_its_plain_hash(self):
        # The pinned US 1.07 value was measured on this form: it must not move.
        self.assertEqual(mod_patches.code_sha256(self.unwrapped), hashlib.sha256(self.unwrapped).hexdigest())

    def test_a_changed_byte_in_any_carried_segment_changes_it(self):
        for kind, offset, size, keep in SEGMENTS:
            if keep:
                changed = bytearray(self.plain)
                changed[offset + size - 1] ^= 1
                self.assertNotEqual(mod_patches.code_sha256(bytes(changed)),
                                    mod_patches.code_sha256(self.plain), hex(kind))

    def test_not_an_elf_is_hashed_as_it_is(self):
        for data in (b'', b'fixture', b'\x7fELF' + b'\xff' * 80):
            self.assertEqual(mod_patches.code_sha256(data), hashlib.sha256(data).hexdigest())


if __name__ == '__main__':
    unittest.main()
