"""Code that has given its frame back may still read it (Super Mario Sunshine's voice resampler): the block of an x18 site there keeps its borrowed registers below those bytes.
The blocks of patch_nso.py's own functions run in a small interpreter that lists every store. No game files are needed."""
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tempfile
import unittest

from test_x18_window_exits import load, HAVE

SITE, SP, BLOCK, TP = 0x1000, 0x7200000000, 0x7100000000, 0x7000000000
RET, B_BACK, NOP = 0xD65F03C0, 0x17FFFFFD, 0xD503201F
ADD_SP = lambda n: 0x910003FF | n << 10
SUB_SP = lambda n: 0xD10003FF | n << 10


@unittest.skipUnless(HAVE, 'capstone is not installed')
class BelowSp(unittest.TestCase):
    def run_block(self, freed, site, words, x18):
        """Make the block of the site function for the instruction words at SITE and run it -> (address left to, registers, addresses stored to)"""
        ns = load(); ns['KEY_INDEX'].update(KTLS=1, KTLR=2, KGATE=3); ns['FREED'] = freed; md = ns['md']
        insl = [next(md.disasm(struct.pack('<I', w), SITE + 4 * i)) for i, w in enumerate(words)]
        r = site(ns, insl); pc = r[0] if isinstance(r, tuple) else r
        code = {i.address: i for i in md.disasm(bytes(ns['patch']), ns['PATCH_OFF'])}
        reg = {f'x{i}': 0x100 + i for i in range(31)}; reg['sp'] = SP; reg['xzr'] = 0; first = dict(reg); self.trace, self.patch = [], bytes(ns['patch'])
        mem = {TP + 16: BLOCK, **{ns['KEY_PAGE_OFF'] + 8 * k: 8 + 8 * k for k in range(4)}, BLOCK + 8: x18}; stores, flags = [], 0
        name = lambda s: {'fp': 'x29', 'lr': 'x30', 'wzr': 'xzr'}.get(s, 'x' + s[1:] if s[0] == 'w' and s[1:].isdigit() else s)
        val = lambda s: reg[name(s)] if name(s) in reg else int(s.lstrip('#'), 0)
        def addr(op):
            p = [x.strip() for x in op.strip('[]').split(',')]; return reg[name(p[0])] + (val(p[1]) if len(p) > 1 else 0)
        for _ in range(500):
            if pc not in code: break
            self.trace.append((pc - ns['PATCH_OFF'], reg['sp'], min([a for a in stores if abs(a - SP) < 1 << 20], default=reg['sp'])))
            i = code[pc]; m, ops = i.mnemonic, re.split(r',\s*(?![^\[]*\])', i.op_str); pc += 4
            if m == 'mrs': reg[ops[0]] = TP
            elif m in ('ldr', 'ldur', 'ldxr'): reg[name(ops[0])] = mem.get(addr(ops[1]), 0)
            elif m in ('str', 'stur', 'stxr'):
                a = addr(ops[-1]); mem[a] = val(ops[-2]); stores.append(a)
                if m == 'stxr': reg[name(ops[0])] = 0
            elif m == 'stp': a = addr(ops[2]); mem[a], mem[a + 8] = val(ops[0]), val(ops[1]); stores += [a, a + 8]
            elif m == 'ldp':
                a = addr(ops[2]); reg[ops[0]], reg[ops[1]] = (mem[x] if x < SP else mem.get(x, 0) for x in (a, a + 8))   # the guest's own stack reads 0
                if len(ops) > 3: reg['sp'] += val(ops[3])
            elif m in ('adrp', 'adr', 'mov', 'movz'): reg[name(ops[0])] = val(ops[1])
            elif m in ('add', 'sub'):
                v = val(ops[2])
                if len(ops) > 3: v <<= int(ops[3].split('#')[1], 0)
                reg[name(ops[0])] = val(ops[1]) + (v if m == 'add' else -v)
            elif m == 'cmp': flags = val(ops[0]) - val(ops[1])
            elif m == 'b.eq': pc = val(ops[0]) if flags == 0 else pc
            elif m in ('cbz', 'cbnz'): pc = val(ops[1]) if (val(ops[0]) == 0) == (m == 'cbz') else pc
            elif m == 'b': pc = val(ops[0])
            elif m == 'br': pc = reg[ops[0]]
            elif m != 'nop': self.fail(f'{m} {i.op_str}')
        else: self.fail('the block does not end')
        return pc, {k: v for k, v in reg.items() if v != first[k]}, stores

    # what: (the site function, the instruction words, the guest's x18, where the block goes, the registers it changes)
    CASES = {
        'plain': (lambda ns, s: ns['site_plain'](s[0]), [0x8B120020], 7, SITE + 4, {'x0': 0x108}),                                              # add x0, x1, x18
        'plain that gives stack back': (lambda ns, s: ns['site_plain'](s[0]), [0xA8C14BF3], 7, SITE + 4, {'sp': SP + 16, 'x19': 0}),            # ldp x19, x18, [sp], #16
        'cond taken': (lambda ns, s: ns['site_cond'](s[0]), [0xB4000212], 0, SITE + 0x40, {}),                                                 # cbz x18, #0x40
        'cond not taken': (lambda ns, s: ns['site_cond'](s[0]), [0xB4000212], 1, SITE + 4, {}),
        'adr': (lambda ns, s: ns['site_pcrel'](s[0]), [0x10000212], 1, SITE + 4, {}),                                                          # adr x18, #0x40
        'thread pointer': (lambda ns, s: ns['site_sysreg_read'](s[0], 'KTLS'), [0xD53BD040], 1, SITE + 4, {'x0': 0}),
        'thread pointer to x18': (lambda ns, s: ns['site_sysreg_read'](s[0], 'KTLS'), [0xD53BD052], 1, SITE + 4, {}),
        'thread pointer write': (lambda ns, s: ns['site_tpidr_write'](s[0]), [0xD51BD040], 1, SITE + 4, {}),
        'jump table': (lambda ns, s: ns['site_br'](s[0], 0x2000, 8), [0xD61F0240], 0x2000 + 4 * 5, 0x2000 + 4 * 5, {}),
        'offset table': (lambda ns, s: ns['site_br_tab'](s[0], [0x2000, 0x2010, 0x2040]), [0xD61F0240], 0x2040, 0x2040, {}),
        'exclusive window': (lambda ns, s: ns['site_window'](s), [0xC85F7C09, 0xC80A7C12, 0xB5FFFFCA], 7, SITE + 12, {'x9': 0, 'x10': 0}),       # ldxr x9,[x0]; stxr w10,x18,[x0]; cbnz x10
    }

    def test_no_store_into_the_freed_bytes(self):
        for name, (site, words, x18, to, want) in self.CASES.items():
            for freed in (0, 16, 160, 400, 800, 2048, 65536):
                with self.subTest(name, freed=freed):
                    pc, changed, stores = self.run_block(freed, site, words, x18)
                    self.assertEqual((pc, changed), (to, want))
                    on_stack = [a for a in stores if abs(a - SP) < 1 << 20]
                    self.assertTrue(on_stack); self.assertLessEqual(max(on_stack) + 8, SP - freed)

    @unittest.skipUnless(shutil.which('cc'), 'no C compiler')
    def test_a_stopped_thread_reports_a_sp_below_the_parked_registers(self):
        """hle_thread.c parked_below, at every instruction of every block: the garbage collector scans the stack from the sp it gives"""
        src = (Path(__file__).resolve().parents[1] / 'nxnative/dm/host/hle_thread.c').read_text(encoding='utf-8'); a = src.index('static int in_patch('); fn = src[a:src.index('\n}\n', src.index('parked_below(uint64_t', a)) + 3]
        rows, blob = [], b''
        for name, (site, words, x18, _, _) in self.CASES.items():
            for freed in (0, 16, 160, 800, 65536):
                self.run_block(freed, site, words, x18)
                # the registers are parked from the first store to the last load, which is before the block's last b; past the store's own sp change the lowest address stays the bound
                last = max(k for k, (o, _, _) in enumerate(self.trace) if (w := struct.unpack_from('<I', self.patch, o)[0]) & 0xFFC003E0 == 0xA94003E0 and w >> 21 & 1 or w & 0xFFE00FE0 == 0xF84003E0 and w >> 20 & 1)
                rows += [(name, freed, len(blob) + o, sp, low) for o, sp, low in self.trace[:last + 1]]; blob += self.patch
        with tempfile.TemporaryDirectory() as d:
            c = Path(d) / 't.c'
            c.write_text('#include <stdint.h>\n#include <stdio.h>\n#include <stdlib.h>\ntypedef struct { uint8_t *base; int64_t patch_off; uint64_t back_off, back_len; int is_arm32; } module_t;\nstatic module_t M;\n'
                         'static module_t *module_of(const void *p) { (void)p; return &M; }\n' + fn +
                         'int main(int c, char **v) { FILE *f = fopen(v[1], "rb"); static _Alignas(16) uint8_t b[1 << 24]; fread(b, 1, sizeof b, f); M.base = b; unsigned o; (void)c;\n'
                         'while (scanf("%u", &o) == 1) printf("%llu\\n", (unsigned long long)parked_below((uint64_t)(uintptr_t)(b + o))); }\n')
            (Path(d) / 'b').write_bytes(blob); subprocess.run(['cc', '-o', f'{d}/t', str(c)], check=True)
            out = subprocess.run([f'{d}/t', f'{d}/b'], input='\n'.join(str(r[2]) for r in rows), capture_output=True, text=True, check=True).stdout.split()
        self.assertEqual(len(out), len(rows))
        for (name, freed, o, sp, low), n in zip(rows, map(int, out)):
            with self.subTest(name, freed=freed, at=o): self.assertLessEqual(sp - n, low); self.assertLessEqual(n, freed + 160)

    def freed(self, words, *sites): return load()['freed_below'](words, set(sites))

    def test_the_loop_after_the_frame_is_given_back(self):
        # Super Mario Sunshine main+0x75328: add sp, sp, #0xa0; b into the loop; the loop holds the site and goes round to its head
        self.assertEqual(self.freed([NOP, ADD_SP(0xa0), 0x14000002, NOP, NOP, NOP, B_BACK, NOP], 0, 4, 5), {4: 0xa0, 5: 0xa0})

    def test_what_ends_it(self):
        for name, w in (('ret', RET), ('bl', 0x94000010), ('blr', 0xD63F0100), ('new frame', SUB_SP(0x20)), ('new frame by a push', 0xA9BF7BFD), ('sp from x29', 0x910003BF)):
            with self.subTest(name): self.assertEqual(self.freed([ADD_SP(0x20), NOP, w, NOP], 1, 3), {1: 0x20})

    def test_adds_up_and_takes_the_most(self):
        self.assertEqual(self.freed([ADD_SP(0x320), 0xF84107FC, NOP, RET], 2), {2: 0x330})        # add sp, sp, #0x320; ldr x28, [sp], #0x10 (the video library of the 3D All-Stars)
        self.assertEqual(self.freed([ADD_SP(0x20), 0x14000003, ADD_SP(0x40), NOP, NOP, RET], 4), {4: 0x40})
        self.assertEqual(self.freed([0xA8C17BFD, NOP, 0x6CC123E9, NOP], 1, 3), {1: 16, 3: 32})    # ldp x29, x30, [sp], #16; ldp d9, d8, [sp], #16

    def test_a_loop_over_a_give_back_ends(self):
        pop, back = 0xF84107E0, 0xB5FFFFE0   # ldr x0, [sp], #16; cbnz x0, back to it: counted once
        self.assertEqual(self.freed([pop, back, NOP, RET], 1, 2), {1: 0x10, 2: 0x10})
        self.assertEqual(self.freed([pop, pop, 0xB5FFFFC0, NOP, RET], 3), {3: 0x20})   # two in one loop: each once

    def test_nothing_elsewhere(self):
        self.assertEqual(self.freed([SUB_SP(0x20), NOP, 0x910083E0, NOP, 0x91008000, NOP], 1, 3, 5), {})


if __name__ == '__main__': unittest.main()
