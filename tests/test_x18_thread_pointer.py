"""mrs x18, tpidr_el0 / tpidrro_el0 and msr tpidr_el0, x18: the guest's x18 is the K18 thread slot, so these go slot to slot and the machine's x18 is never written.
The rewrite blocks are made by patch_nso.py's own functions and run in a small interpreter over a model of a thread's slot block. No game files are needed."""
import ast
from pathlib import Path
import re
import struct
import sys
import unittest

from capstone import Cs, CS_ARCH_ARM64, CS_MODE_ARM

TOOLS = Path(__file__).resolve().parents[1] / 'nxnative/dm/tools'
sys.path.insert(0, str(TOOLS))
import nso_asm

NAMES = ('emit', 'here', 'emit_tp', 'emit_key_addr', 'emit_slot_addr', 'pick', 'site_slot_copy', 'site_sysreg_read', 'site_tpidr_write', 'below', 'emit_below')
PATCH_OFF, KEY_PAGE_OFF, SITE = 0x5130000, 0x5140000, 0x3e333c8
TP, BLOCK, SP = 0x7000000000, 0x7100000000, 0x7200000000          # bionic's thread pointer, the guest thread's slot block (TLS_SLOT_APP), the stack pointer
KEY_INDEX = {k: i for i, k in enumerate(('K18', 'KTLS', 'KTLR', 'KGATE'))}
KEY_OFF = {'K18': 8, 'KTLS': 16, 'KTLR': 24, 'KGATE': 32}      # what the loader writes in the key page: each slot's offset in the block
md = Cs(CS_ARCH_ARM64, CS_MODE_ARM); md.detail = True


def build(word, target):
    """The rewrite block for the instruction word at SITE → its words"""
    scope = {k: getattr(nso_asm, k) for k in dir(nso_asm) if k.isupper()}
    scope.update(struct=struct, patch=bytearray(), fix=[], PATCH_OFF=PATCH_OFF, KEY_PAGE_OFF=KEY_PAGE_OFF, KEY_INDEX=KEY_INDEX, TARGET=target, FREED=0)
    tree = ast.parse((TOOLS / 'patch_nso.py').read_text())
    exec(compile(ast.Module(body=[n for n in tree.body if isinstance(n, ast.FunctionDef) and n.name in NAMES], type_ignores=[]), 'patch_nso.py', 'exec'), scope)
    (ins,) = md.disasm(struct.pack('<I', word), SITE)
    if word & 0xFFFFFFE0 == 0xD51BD040: scope['site_tpidr_write'](ins)
    else: scope['site_sysreg_read'](ins, 'KTLS' if word & 0xFFFFFFE0 == 0xD53BD040 else 'KTLR')
    return [w for (w,) in struct.iter_unpack('<I', bytes(scope['patch']))]


def run(words, target, slots, x18=0x5c5c5c5c):
    """Run a block → (registers, memory, the address it branches back to). slots: the thread's guest values by slot name"""
    reg = {f'x{i}': 0x1000 + i for i in range(31)}; reg['x18'] = x18; reg['sp'] = SP
    mem = {KEY_PAGE_OFF + 8 * KEY_INDEX[k]: (KEY_OFF[k] if target == 'android' else 8 * (100 + KEY_INDEX[k])) for k in KEY_INDEX}
    base = BLOCK if target == 'android' else TP
    if target == 'android': mem[TP + 16] = BLOCK
    key = {k: mem[KEY_PAGE_OFF + 8 * KEY_INDEX[k]] for k in KEY_INDEX}
    for k, v in slots.items(): mem[base + key[k]] = v
    val = lambda s: int(s.lstrip('#'), 0)
    def addr(op):
        m = re.fullmatch(r'\[(\w+)(?:, #(-?\w+))?\]', op); return reg[m.group(1)] + (int(m.group(2), 0) if m.group(2) else 0)
    pc = PATCH_OFF
    for w in words:
        (i,) = md.disasm(struct.pack('<I', w), pc); m, ops = i.mnemonic, [o.strip() for o in re.split(r',\s*(?![^\[]*\])', i.op_str)]
        if m == 'mrs': reg[ops[0]] = TP if ops[1] in ('tpidr_el0', 'tpidrro_el0') else 1 / 0
        elif m in ('ldr', 'ldur'): reg[ops[0]] = mem[addr(ops[1])]
        elif m in ('str', 'stur'): mem[addr(ops[1])] = reg[ops[0]]
        elif m == 'stp': a = addr(ops[2]); mem[a], mem[a + 8] = reg[ops[0]], reg[ops[1]]
        elif m == 'ldp': a = addr(ops[2]); reg[ops[0]], reg[ops[1]] = mem[a], mem[a + 8]
        elif m == 'adrp': reg[ops[0]] = val(ops[1])
        elif m == 'add': reg[ops[0]] = reg[ops[1]] + (reg[ops[2]] if ops[2] in reg else val(ops[2]))
        elif m == 'b': return reg, {k: mem.get(base + key[k]) for k in KEY_INDEX}, val(ops[0])
        else: raise AssertionError(f'{m} {i.op_str}')
        pc += 4
    raise AssertionError('the block does not branch back')


MRS_TPIDR, MRS_TPIDRRO, MSR_TPIDR = 0xD53BD040, 0xD53BD060, 0xD51BD040
SLOTS = {'K18': 0x13, 'KTLS': 0x7020b7e420, 'KTLR': 0x7020b7e000, 'KGATE': 0x77}


class X18ThreadPointer(unittest.TestCase):
    def check(self, word, target, want):
        reg, slots, back = run(build(word, target), target, dict(SLOTS))
        self.assertEqual(back, SITE + 4)
        self.assertEqual(slots, {**SLOTS, **want})
        self.assertEqual({k: v for k, v in reg.items() if k != 'x18'}, {**{f'x{i}': 0x1000 + i for i in range(31) if i != 18}, 'sp': SP})   # every borrowed register is given back
        self.assertEqual(reg['x18'], 0x5c5c5c5c)   # the machine's x18 (bionic's shadow call stack pointer on Android) is not the guest's

    def test_read_into_x18_fills_the_slot(self):
        for target in ('android', 'apple'):
            with self.subTest(target=target):
                self.check(MRS_TPIDR | 18, target, {'K18': SLOTS['KTLS']})
                self.check(MRS_TPIDRRO | 18, target, {'K18': SLOTS['KTLR']})

    def test_write_from_x18_takes_the_slot(self):
        for target in ('android', 'apple'):
            with self.subTest(target=target): self.check(MSR_TPIDR | 18, target, {'KTLS': SLOTS['K18']})

    def test_other_registers_as_before(self):
        for target in ('android', 'apple'):
            for n in (0, 8, 16, 17):
                with self.subTest(target=target, n=n):
                    reg, slots, back = run(build(MRS_TPIDR | n, target), target, dict(SLOTS))
                    self.assertEqual((reg[f'x{n}'], slots, back), (SLOTS['KTLS'], SLOTS, SITE + 4))
                    reg, slots, back = run(build(MSR_TPIDR | n, target), target, dict(SLOTS))
                    self.assertEqual((slots, back), ({**SLOTS, 'KTLS': 0x1000 + n}, SITE + 4))


if __name__ == '__main__':
    unittest.main()
