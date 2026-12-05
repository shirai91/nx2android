"""gfx_vk_shader.c spv_s2f_mask (quirk s2f_mask): OpConvertSToF of an OpSelect between the integer constants -1 and 0 becomes an OpSelect between the
float constants -1.0 and 0.0, in the select's order. A float constant the module has is reused, a missing one is declared before the first function
(the bound grows), and other conversions (a select of -1 and 5, a conversion to a 64-bit float) and modules without the pattern are left alone."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import csrc  # noqa: E402

HARNESS = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
@FN@
#define OP(n, op) ((uint32_t)(n) << 16 | (op))
static int expect(const uint32_t *got, uint32_t ngot, const uint32_t *want, uint32_t nwant, const char *what) {
    if (got && ngot == nwant && !memcmp(got, want, nwant * 4)) return 0;
    printf("%s: %u words, want %u\n", what, got ? ngot : 0, nwant);
    for (uint32_t i = 0; got && i < (ngot > nwant ? ngot : nwant); i++) printf("  %2u: %08x %08x\n", i, i < ngot ? got[i] : 0, i < nwant ? want[i] : 0);
    return 1;
}
#define TYPES OP(4, 21), 1, 32, 1, OP(3, 22), 2, 32, OP(2, 20), 3, OP(4, 43), 1, 4, 0xFFFFFFFFu, OP(4, 43), 1, 5, 0, OP(4, 43), 1, 13, 5
#define BODY OP(6, 169), 1, 9, 10, 4, 5, OP(4, 111), 2, 11, 9, OP(6, 169), 1, 12, 10, 5, 4, OP(4, 111), 2, 14, 12, \
             OP(6, 169), 1, 15, 10, 4, 13, OP(4, 111), 2, 16, 15
int main(void) {
    int bad = 0; uint32_t n = 0, sites = 0, *o;
    // the module has the float 0.0 (%6): only -1.0 is declared, as %20
    const uint32_t a[] = {0x07230203, 0x00010300, 0, 20, 0, TYPES, OP(4, 43), 2, 6, 0, OP(5, 54), 2, 7, 0, 8, BODY};
    const uint32_t a_want[] = {0x07230203, 0x00010300, 0, 21, 0, TYPES, OP(4, 43), 2, 6, 0, OP(4, 43), 2, 20, 0xBF800000u, OP(5, 54), 2, 7, 0, 8,
        OP(6, 169), 1, 9, 10, 4, 5, OP(6, 169), 2, 11, 10, 20, 6, OP(6, 169), 1, 12, 10, 5, 4, OP(6, 169), 2, 14, 10, 6, 20,
        OP(6, 169), 1, 15, 10, 4, 13, OP(4, 111), 2, 16, 15};
    o = spv_s2f_mask(a, sizeof a / 4, &n, &sites); bad |= expect(o, n, a_want, sizeof a_want / 4, "with 0.0");
    if (o && sites != 2) { printf("sites %u, want 2\n", sites); bad = 1; } free(o);
    // neither float constant: -1.0 as %20, 0.0 as %21
    const uint32_t b[] = {0x07230203, 0x00010300, 0, 20, 0, TYPES, OP(5, 54), 2, 7, 0, 8, BODY};
    const uint32_t b_want[] = {0x07230203, 0x00010300, 0, 22, 0, TYPES, OP(4, 43), 2, 20, 0xBF800000u, OP(4, 43), 2, 21, 0, OP(5, 54), 2, 7, 0, 8,
        OP(6, 169), 1, 9, 10, 4, 5, OP(6, 169), 2, 11, 10, 20, 21, OP(6, 169), 1, 12, 10, 5, 4, OP(6, 169), 2, 14, 10, 21, 20,
        OP(6, 169), 1, 15, 10, 4, 13, OP(4, 111), 2, 16, 15};
    o = spv_s2f_mask(b, sizeof b / 4, &n, &sites); bad |= expect(o, n, b_want, sizeof b_want / 4, "without float constants"); free(o);
    // only the -1/5 select: nothing to do
    const uint32_t c[] = {0x07230203, 0x00010300, 0, 20, 0, TYPES, OP(5, 54), 2, 7, 0, 8, OP(6, 169), 1, 15, 10, 4, 13, OP(4, 111), 2, 16, 15};
    if (spv_s2f_mask(c, sizeof c / 4, &n, &sites)) { printf("a select of -1 and 5 was rewritten\n"); bad = 1; }
    // a conversion to a 64-bit float (%17) stays, also when it comes before a 32-bit one
    const uint32_t d[] = {0x07230203, 0x00010300, 0, 20, 0, TYPES, OP(3, 22), 17, 64, OP(5, 54), 2, 7, 0, 8, OP(6, 169), 1, 9, 10, 4, 5,
        OP(4, 111), 17, 18, 9, OP(4, 111), 2, 11, 9};
    const uint32_t d_want[] = {0x07230203, 0x00010300, 0, 22, 0, TYPES, OP(3, 22), 17, 64, OP(4, 43), 2, 20, 0xBF800000u, OP(4, 43), 2, 21, 0,
        OP(5, 54), 2, 7, 0, 8, OP(6, 169), 1, 9, 10, 4, 5, OP(4, 111), 17, 18, 9, OP(6, 169), 2, 11, 10, 20, 21};
    o = spv_s2f_mask(d, sizeof d / 4, &n, &sites); bad |= expect(o, n, d_want, sizeof d_want / 4, "with a 64-bit conversion first"); free(o);
    const uint32_t e[] = {0x07230203, 0x00010300, 0, 20, 0, TYPES, OP(3, 22), 17, 64, OP(5, 54), 2, 7, 0, 8, OP(6, 169), 1, 9, 10, 4, 5,
        OP(4, 111), 17, 18, 9};
    if (spv_s2f_mask(e, sizeof e / 4, &n, &sites)) { printf("a conversion to a 64-bit float was rewritten\n"); bad = 1; }
    if (!bad) printf("ok\n");
    return bad;
}
'''


class S2fMaskTest(unittest.TestCase):
    def test_rewrite(self):
        cc = shutil.which('cc') or shutil.which('clang') or shutil.which('gcc')
        if not cc:
            self.skipTest('no C compiler')
        fn = csrc.function(csrc.read('nxnative/dm/android/gfx_vk_shader.c'), 'static uint32_t *spv_s2f_mask(', 'gfx_vk_shader.c')
        with tempfile.TemporaryDirectory() as d:
            src, exe = Path(d) / 't.c', Path(d) / 't.exe'
            src.write_text(HARNESS.replace('@FN@', fn), encoding='utf-8')
            r = subprocess.run([cc, '-std=c11', '-Wall', '-Werror', str(src), '-o', str(exe)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            r = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout)


if __name__ == '__main__':
    unittest.main()
