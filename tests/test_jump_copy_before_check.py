"""check_before_copy, from synthetic AArch64 instructions without game files: an index copied from the checked register before the bounds check, with an out-of-line block in between
that writes the checked register and leaves the dispatch (Unreal Engine 4's switch, Refunct main+0x193de0c)."""
import ast, re, struct, sys, unittest
from pathlib import Path

from capstone import Cs, CS_ARCH_ARM64, CS_MODE_ARM

TOOLS = Path(__file__).resolve().parents[1] / 'nxnative/dm/tools'
sys.path.insert(0, str(TOOLS))
from nso_asm import NOP, B


class CopyBeforeCheck(unittest.TestCase):
    def setUp(self):
        tree = ast.parse((TOOLS / 'patch_nso.py').read_text(encoding='utf-8'))
        names = {'check_before_copy'}
        ns = {'re': re}
        exec(compile(ast.Module(body=[n for n in tree.body if isinstance(n, ast.FunctionDef) and n.name in names], type_ignores=[]), str(TOOLS / 'patch_nso.py'), 'exec'), ns)
        self.check = ns['check_before_copy']

    def recognize(self, escape, between=(0x91012252,), sched=()):   # the block's write to x18; sched: between the cmp and its b.hi
        at = 0x1000
        words = [NOP] * 32   # the mov is outside the 16-instruction window the caller passes
        words += [0x2a1203e0, B(0x1084, escape)]            # mov w0, w18; b escape
        words += list(between) + [B(0x108c, escape)]        # the out-of-line block: writes x18, leaves
        words += [0x7100125f, *sched, 0x54ffffa8,            # cmp w18, #4; b.hi back
                  0xb8a07972, 0x8b0b0252, 0xd61f0240]       # ldrsw x18,[x11,x0,lsl #2]; add x18,x18,x11; br x18
        words += [NOP] * 16
        md = Cs(CS_ARCH_ARM64, CS_MODE_ARM); md.detail = True
        ins = list(md.disasm(struct.pack('<' + 'I' * len(words), *words), at))
        self.assertEqual(len(ins), len(words))
        br = next(i for i, x in enumerate(ins) if x.mnemonic == 'br')
        return self.check(ins, ins[max(0, br - 16):br], ins[br - 2], {'w0'})   # the load is two before the br

    def test_a_block_that_leaves_the_dispatch_is_skipped(self):
        self.assertIsNotNone(self.recognize(0x1200))

    def test_a_branch_to_the_check_load_or_dispatch_tail_is_not_skipped(self):
        for escape in (0x1088, 0x1090, 0x1098, 0x109c, 0x10a0):   # into itself (a loop), the cmp, the load, and the add or the br: the last two would dispatch on the block's x18
            with self.subTest(escape=hex(escape)):
                self.assertIsNone(self.recognize(escape))

    def test_a_conditional_branch_between_rejects(self):
        self.assertIsNone(self.recognize(0x1200, between=(0x91012252, 0x54000020)))   # b.eq 0x108c

    def test_a_store_between_the_cmp_and_its_branch(self):   # Atelier Escha & Logy DX main+0x18f114: cmp w3,#7; str w3,[x18,x11]; b.hi
        self.assertIsNotNone(self.recognize(0x1200, sched=(0xb82b6a43,)))   # str w3, [x18, x11]

    def test_a_write_between_the_cmp_and_its_branch_rejects(self):
        for word in (0x52800112, 0x6b01001f, 0xb8404d12, 0xb8004d12):   # mov w18,#8; cmp w0,w1; ldr w18,[x8,#4]!; str w18,[x8,#4]! (writes its base)
            with self.subTest(word=hex(word)):
                self.assertIsNone(self.recognize(0x1200, sched=(word,)))


if __name__ == '__main__':
    unittest.main()