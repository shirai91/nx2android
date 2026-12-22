"""gfx_vk_shader.c spv_alpha_test (DM_VK_ALPHA_TEST): the fragment shader variant that discards where NVN's alpha test fails. The reference is read from a
push constant (float at offset 0), never baked in, so one variant serves every nvnCommandBufferSetAlphaRef value (Ys VIII changes it each frame of a fade).
spirv-val, where installed, checks the variants."""
from pathlib import Path
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import csrc  # noqa: E402

# void main() { location 0 = vec4(0.5); }, SPIR-V 1.3; output %3, float %5, vec4 %6
MODULE = [
    0x7230203, 0x10300, 0x0, 0xb, 0x0, 0x20011, 0x1, 0x3000e, 0x0, 0x1, 0x6000f, 0x4, 0x4, 0x6e69616d, 0x0, 0x3, 0x30010, 0x4, 0x7, 0x40047, 0x3,
    0x1e, 0x0, 0x20013, 0x1, 0x30021, 0x2, 0x1, 0x30016, 0x5, 0x20, 0x40017, 0x6, 0x5, 0x4, 0x40020, 0x7, 0x3, 0x6, 0x4003b, 0x7, 0x3, 0x3, 0x4002b,
    0x5, 0x8, 0x3f000000, 0x7002c, 0x6, 0x9, 0x8, 0x8, 0x8, 0x8, 0x50036, 0x1, 0x4, 0x0, 0x2, 0x200f8, 0xa, 0x3003e, 0x3, 0x9, 0x100fd, 0x10038]
CMP = {2: 184, 3: 180, 4: 188, 5: 186, 6: 183, 7: 190}   # NVN LESS .. GEQUAL → FOrdLessThan, FOrdEqual, FOrdLessThanEqual, FOrdGreaterThan, FUnordNotEqual, FOrdGreaterThanEqual
HARNESS = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
@FNS@
int main(int argc, char **argv) {   // <in.spv> <func> <out.spv>: 3 when there is no variant
    static uint32_t w[1 << 20]; FILE *f = fopen(argv[1], "rb"); uint32_t nw = (uint32_t)fread(w, 4, 1 << 20, f), n = 0; fclose(f);
    uint32_t *o = spv_alpha_test(w, nw, atoi(argv[2]), &n); if (!o) return 3;
    f = fopen(argv[3], "wb"); fwrite(o, 4, n, f); fclose(f); free(o); return argc == 4 ? 0 : 1;
}
'''


def ops(words):
    i = 5
    while i < len(words):
        n, op = words[i] >> 16, words[i] & 0xffff
        yield op, words[i + 1:i + n]
        i += n
    assert i == len(words)


@unittest.skipUnless(shutil.which('cc'), 'a host C compiler is required')
class AlphaTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix='nx2a-alpha-'); cls.d = Path(cls.tmp.name)
        src = csrc.read('nxnative/dm/android/gfx_vk_shader.c')
        a = src.index('typedef struct { const uint32_t *w; uint32_t fn, bound, *at, *nt, nnt;'); b = src.index('static uint32_t spvi_vec4(', a)
        fn = csrc.function(src, 'static uint32_t *spv_alpha_test(', 'gfx_vk_shader.c')
        (cls.d / 't.c').write_text(HARNESS.replace('@FNS@', src[a:b] + fn), encoding='utf-8'); cls.exe = cls.d / ('t.exe' if os.name == 'nt' else 't')
        subprocess.run(['cc', '-std=gnu11', '-fsanitize=address' if sys.platform == 'darwin' else '-g', str(cls.d / 't.c'), '-o', str(cls.exe)], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def variant(self, words, func):
        i, o = self.d / 'in.spv', self.d / 'out.spv'; i.write_bytes(struct.pack(f'<{len(words)}I', *words))
        r = subprocess.run([str(self.exe), str(i), str(func), str(o)], capture_output=True, text=True)
        if r.returncode == 3: return None
        self.assertEqual(r.returncode, 0, r.stderr)
        if shutil.which('spirv-val'): subprocess.run(['spirv-val', '--target-env', 'vulkan1.1', str(o)], check=True)
        b = o.read_bytes(); return list(struct.unpack(f'<{len(b) // 4}I', b))

    def test_reference_is_a_push_constant(self):
        for func, cmp in CMP.items():
            got = list(ops(self.variant(MODULE, func)))
            var = [a for op, a in got if op == 59 and a[2] == 9]; self.assertEqual(len(var), 1)          # one PushConstant variable
            struct_id = next(a[2] for op, a in got if op == 32 and a[0] == var[0][0])
            self.assertIn((71, [struct_id, 2]), got); self.assertIn((72, [struct_id, 0, 35, 0]), got)     # Block, member 0 at offset 0
            chain = next(a for op, a in got if op == 65 and a[2] == var[0][1])
            ref = next(a[1] for op, a in got if op == 61 and a[2] == chain[1])
            self.assertEqual([a[3] for op, a in got if op == cmp], [ref])                                # alpha <func> the pushed reference
            self.assertEqual(sum(op == 252 for op, _ in got), 1)                                         # OpKill

    def test_never_kills_without_a_reference(self):
        got = list(ops(self.variant(MODULE, 1)))
        self.assertFalse([a for op, a in got if op == 59 and a[2] == 9]); self.assertTrue(any(op == 252 for op, _ in got))

    def test_no_variant(self):
        for func in (0, 8): self.assertIsNone(self.variant(MODULE, func))   # off, ALWAYS


if __name__ == '__main__':
    unittest.main()
