"""The Thumb half of the mixed-mode program executed by t_arm32_xlate.c."""
from pathlib import Path
import os
import shutil
import struct
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'nxnative/dm/tools'))
import arm32_thumb as thumb


needs_clang = unittest.skipUnless(shutil.which(os.environ.get('NX2A_CLANG') or 'clang'), 'needs clang (NX2A_CLANG)')   # thumb.records assembles with it


class Thumb(unittest.TestCase):
    @needs_clang
    def test_interworking(self):
        text = struct.pack('<9I', 0xe1a0400e, 0xfa000001, 0xe12fff14, 0,
                           0x3001b510, 0xe802f000, 0xbd103004, 0xe2800002, 0xe12fff1e)
        self.assertEqual(list(struct.iter_unpack('<4I', thumb.records(thumb.decode(text)))), [
            (16, 0, 0, 0xe92d4010), (18, 0, 0, 0xe2900001), (20, 2, 4, 28),
            (24, 0, 0, 0xe2900004), (26, 0, 0, 0xe8bd8010),
        ])

    @needs_clang
    def test_conditional_call_and_mov_pc(self):
        seen = {16: (2, 'it', 'eq'), 18: (2, 'blxeq', 'r5'), 20: (2, 'mov', 'pc, r6'), 22: (4, 'ldrd', 'r2, r3, [r1, #8]')}
        got = list(struct.iter_unpack('<4I', thumb.records(seen)))
        self.assertEqual(got, [(16, 0, 0, 0xe320f000), (18, 7, 0, 0), (18, 3, 2, 5), (20, 8, 0, 6), (22, 0, 0, 0xe1c120d8)])

    def test_other_writes_to_pc_are_refused(self):
        with self.assertRaisesRegex(ValueError, 'write to PC'): thumb.lower(2, 'add', 'pc, r1')

    def test_literal_is_not_a_thumb_entry(self):
        self.assertEqual(thumb.decode(struct.pack('<3I', 0xfa000000, 0, 0xe12fff1e)), {})
