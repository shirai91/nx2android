"""Masked offset jump tables, decoded from synthetic AArch64 instructions without game files."""
import ast, re, struct, sys, unittest
from pathlib import Path

from capstone import Cs, CS_ARCH_ARM64, CS_MODE_ARM

TOOLS = Path(__file__).resolve().parents[1] / 'nxnative/dm/tools'
sys.path.insert(0, str(TOOLS))
from nso_asm import ADRP, ADDI, ADDR, BEQ, BR, NOP

ADDI_W = lambda d, n, imm12: 0x11000000 | ((imm12 & 0xFFF) << 10) | (n << 5) | d
MOV_W = lambda d, m: 0x2A0003E0 | (m << 16) | d
MVN_W = lambda d, m: 0x2A2003E0 | (m << 16) | d


class MaskOffsetTables(unittest.TestCase):
    def setUp(self):
        self.src = (TOOLS / 'patch_nso.py').read_text(encoding='utf-8')
        tree = ast.parse(self.src)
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

    def recognize(self, *, and_insn=0x9240095b, mvn_insn=MVN_W(18, 10), tst_insn=0x72000a5f, n=7,
                  add_insn=0x8b100252, after_and=(), between=(), truncate=False, bad_target=None, beq_inside=False):
        at, table = 0x1000, 0x2080
        prefix = [and_insn, *after_and, *([mvn_insn] if mvn_insn is not None else [NOP])]
        beq_pc = at + 4 * (len(prefix) + 1)
        # Body before BR has length len(prefix) + 2 (tst, beq) + 2 (adrp, addi) + len(between) + 2 (ldrsw, add)
        tail_pc = at + 4 * (len(prefix) + 2 + 2 + len(between) + 3)
        beq_target = tail_pc - 4 if beq_inside else tail_pc
        words = [
            *prefix,
            *([tst_insn, BEQ(beq_pc, beq_target)] if tst_insn is not None else [NOP, NOP]),
            ADRP(16, at + 4 * (len(prefix) + 2), table),
            ADDI(16, 16, table & 0xfff),
            *between,
            0xb8bb7a12,   # ldrsw x18, [x16, x27, lsl #2]
            add_insn,     # add x18, x18, x16 (or x16, x18)
            BR(18),
        ]
        dispatch = len(words) - 1
        words += [NOP] * (n + 2)
        ins = self.disassemble(words, at)
        # Allocate n + 1 words and put a zero sentinel at slot n (which would map to `table`, outside [fa, fb))
        # to prove entry n (the b.eq exit case) is never read.
        image = bytearray(table + 4 * (n + 1))
        offsets = [(tail_pc + 4 * i) - table for i in range(n)]
        if bad_target is not None:
            offsets[0] = bad_target - table
        struct.pack_into(f'<{n + 1}i', image, table, *offsets, 0)
        self.rewriter['IMG'] = image[:table + 4 * n - 4] if truncate else image
        return self.rewriter['jump_mask_offsets'](ins, dispatch), [table + x for x in offsets]

    def test_recognizes_masked_offset_table_of_n_equals_mask_entries(self):
        got, want = self.recognize()
        self.assertEqual(len(want), 7)
        self.assertEqual(got, want)

    def test_accepts_32bit_and_mvn_of_index_and_swapped_add(self):
        got, want = self.recognize(
            and_insn=0x12000d5b,   # and w27, w10, #0xf
            mvn_insn=MVN_W(18, 27),
            tst_insn=0x72000e5f,   # tst w18, #0xf
            n=15,
            add_insn=ADDR(18, 16, 18),   # add x18, x16, x18
        )
        self.assertEqual(len(want), 15)
        self.assertEqual(got, want)

    def test_rejects_non_power_of_two_minus_one_mask(self):
        self.assertIsNone(self.recognize(and_insn=0x927f055b, n=6)[0])   # and x27, x10, #6

    def test_rejects_missing_or_mismatched_tst_or_mvn_or_inside_beq(self):
        self.assertIsNone(self.recognize(tst_insn=None)[0])
        self.assertIsNone(self.recognize(tst_insn=0x72000e5f)[0])   # tst w18, #0xf vs and #7
        self.assertIsNone(self.recognize(mvn_insn=None)[0])
        self.assertIsNone(self.recognize(after_and=(MOV_W(10, 9),))[0])   # src w10 clobbered before mvn
        self.assertIsNone(self.recognize(beq_inside=True)[0])

    def test_rejects_64bit_and_32bit_clobbered_index_after_mask(self):
        self.assertIsNone(self.recognize(between=(ADDI(27, 27, 1),))[0])
        self.assertIsNone(self.recognize(between=(ADDI_W(27, 27, 1),))[0])
        self.assertIsNone(self.recognize(between=(MOV_W(27, 9),))[0])

    def test_rejects_truncated_table_and_out_of_function_or_unaligned_targets(self):
        self.assertIsNone(self.recognize(truncate=True)[0])
        self.assertIsNone(self.recognize(bad_target=0x0ffc)[0])   # before function start
        self.assertIsNone(self.recognize(bad_target=0x1100)[0])   # past function end (still aligned in text)
        self.assertIsNone(self.recognize(bad_target=0x1002)[0])   # unaligned inside function

    def test_fallback_runs_only_right_before_assert_tgt(self):
        head = self.src.index('if not (base and width):')
        tail = self.src.index("assert tgt, f'jump table {ins.address:x}'", head)
        block = self.src[head:tail]
        self.assertIn('tgt = jump_offsets(insl, j) or jump_adr_offsets(insl, j)\n', block)
        self.assertGreater(block.index('jump_mask_offsets(insl, j)'), block.index('tail_call_proven(insl, j)'))
        self.assertGreater(block.index('jump_mask_offsets(insl, j)'), block.index('far_base=True, back=32'))


if __name__ == '__main__':
    unittest.main()
