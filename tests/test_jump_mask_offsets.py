"""Masked offset jump tables, decoded from synthetic AArch64 instructions without game files."""
import ast, re, struct, sys, unittest
from pathlib import Path

from capstone import Cs, CS_ARCH_ARM64, CS_MODE_ARM

TOOLS = Path(__file__).resolve().parents[1] / 'nxnative/dm/tools'
sys.path.insert(0, str(TOOLS))
from nso_asm import ADRP, ADDI, ADDR, BEQ, BR, NOP


class MaskOffsetTables(unittest.TestCase):
    def setUp(self):
        tree = ast.parse((TOOLS / 'patch_nso.py').read_text(encoding='utf-8'))
        names = {'num', 'table_base', 'jump_mask_offsets'}
        ns = {'re': re, 'struct': struct}
        exec(compile(ast.Module(body=[n for n in tree.body if isinstance(n, ast.FunctionDef) and n.name in names], type_ignores=[]), str(TOOLS / 'patch_nso.py'), 'exec'), ns)
        self.rewriter = ns

    def disassemble(self, words, at):
        md = Cs(CS_ARCH_ARM64, CS_MODE_ARM)
        md.detail = True
        ins = list(md.disasm(struct.pack('<' + 'I' * len(words), *words), at))
        self.assertEqual(len(ins), len(words))
        return ins

    def recognize(self, *, and_insn=0x9240095b, tst_insn=0x72000a5f, n=8, add_insn=0x8b100252,
                  between=(), truncate=False, bad_target=None, text_end=0x4000):
        at, table = 0x1000, 0x2080
        words = [
            and_insn,                                   # and x27, x10, #mask
            0x2a2a03f2,                                 # mvn w18, w10
            *([tst_insn, BEQ(at + 8, at + 32)] if tst_insn is not None else [NOP, NOP]),
            ADRP(16, at + 16, table),
            ADDI(16, 16, table & 0xfff),
            *between,
            0xb8bb7a12,                                 # ldrsw x18, [x16, x27, lsl #2]
            add_insn,                                   # add x18, x18, x16 (or x16, x18)
            BR(18),
        ]
        dispatch = len(words) - 1
        words += [NOP] * 4
        ins = self.disassemble(words, at)
        image = bytearray(table + 4 * n)
        offsets = [-((i + 1) * 4) for i in range(n)]
        if bad_target is not None:
            offsets[0] = bad_target - table
        struct.pack_into(f'<{n}i', image, table, *offsets)
        self.rewriter['IMG'] = image[:-4] if truncate else image
        self.rewriter['TEXT_END'] = text_end
        return self.rewriter['jump_mask_offsets'](ins, dispatch), [table + x for x in offsets]

    def test_recognizes_masked_offset_table(self):
        got, want = self.recognize()
        self.assertEqual(got, want)

    def test_accepts_swapped_add_operands_and_16_entries(self):
        got, want = self.recognize(
            and_insn=0x92400d5b,   # and x27, x10, #0xf
            tst_insn=0x72000e5f,   # tst w18, #0xf
            n=16,
            add_insn=ADDR(18, 16, 18),   # add x18, x16, x18
        )
        self.assertEqual(got, want)

    def test_rejects_non_power_of_two_minus_one_mask(self):
        self.assertIsNone(self.recognize(and_insn=0x927f055b, n=7)[0])   # and x27, x10, #6

    def test_rejects_missing_or_mismatched_tst_bounds_check(self):
        self.assertIsNone(self.recognize(tst_insn=None)[0])
        self.assertIsNone(self.recognize(tst_insn=0x72000e5f)[0])   # tst w18, #0xf vs and #7

    def test_rejects_clobbered_index_after_mask(self):
        self.assertIsNone(self.recognize(between=(ADDI(27, 27, 1),))[0])

    def test_rejects_truncated_table_and_bad_targets(self):
        self.assertIsNone(self.recognize(truncate=True)[0])
        self.assertIsNone(self.recognize(bad_target=0x4004)[0])   # past TEXT_END
        self.assertIsNone(self.recognize(bad_target=0x1002)[0])   # unaligned


if __name__ == '__main__':
    unittest.main()
