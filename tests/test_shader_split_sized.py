"""One shader stage in a file of its own: u32 control length, control section, u32 code length, code area (GRANDIA HD Collection); synthetic files, no game assets."""
import importlib.util
import os
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch

TOOLS = Path(__file__).resolve().parents[1] / 'nxnative/dm/gfx/tools'


def stage(kind):
    """→ (control section, code area) of a vertex (1) or pixel (5) shader: the SPH's first word holds the stage in bits 10-13"""
    code = bytearray(0x100); struct.pack_into('<I', code, 0, 0x12345678); struct.pack_into('<I', code, 0x30, 0x60061 | kind << 10)
    ctl = bytearray(0x850); struct.pack_into('<I', ctl, 0, 0x98761234); struct.pack_into('<I', ctl, 0x20, len(ctl)); struct.pack_into('<I', ctl, 0x704, len(code))
    return bytes(ctl), bytes(code)


def packed(ctl, code): return struct.pack('<I', len(ctl)) + ctl + struct.pack('<I', len(code)) + code


class SizedSections(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        sys.path.insert(0, str(TOOLS))
        spec = importlib.util.spec_from_file_location('split_sized_test', TOOLS / 'shader_split.py')
        cls.split = importlib.util.module_from_spec(spec)
        with patch.dict(os.environ, {'DM_GAME': '0100B0C0086B0000'}): spec.loader.exec_module(cls.split)

    def test_both_stages_through_scan_blob(self):
        for kind, st in ((1, 'vs'), (5, 'ps')):
            ctl, code = stage(kind); out = []
            self.split.scan_blob(packed(ctl, code), 'romfs/x.ncso', out)
            self.assertEqual(out, [('romfs/x.ncso#SIZED', st, ctl, code)])

    def test_a_loose_file(self):
        ctl, code = stage(5)
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'x.bin'; path.write_bytes(packed(ctl, code))
            found = self.split.scan_file((str(path), 'shaders/x.bin'))[1]
        self.assertEqual(list(found.values()), [('/shaders/x.bin#SIZED', 'ps', ctl, code)])

    def test_other_layouts_are_left_alone(self):
        ctl, code = stage(5); good = packed(ctl, code)
        for bad in (good + b'\0' * 4, good[:-4], good[:0x770], good[:0x40], struct.pack('<I', len(ctl) + 4) + good[4:], b'\0' * len(good)):
            self.assertEqual(self.split.sized_sections(bad, 'x'), [])
        short = bytearray(ctl); struct.pack_into('<I', short, 0x704, len(code) - 0x10)
        self.assertEqual(self.split.sized_sections(packed(bytes(short), code), 'x'), [])


if __name__ == '__main__':
    unittest.main()
