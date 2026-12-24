"""Translate short synthetic Maxwell shaders and check what PRMT, ATOM.CAS and a negative displacement of a global memory access become in SPIR-V."""
import json, shutil, struct, subprocess, tempfile, unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RZ, EXIT = 255, 0xe30000000007000f
A, B = 0x33221180, 0x776655c4   # PRMT's bytes 0-3 and 4-7; bytes 0 and 4 have their sign set


def op(bits): return int(bits.ljust(64, '0'), 2) | 7 << 16   # an opcode's leading bits, predicate PT
def mov(rd, value): return op('000000010000') | rd | 15 << 12 | value << 20
def cbuf(rd, byte): return op('0100110010011') | rd | byte // 4 << 20 | 15 << 39   # MOV Rd, c[0][byte]
def prmt(mode): return op('010110111100') | 0 | 1 << 8 | 2 << 20 | 3 << 39 | mode << 48   # PRMT R0, R1, R2, R3: R2 selects
def cas(rb=4, wide=0): return op('111011101111') | 0 | 2 << 8 | rb << 20 | 1 << 48 | wide << 49   # ATOM.CAS.E R0, [R2], Rb, Rb+1
def ldg(rd, ra, offset): return op('1110111011010') | rd | ra << 8 | (offset & 0xffffff) << 20 | 1 << 45 | 4 << 48   # LDG.E Rd, [Ra + offset]


def prmt_model(a, sel, b, mode):
    """NVIDIA's PTX ISA, prmt: byte i of the result out of {b, a}"""
    data, s = a | b << 32, sel & 3; out = 0
    for i in range(4):
        n = sel >> 4 * i & 15 if mode == 0 else {1: s + i, 2: s - i & 7, 3: s, 4: max(s, i), 5: min(s, i), 6: (s & 1) * 2 + (i & 1)}[mode]
        byte = data >> 8 * (n & 7) & 255
        if mode == 0 and n & 8: byte = 255 if byte & 128 else 0
        out |= byte << 8 * i
    return out


@unittest.skipUnless(shutil.which('dotnet'), 'the shader translator needs .NET')
class Instructions(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix='nx2a_spirv_ins_'); cls.addClassCleanup(cls.tmp.cleanup); cls.out = Path(cls.tmp.name)
        subprocess.run(['dotnet', 'build', str(ROOT / 'nxnative/dm/gfx/tools/dmsh_xlate'), '-c', 'Release', '-o', str(cls.out / 'xlate'), '-nologo', '-v', 'quiet'], check=True, capture_output=True)

    def translate(self, shaders):
        """{key: instructions of a fragment shader before its EXIT, R0-R3 its colour} → {key: (constants by ID, [(SPIR-V op, operands)])}"""
        jobs = []
        for key, ins in shaders.items():
            ins = [*ins, EXIT]; code = bytearray(0x50); struct.pack_into('<I', code, 0, 0x62 | 5 << 10); struct.pack_into('<I', code, 72, 0xf)
            for i in range(0, len(ins), 3): code += struct.pack('<4Q', 0, *(ins[i:i + 3] + [0, 0])[:3])   # a scheduler word before every three
            f = self.out / f'{key}.bin'; f.write_bytes(code)
            jobs.append(dict(key=key, stage='fs', code=str(f), tex={}, img={}, attr={}, fout={}, debug=False, reduced=True))
        f = self.out / 'jobs.json'; f.write_text(json.dumps(jobs), encoding='utf-8')
        subprocess.run(['dotnet', str(self.out / 'xlate/dmsh_xlate.dll'), str(f), str(self.out)], check=True, capture_output=True)
        res = {}
        for key in shaders:
            data = (self.out / f'{key}.spv').read_bytes(); w = struct.unpack(f'<{len(data) // 4}I', data); ops = []; i = 5
            while i < len(w): n = w[i] >> 16; self.assertGreater(n, 0); ops.append((w[i] & 0xffff, w[i + 1:i + n])); i += n
            res[key] = {a[1]: a[2] for o, a in ops if o == 43 and len(a) == 3}, ops
        return res

    def test_prmt(self):   # constant operands: the translator folds the whole selection, and the colour's red is the result
        cases = {f'prmt-{mode}-{sel:x}': (mode, sel) for mode, sels in ((0, (0x3210, 0x7654, 0x4c08, 0xf0e1)), *((m, range(4)) for m in range(1, 7))) for sel in sels}
        got = self.translate({k: [mov(1, A), mov(2, sel), mov(3, B), prmt(mode)] for k, (mode, sel) in cases.items()})
        for k, (mode, sel) in cases.items():
            with self.subTest(k): self.assertIn(prmt_model(A, sel, B, mode), got[k][0].values())

    def test_atom_cas(self):
        base = [cbuf(2, 0x210), cbuf(3, 0x214), mov(4, 11), mov(5, 22)]
        got = self.translate({'cas': [*base, cas()], 'cas-64': [*base, cas(wide=1)], 'cas-odd': [*base, cas(rb=5)]})
        const, ops = got['cas']; swaps = [a for o, a in ops if o == 230]   # OpAtomicCompareExchange: type, result, pointer, scope, two semantics, value, comparator
        self.assertEqual([(const[a[6]], const[a[7]]) for a in swaps], [(22, 11)])
        for k in ('cas-64', 'cas-odd'): self.assertFalse([1 for o, _ in got[k][1] if o == 230], k)   # left out, and the rest of the shader still translated

    def test_negative_displacement(self):
        # An address the shader reads from memory: which storage buffer it is in is found at run time, with its high word. That word takes the low word's carry, and with a
        # negative displacement -1 as well: 0 or -1, not 1 or 0
        base = [cbuf(2, 0x210), cbuf(3, 0x214), ldg(6, 2, 0), ldg(7, 2, 4)]
        got = self.translate({'up': [*base, ldg(0, 6, 0x10)], 'down': [*base, ldg(0, 6, -0x10)]})
        def picks(k): const, ops = got[k]; return [(const.get(a[3]), const.get(a[4])) for o, a in ops if o == 169]   # OpSelect: with the carry, without
        self.assertEqual((picks('up'), picks('down')), ([(1, 0)], [(0, 0xffffffff)]))


if __name__ == '__main__': unittest.main()
