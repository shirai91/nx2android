"""Volition packfiles (Saints Row: The Third's shaders.vpp_nx64) through synthetic pack bytes: the member table, the sync-flushed zlib members and the stages of an effect."""
import importlib.util
import os
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch
import zlib

TOOLS = Path(__file__).resolve().parents[1] / 'nxnative/dm/gfx/tools'


def up(d): return d + bytes(-len(d) % 0x800)


def pack(members, packed=True, flags=None):
    names, rows, data, off = b'', b'', b'', 0
    for name, d in members:
        z = zlib.compressobj(); c = z.compress(d) + z.flush(zlib.Z_SYNC_FLUSH) if packed else d
        rows += struct.pack('<8I', len(names), 0, 0, off, len(d), len(c) if packed else 0xffffffff, 0, 0)
        names += name.encode() + b'\0'; data += up(c); off += len(up(d))
    head = bytearray(0x800); head[:8] = b'\xce\x0a\x89\x51\6\0\0\0'
    struct.pack_into('<I', head, 0x14c, (0x4801 if packed else 0) if flags is None else flags); struct.pack_into('<4I', head, 0x154, len(members), 0, len(rows), len(names))
    return bytes(head) + up(rows) + up(names) + data


@unittest.skipUnless(importlib.util.find_spec('lz4'), 'no lz4')
class VolitionPackfiles(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        sys.path.insert(0, str(TOOLS))
        spec = importlib.util.spec_from_file_location('split_vpp_test', TOOLS / 'shader_split.py')
        cls.s = importlib.util.module_from_spec(spec)
        with patch.dict(os.environ, {'DM_GAME': '0100000000010000'}): spec.loader.exec_module(cls.s)

    def stage(self, sph_type, fill):
        """The stage header (its two lengths 0x4c bytes before the code), then the code area and the 0x850-byte control section"""
        code = bytearray(0x100); code[:4] = self.s.GFX_MAGIC; struct.pack_into('<I', code, 0x30, sph_type << 10 | 1); code[0x48] = 0xff; code[0x80:] = bytes([fill]) * 0x80
        ctl = bytearray(0x850); ctl[:4] = self.s.CTL_MAGIC; struct.pack_into('<I', ctl, 0x20, len(ctl)); struct.pack_into('<I', ctl, 0x704, len(code))
        return bytes(0x14) + struct.pack('<2I', len(code), len(ctl)) + bytes(0x44) + bytes(code + ctl) + b'\xcd' * 0x10

    def scan(self, d):
        with tempfile.TemporaryDirectory() as t:
            p = os.path.join(t, 'shaders.vpp_nx64'); Path(p).write_bytes(d)
            return self.s.scan_file((p, 'shaders.vpp_nx64'))

    def test_effects_are_read_packed_and_stored(self):
        fx = bytes(0x100) + self.stage(1, 0xa1) + self.stage(5, 0xb2)
        for packed in (True, False):
            with self.subTest(packed=packed):
                _, keys, pairs, _ = self.scan(pack([('a.txt', b'x' * 0x900), ('b.fxo_nx64', fx), ('c.fxo_nx64', bytes(0x40) + self.stage(5, 0xc3))], packed))
                self.assertEqual(sorted((w, st, len(ctl), len(code)) for w, st, ctl, code in keys.values()),
                                 [('/shaders.vpp_nx64/b.fxo_nx64#FXO@0x160', 'vs', 0x850, 0x100), ('/shaders.vpp_nx64/b.fxo_nx64#FXO@0xb20', 'ps', 0x850, 0x100), ('/shaders.vpp_nx64/c.fxo_nx64#FXO@0xa0', 'ps', 0x850, 0x100)])
                self.assertEqual(pairs, set()); self.assertEqual(len(self.s.separable_pairs(keys)[0]), 1)

    def test_a_pack_with_no_effects_is_not_read(self):
        self.assertEqual(self.scan(pack([('a.str2_nx64', self.stage(1, 1))], flags=0x4803))[1], {})

    def test_what_does_not_fit_is_refused(self):
        fx = self.stage(1, 0xa1); d = bytearray(pack([('b.fxo_nx64', fx)])); struct.pack_into('<I', d, 0x810, len(fx) + 1)
        for bad in (bytes(d), pack([('b.fxo_nx64', fx)], flags=0x4803), pack([('b.fxo_nx64', fx.replace(struct.pack('<2I', 0x100, 0x850), bytes(8)))])):
            with self.assertRaises(SystemExit): self.scan(bad)


if __name__ == '__main__': unittest.main()
