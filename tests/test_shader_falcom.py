"""Nihon Falcom's packs (Ys VIII's data.dat) through synthetic pack bytes: the member table, the GLSLC outputs among the members, and the packs left to the whole-file readers."""
import importlib.util
import os
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch

TOOLS = Path(__file__).resolve().parents[1] / 'nxnative/dm/gfx/tools'


def pack(members):
    """'FAFULLFS': header, the members' data, the member table, the name block"""
    data, rows, names = b'', [], b''
    for name, d in members:
        rows.append((len(names), len(d), 0x40 + len(data))); names += name.encode() + b'\0'; data += d
    table = 0x40 + len(data); names_at = table + 0x30 * len(rows)
    head = b'FAFULLFS' + struct.pack('<4Q', len(rows), names_at, len(names), table)
    return head.ljust(0x40, b'\0') + data + b''.join(struct.pack('<6Q', 0x1122, nm, 0, ln, off, 0) for nm, ln, off in rows) + names


@unittest.skipUnless(importlib.util.find_spec('lz4'), 'no lz4')
class FalcomPacks(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        sys.path.insert(0, str(TOOLS))
        spec = importlib.util.spec_from_file_location('split_falcom_test', TOOLS / 'shader_split.py')
        cls.s = importlib.util.module_from_spec(spec)
        with patch.dict(os.environ, {'DM_GAME': '0100000000010000'}): spec.loader.exec_module(cls.s)

    def glslc(self, sph_type, fill):
        """A GLSLC output of one stage: a header with the output's length at +0x44, the 0x880-byte control section, then the code area"""
        code = bytearray(0x100); code[:4] = self.s.GFX_MAGIC; struct.pack_into('<I', code, 0x30, sph_type << 10 | 1); code[0x80:] = bytes([fill]) * 0x80
        ctl = bytearray(0x880); ctl[:4] = self.s.CTL_MAGIC; struct.pack_into('<I', ctl, 0x20, len(ctl)); struct.pack_into('<I', ctl, 0x704, len(code))
        head = bytearray(0x200); head[:4] = b'\x91\x68\x86\x19'; struct.pack_into('<I', head, 0x44, len(head) + len(ctl) + len(code))
        return bytes(head + ctl + code)

    def scan(self, d):
        with tempfile.TemporaryDirectory() as t:
            p = os.path.join(t, 'data.dat'); Path(p).write_bytes(d)
            return self.s.falcom_members(p), self.s.scan_file((p, 'data.dat'))

    def test_glslc_members_are_read_by_the_table(self):
        vs, ps = self.glslc(1, 0xa1), self.glslc(5, 0xb2)
        members, (rel, keys, _, _) = self.scan(pack([('text/a.csv', b'// hello'), ('nxshader/a_vv.nvn', vs), ('empty.txt', b''), ('nxshader/a_p.nvn', ps)]))
        self.assertEqual([(nm, n) for nm, _, n in members], [('nxshader/a_vv.nvn', len(vs)), ('nxshader/a_p.nvn', len(ps))])
        self.assertEqual(rel, 'data.dat')
        self.assertEqual(sorted((w, st) for w, st, _, _ in keys.values()), [('/data.dat/nxshader/a_p.nvn#GLSLC@0x0', 'ps'), ('/data.dat/nxshader/a_vv.nvn#GLSLC@0x0', 'vs')])

    def test_other_packs_stay_with_the_whole_file_readers(self):
        members, (_, keys, _, _) = self.scan(pack([('a.txt', b'no shaders here')]))
        self.assertIsNone(members); self.assertEqual(keys, {})

    def test_a_table_past_the_end_is_refused(self):
        d = pack([('nxshader/a_vv.nvn', self.glslc(1, 0xa1))])
        for at, value in ((8, 1 << 40), (0x10, len(d)), (0x20, len(d))):
            bad = bytearray(d); struct.pack_into('<Q', bad, at, value)
            with self.subTest(at=at): self.assertIsNone(self.scan(bytes(bad))[0])


if __name__ == '__main__': unittest.main()
