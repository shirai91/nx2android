"""Sakuna: Of Rice and Ruin's shaders through synthetic bytes: a TGP0 archive (.arc, one LZ4 block after its 0x70-byte entry table), the .nhshd stages in it (each
control section followed at once by its code area; every pixel stage paired with the file's vertex stage), scan_file on the archive, and raw_shaders' shader_inline
fallback for a control section in main whose code area follows it with no 16-byte alignment."""
import importlib.util
import os
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch

TOOLS = Path(__file__).resolve().parents[1] / 'nxnative/dm/gfx/tools'


@unittest.skipUnless(importlib.util.find_spec('lz4'), 'no lz4')
class Tgp0Shaders(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        sys.path.insert(0, str(TOOLS))
        spec = importlib.util.spec_from_file_location('split_tgp0_test', TOOLS / 'shader_split.py')
        cls.s = importlib.util.module_from_spec(spec)
        with patch.dict(os.environ, {'DM_GAME': '0100B1400E8FE000'}): spec.loader.exec_module(cls.s)

    def stage(self, sph_type, fill, ctl_len=0x880):
        """control section (length at +0x20, code length at +0x704) followed at once by its code area (0x12345678 header, SPH word 0 with the stage at bits 10..13)"""
        code = bytearray(0x100); code[:4] = self.s.GFX_MAGIC; struct.pack_into('<I', code, 0x30, sph_type << 10 | 1); code[0x80:] = bytes([fill]) * 0x80
        ctl = bytearray(ctl_len); ctl[:4] = self.s.CTL_MAGIC; struct.pack_into('<I', ctl, 0x20, len(ctl)); struct.pack_into('<I', ctl, 0x704, len(code))
        return bytes(ctl) + bytes(code)

    def nhshd(self):
        return self.stage(1, 0xa1) + self.stage(5, 0xb2) + self.stage(5, 0xb3)   # one vertex stage, two pixel variations

    def tgp0(self, members):
        import lz4.block
        tab, blob = b'', b''
        for name, data in members:
            tab += name.encode().ljust(0x60, b'\0') + struct.pack('<IIII', len(blob), len(data), 0, 0); blob += data
        return b'TGP0' + struct.pack('<HHII', 3, 2, len(members), len(blob)) + tab + lz4.block.compress(blob, store_size=False)

    def test_members_only_the_nhshd(self):
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp, 'a.arc'); p.write_bytes(self.tgp0([('shader\\a.nhshd', b'abc'), ('model\\b.bin', b'xyz'), ('shader\\c.NHSHD', b'def')]))
            self.assertEqual(list(self.s.tgp0_members(str(p))), [('shader\\a.nhshd', b'abc'), ('shader\\c.NHSHD', b'def')])
            p.write_bytes(self.tgp0([('model\\b.bin', b'xyz')]))
            self.assertEqual(list(self.s.tgp0_members(str(p))), [])

    def test_every_pixel_stage_pairs_with_the_vertex_stage(self):
        found = self.s.nhshd_shaders(self.nhshd(), '/x.arc/a.nhshd')
        self.assertEqual([st for _, st, _, _ in found], ['vs', 'ps', 'vs', 'ps'])
        vs = self.stage(1, 0xa1)
        for i in (0, 2):
            self.assertEqual(found[i][0], found[i + 1][0])   # the same '#var' label: var_pairs pairs them
            self.assertEqual(found[i][2] + found[i][3], vs)
        self.assertEqual(len(self.s.var_pairs(found)), 2)

    def test_scan_file_reads_the_archive(self):
        with tempfile.TemporaryDirectory() as tmp:
            p = os.path.join(tmp, 'sh.arc'); Path(p).write_bytes(self.tgp0([('shader\\a.nhshd', self.nhshd()), ('model\\b.bin', b'xyz')]))
            rel, uniq, pairs, _ = self.s.scan_file((p, 'dataSwitch/sh.arc'))
        self.assertEqual(sorted(v[1] for v in uniq.values()), ['ps', 'ps', 'vs'])
        self.assertEqual(len(pairs), 2)

    def test_inline_code_area_in_main(self):
        main = bytes(0x40) + self.stage(5, 0xc4, ctl_len=0x884)   # control length not a multiple of 16: the code area is not 16-aligned
        with patch.object(self.s, 'INLINE', True):
            got = self.s.raw_shaders(main, 'main')
        self.assertEqual([(w, st) for w, st, _, _ in got], [('main#RAW@0x40', 'ps')])
        with patch.object(self.s, 'INLINE', False):
            self.assertEqual(self.s.raw_shaders(main, 'main'), [])


if __name__ == '__main__':
    unittest.main()
