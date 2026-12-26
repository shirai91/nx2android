"""A text longer than a B reaches with little after it gets a second patch area behind the image (patch_nso.py TWO); no game code."""
from pathlib import Path
import struct
import unittest

REWRITER = Path(__file__).resolve().parents[1] / 'nxnative/dm/tools/patch_nso.py'
SRC = REWRITER.read_text(encoding='utf-8')
MB, REACH = 1 << 20, (1 << 27) - 4


def part(a, b, **scope):
    i = SRC.index(a); exec(compile(SRC[i:SRC.index(b, i)], str(REWRITER), 'exec'), scope); return scope


def layout(text, rest): return part('BACK_OFF = (', 'if BIG_TEXT:', NEAR_PATCH_OFF=(text + rest + 0xffff) & ~0xffff, HUGE_TEXT=text > 0x8000000 - 0x20000)


class TwoAreas(unittest.TestCase):
    def test_only_where_both_reach_the_split(self):
        s = layout(185 * MB, 48 * MB); self.assertTrue(s['TWO'])
        self.assertLessEqual(s['SPLIT'] + 16 * MB, REACH); self.assertLessEqual(s['BACK_OFF'] - s['SPLIT'], REACH)
        self.assertLess(s['BACK_OFF'] + 16 * MB - 111 * MB, 2 * REACH)
        self.assertFalse(layout(257 * MB, 60 * MB)['TWO'])   # islands (Minecraft)
        self.assertFalse(layout(100 * MB, 90 * MB)['TWO'])   # one area does it

    def test_a_stub_goes_to_the_area_that_reaches_its_site(self):
        for two in (True, False):
            s = part('patch_front, patch_back', 'def emit(', patch=bytearray(), PATCH_OFF=-16 * MB, BACK_OFF=233 * MB, SPLIT=111 * MB, TWO=two)
            s['use_area'](111 * MB); s['patch'].extend(struct.pack('<I', 1)); self.assertEqual(s['here'](), (233 if two else -16) * MB + 4)
            s['use_area'](111 * MB - 4); self.assertEqual(s['here'](), -16 * MB + (0 if two else 4)); self.assertEqual(len(s['patch_back']), 4 if two else 0)


if __name__ == '__main__': unittest.main()
