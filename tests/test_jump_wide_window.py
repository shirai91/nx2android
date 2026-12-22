"""jump_offsets' wide search (back=32), from synthetic AArch64 instructions without game files: the offset-table form with constant moves between the load and the add,
as in Mega Man 11 main+0x5e0410, where the cmp is 23 instructions before the br."""
import ast, re, struct, sys, unittest
from pathlib import Path

from capstone import Cs, CS_ARCH_ARM64, CS_MODE_ARM

TOOLS = Path(__file__).resolve().parents[1] / 'nxnative/dm/tools'
sys.path.insert(0, str(TOOLS))
from nso_asm import ADRP, ADDI, NOP


def movz(rd, imm): return 0x52800000 | imm << 5 | rd   # mov wRd, #imm


class WideJumpWindow(unittest.TestCase):
    def setUp(self):
        tree = ast.parse((TOOLS / 'patch_nso.py').read_text(encoding='utf-8'))
        ns = {'re': re, 'struct': struct}
        exec(compile(ast.Module(body=[n for n in tree.body if isinstance(n, ast.FunctionDef)], type_ignores=[]), str(TOOLS / 'patch_nso.py'), 'exec'), ns)
        self.ns = ns

    def recognize(self, between, back):
        at, table = 0x1000, 0x2080
        words = [ADRP(0, at, table), ADDI(0, 0, table & 0xfff),
                 0x7100125f, 0x54000c08,               # cmp w18, #4; b.hi (out of the form)
                 0xb8b27812]                           # ldrsw x18, [x0, x18, lsl #2]
        words += list(between)
        words += [0x8b000252, 0xd61f0240]              # add x18, x18, x0; br x18
        br = len(words) - 1
        words += [NOP] * 16
        md = Cs(CS_ARCH_ARM64, CS_MODE_ARM); md.detail = True
        ins = list(md.disasm(struct.pack('<' + 'I' * len(words), *words), at))
        self.assertEqual(len(ins), len(words))
        image = bytearray(table) + struct.pack('<5i', 16, 20, 24, 28, 32)
        self.ns['IMG'] = image
        return self.ns['jump_offsets'](ins, br, back=back)

    def test_spread_form_needs_the_wide_window(self):
        moves = [movz(1 + i % 16, i) for i in range(18)]   # 18 constant moves into w1..w16, none into x0 or x18
        self.assertIsNone(self.recognize(moves, 16))
        self.assertEqual(self.recognize(moves, 32), [0x2080 + x for x in (16, 20, 24, 28, 32)])

    def test_a_write_to_the_base_or_entry_rejects(self):
        for bad in (movz(0, 1), movz(18, 1)):          # mov w0 (the table base) or w18 (the loaded entry) between the load and the add
            with self.subTest(bad=hex(bad)):
                moves = [movz(1 + i % 16, i) for i in range(17)] + [bad]
                self.assertIsNone(self.recognize(moves, 32))

    def test_a_branch_inside_rejects(self):
        moves = [movz(1 + i % 16, i) for i in range(17)] + [0x54000020]   # b.eq
        self.assertIsNone(self.recognize(moves, 32))


if __name__ == '__main__':
    unittest.main()
