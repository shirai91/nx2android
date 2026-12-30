"""Jumps longer than one B reaches go over islands in the text's alignment padding (patch_nso.py "Islands", Minecraft's 257 MB main)."""
import bisect, struct, sys, unittest
from pathlib import Path

REWRITER = Path(__file__).resolve().parents[1] / 'nxnative/dm/tools/patch_nso.py'
sys.path.insert(0, str(REWRITER.parent))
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
    scope = dict(struct=Struct, B=B, bisect=bisect, HUGE_TEXT=True, TWO=False, IMG=img, fdes=[], TEXT_END=0, DATA_BLOCKS=[])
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

    def test_jump_table_far_from_its_stub(self):
        # br x18 through a table more than 192 MB away: the distance goes through x17, which is restored; the landing pads still start at their fixed place
        import capstone, nso_asm
        source = REWRITER.read_text(encoding='utf-8'); code = source[source.index('def site_br('):source.index('def site_br_tab(')]
        md = capstone.Cs(capstone.CS_ARCH_ARM64, capstone.CS_MODE_ARM)
        for at, base in ((0, 240 * MB + 0x1234), (240 * MB + 0x1230, 0x1234), (0, 100 * MB), (0, 0xFF0)):
            out = []; scope = {k: getattr(nso_asm, k) for k in dir(nso_asm) if not k.startswith('_')}
            here = lambda: at + 4 * len(out)
            def tp(r): out.append(nso_asm.NOP)
            scope.update(here=here, emit=out.append, emit_tp=tp, emit_slot_addr=lambda *a: out.append(nso_asm.NOP), LDRX=lambda *a: nso_asm.NOP, B=lambda a, t: 0x14000000)
            exec(compile(code, str(REWRITER), 'exec'), scope); scope['site_br'](None, base, 2)
            pads = at + 4 * 24; reg = {16: base, 17: 7}; seen = False
            for i in md.disasm(struct.pack(f'<{len(out)}I', *out), at):
                if i.mnemonic == 'br': seen = i.address < pads; break
                n = [int(x.strip(' #[]'), 0) if '#' in x else x.strip(' []') for x in i.op_str.replace('lsl ', '').split(',')]
                if i.mnemonic == 'movz' or i.mnemonic == 'mov': reg[int(n[0][1:])] = n[1] << (n[2] if len(n) > 2 else 0)
                elif i.mnemonic == 'movk': reg[int(n[0][1:])] |= n[1] << n[2]
                elif i.mnemonic in ('add', 'sub') and n[0] == 'x16':
                    v = reg[17] if n[2] == 'x17' else n[2] << (n[3] if len(n) > 3 else 0); reg[16] += v if i.mnemonic == 'add' else -v
                elif i.mnemonic == 'ldur' and n[0] == 'x17': reg[17] = 7
            self.assertTrue(seen); self.assertEqual((reg[16], reg[17]), (pads, 7), (at, base))


if __name__ == '__main__':
    unittest.main()
