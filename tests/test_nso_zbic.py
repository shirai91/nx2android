"""ZBIC modules stored again without compression (porter/nso_zbic.py); a stand-in decoder, no game assets."""
import hashlib
from pathlib import Path
import struct
import sys
import tempfile
import types
import unittest
from unittest.mock import patch

from porter import nso_zbic

SEGS = (b'text' * 300, b'ro' * 100, b'data' * 50)


def nso(segs=SEGS, flags=0xbf, pack=lambda b: b[::-1][:-4]):
    """an NSO whose compressed segments are pack(segment)"""
    d = bytearray(0x118); d[:4] = b'NSO0'; struct.pack_into('<I', d, 0xc, flags); mem = 0
    for i, s in enumerate(segs):
        c = pack(s) if flags >> i & 1 else s
        struct.pack_into('<III', d, 0x10 + 0x10 * i, len(d), mem, len(s)); struct.pack_into('<I', d, 0x60 + 4 * i, len(c)); d[0xa0 + 0x20 * i:0xc0 + 0x20 * i] = hashlib.sha256(s).digest()
        d += c; mem += 0x1000
    return bytes(d)


def decoder(b): return next(s for s in SEGS if s[::-1][:-4] == b)


class Zbic(unittest.TestCase):
    def test_a_packed_module_becomes_a_plain_one(self):
        with tempfile.TemporaryDirectory() as tmp, patch.dict(sys.modules, {'zbic': types.SimpleNamespace(decompress=decoder)}):
            d = Path(tmp); (d / 'main').write_bytes(nso()); (d / 'sdk').write_bytes(nso(flags=0x3f)); (d / 'main.npdm').write_bytes(b'META')
            self.assertEqual(nso_zbic.unpack(d), ['main']); b = (d / 'main').read_bytes()
            self.assertEqual(struct.unpack_from('<I', b, 0xc)[0], 0x38)
            for i, s in enumerate(SEGS):
                off, mem, size = struct.unpack_from('<III', b, 0x10 + 0x10 * i); self.assertEqual((b[off:off + size], mem), (s, 0x1000 * i))
            self.assertEqual((d / 'sdk').read_bytes(), nso(flags=0x3f)); self.assertEqual(nso_zbic.unpack(d), [])

    def test_damage_and_a_missing_package_are_named(self):
        with self.assertRaisesRegex(nso_zbic.Error, 'SHA-256'): nso_zbic.plain(nso(), 'main', lambda b: decoder(b).replace(b't', b'x'))
        with self.assertRaisesRegex(nso_zbic.Error, 'not the'): nso_zbic.plain(nso(), 'main', lambda b: b'')
        with tempfile.TemporaryDirectory() as tmp, patch.dict(sys.modules, {'zbic': None}):
            (Path(tmp) / 'main').write_bytes(nso())
            with self.assertRaisesRegex(nso_zbic.Error, 'pip install zbic'): nso_zbic.unpack(tmp)


if __name__ == '__main__': unittest.main()
