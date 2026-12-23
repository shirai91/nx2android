"""Jumps longer than one B reaches go over islands in the text's alignment padding (patch_nso.py "Islands", Minecraft's 257 MB main)."""
import bisect, struct, sys, unittest
from pathlib import Path

REWRITER = Path(__file__).resolve().parents[1] / 'nxnative/dm/tools/patch_nso.py'
sys.path.insert(0, str(REWRITER.parent))
import nso_asm
from nso_asm import B
MB = 1 << 20


class Image:
    """The words written into a text too big to allocate in a test"""
    def __init__(self): self.w = {}


def load(pads):
    source = REWRITER.read_text(encoding='utf-8')
    img = Image()
    class Struct:   # put_branch's struct, writing to the sparse image
        pack_into = staticmethod(lambda fmt, im, at, w: im.w.__setitem__(at, w))
        unpack_from = staticmethod(struct.unpack_from)
    scope = dict(struct=Struct, nso_asm=nso_asm, bisect=bisect, HUGE_TEXT=True, IMG=img, fdes=[], TEXT_END=0, DATA_BLOCKS=[])
    start, end = source.index('def padding_words():'), source.index('md_lite = Cs(')
    exec(compile(source[start:end], str(REWRITER), 'exec'), scope)
    scope['islands'] = scope['Islands'](sorted(pads))
    return scope, img


def target(word, at):
    d = word & 0x3FFFFFF
    return at + 4 * (d - (1 << 26) if d & (1 << 25) else d)


class RewriteIslands(unittest.TestCase):
    def follow(self, img, word, at):
        hops = 0
        while (t := target(word, at)) in img.w: word, at, hops = img.w[t], t, hops + 1
        return t, hops

    def test_short_jump_is_direct(self):
        s, img = load([64 * MB])
        self.assertEqual(s['B'](0, 100 * MB), B(0, 100 * MB)); self.assertFalse(img.w)

    def test_one_and_several_islands_both_ways(self):
        s, img = load(range(4 * MB, 256 * MB, 64 * 1024))
        for at, to, most in ((-8 * MB, 200 * MB, 1), (200 * MB, -8 * MB, 1), (-16 * MB, 257 * MB, 2), (257 * MB, -16 * MB, 2)):
            got, hops = self.follow(img, s['B'](at, to), at)
            self.assertEqual(got, to); self.assertTrue(1 <= hops <= most, (at, to, hops))

    def test_each_word_once(self):
        pads = [100 * MB + 4 * i for i in range(64)]; s, img = load(pads)
        for i in range(64): self.assertEqual(self.follow(img, s['B'](0, 200 * MB + 4 * i), 0), (200 * MB + 4 * i, 1))
        self.assertEqual(sorted(img.w), pads)
        with self.assertRaises(AssertionError): s['B'](0, 201 * MB)
        self.assertEqual(self.follow(img, s['B'](4, 200 * MB), 4), (200 * MB, 1))   # a known target shares its island

    def test_padding_words(self):
        s, _ = load([])
        img = bytearray(struct.pack('<24I', *[0xD65F03C0] * 24)); fde = 64
        # functions at 0 (12 bytes) and 16 (20 bytes) and 48: gaps of one zero word and of three words, one of which is code
        rows = [(0, 12), (16, 20), (48, 16)]; img[12:16] = bytes(4); img[36:48] = struct.pack('<3I', 0, 0xD503201F, 0xD65F03C0)
        table = []
        for k, (a, n) in enumerate(rows):
            f = fde + 16 * k; img += bytes(max(0, f + 16 - len(img))); struct.pack_into('<iI', img, f + 8, a - f - 8, n); table.append((a, f))
        s.update(IMG=img, fdes=table, TEXT_END=64, struct=struct)
        self.assertEqual(s['padding_words'](), [12])


if __name__ == '__main__':
    unittest.main()
