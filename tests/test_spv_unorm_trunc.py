"""gfx_vk_shader.c spv_unorm_trunc (quirk unorm_trunc): each GLSL.std.450 Trunc of a 32-bit float product p of the constant 255.0 (either operand)
and a texel component takes Fma(FSign(p), 0.25, p), each Floor of one p + 0.25, written just before it; the component is extracted from a texture
sample directly or through a vec4 variable and a float variable, as the translator keeps them. A 0.25 constant the module has is reused, a missing one
is declared before the first function (the bound grows). Left alone: products of 255.0 with a uniform, a vertex input, log2(x), a gather, a value
through a third variable or through a variable that is also stored something else, written through an access chain or declared with an initializer;
Round and Ceil of the product, Trunc of a texel * 2.0, float-to-integer conversions, 64-bit products, instructions numbered Trunc or Floor in another
extended set and modules without GLSL.std.450. The rewritten modules are run on bytes
read exactly and within 0.0625 of them, of both signs, and must give the byte; malformed modules (an import too short for its name, a product used
before its definition, a last instruction longer than the words left) must be read and written within their words, under ASan where the compiler
has it."""
import math
from pathlib import Path
import shutil
import struct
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
@ARRAYS@
static void run(const char *name, const uint32_t *w, uint32_t nw) {
    uint32_t n = 0, sites = 0, *o = spv_unorm_trunc(w, nw, &n, &sites);
    printf("%s", name);
    if (o) { printf(" %u", sites); for (uint32_t i = 0; i < n; i++) printf(" %x", o[i]); }
    printf("\n"); free(o);
}
int main(void) {
@RUNS@
    return 0;
}
'''

F255, F025, F2 = 0x437F0000, 0x3E800000, 0x40000000
GLSL, FLOAT, VOID, FNTY, C255, C6, MAIN, LABEL, X, UINT, DOUBLE, D255, OTHER, DX = range(1, 15)
V4, IMG, SIMG, PSIMG, TEX, V2, C0, PFV4, VAR, PFF, U0, COORD, REG = range(40, 53)
BOUND = 60   # ids 20-39 and 53-59 are the cases' own; a rewrite numbers from 60
TRUNC, FLOOR, ROUND, CEIL, FSIGN, FMA, LOG2 = 3, 8, 1, 9, 6, 50, 30


def op(code, *args):
    return [(len(args) + 1) << 16 | code, *args]


def lit(s):
    b = s.encode() + bytes(4 - len(s) % 4)
    return list(struct.unpack(f'<{len(b) // 4}I', b))


def module(consts, body, bound=BOUND, imports=((GLSL, 'GLSL.std.450'),), f64=False, extra=(), fvars=(), bias=None):
    """A compute shader with a sampled 2D texture %44; its function has the variables %48 (vec4) and %52 (float), then fvars, defines %9 as an
    undefined float and %51 as an undefined vec2, then runs body. extra: global declarations after the texture; bias: the id of a 0.25 constant
    declared just before the function, where the rewrite puts one"""
    w = [0x07230203, 0x00010300, 0, bound, 0, *op(17, 1)] + (op(17, 10) if f64 else [])
    for i, name in imports:
        w += op(11, i, *lit(name))
    w += op(14, 0, 1) + op(15, 5, MAIN, *lit('main')) + op(16, MAIN, 17, 1, 1, 1) + op(71, TEX, 34, 0) + op(71, TEX, 33, 0)
    w += op(19, VOID) + op(33, FNTY, VOID) + op(22, FLOAT, 32) + op(21, UINT, 32, 0)
    if f64:
        w += op(22, DOUBLE, 64) + op(43, DOUBLE, D255, 0, 0x406FE000)
    w += op(23, V4, FLOAT, 4) + op(23, V2, FLOAT, 2) + op(25, IMG, FLOAT, 1, 0, 0, 0, 1, 0) + op(27, SIMG, IMG) + op(32, PSIMG, 0, SIMG)
    w += op(32, PFV4, 7, V4) + op(32, PFF, 7, FLOAT)
    for i, bits in [*consts, (C0, 0)]:
        w += op(43, FLOAT, i, bits)
    w += op(43, UINT, U0, 0) + op(59, PSIMG, TEX, 0) + list(extra) + (op(43, FLOAT, bias, F025) if bias else [])
    w += op(54, VOID, MAIN, 0, FNTY) + op(248, LABEL) + op(59, PFV4, VAR, 7) + op(59, PFF, REG, 7) + list(fvars)
    return w + op(1, FLOAT, X) + op(1, V2, COORD) + body + op(253) + op(56)


def mul(r, a, b, t=FLOAT):
    return op(133, t, r, a, b)


def ext(r, fn, *a, t=FLOAT, s=GLSL):
    return op(12, t, r, s, fn, *a)


def fadd(r, a, b):
    return op(129, FLOAT, r, a, b)


def biased(s, r, p, bias):   # %r = Fma(FSign(p), 0.25, p), FSign as %s
    return ext(s, FSIGN, p) + ext(r, FMA, s, bias, p)


def extract(r, v, c):
    return op(81, FLOAT, r, v, c)


C2 = [(C255, F255), (C6, F2)]
SAMPLE = op(61, SIMG, 20, TEX) + op(88, V4, 21, 20, COORD, 2, C0)   # %21 = textureLod(%44, %51, 0.0)
# %23 = texel.a: %24 = %23 * 255 truncated (%25), %26 = 255 * %23 floored (%27); %33 = Trunc(x * 255) where x is the texel's red, through a shuffle
# kept in the vec4 variable %48, then the float variable %52 (the translator's local and register, as in Breath of the Wild's flag unpack)
TEXEL = SAMPLE + extract(23, 21, 3)
VIA_VARS = op(79, V4, 28, 21, 21, 0, 1, 2, 3) + op(62, VAR, 28) + op(61, V4, 29, VAR) + extract(30, 29, 0) + op(62, REG, 30) + op(61, FLOAT, 31, REG)
# left alone: Trunc of an undefined float * 255, Round and Ceil of the texel products, Trunc of the texel * 2.0, a conversion of a texel product
KEEP = mul(34, X, C255) + ext(35, TRUNC, 34) + ext(36, ROUND, 24) + ext(37, CEIL, 26) + mul(38, 23, C6) + ext(39, TRUNC, 38) + op(109, UINT, 53, 24)
BODY = TEXEL + mul(24, 23, C255) + ext(25, TRUNC, 24) + mul(26, C255, 23) + ext(27, FLOOR, 26) + VIA_VARS + mul(32, 31, C255) + ext(33, TRUNC, 32) + KEEP


def body_want(bias, ids):   # BODY rewritten: FSign / Fma for %25, an FAdd for %27, FSign / Fma for %33
    s1, f1, a, s2, f2 = ids
    return (TEXEL + mul(24, 23, C255) + biased(s1, f1, 24, bias) + ext(25, TRUNC, f1) + mul(26, C255, 23) + fadd(a, 26, bias) + ext(27, FLOOR, a) +
            VIA_VARS + mul(32, 31, C255) + biased(s2, f2, 32, bias) + ext(33, TRUNC, f2) + KEEP)


NO_BIAS = module(C2, BODY)
NO_BIAS_WANT = module(C2, body_want(60, range(61, 66)), bound=66, bias=60)
TWO_SETS = ((GLSL, 'GLSL.std.450'), (OTHER, 'OpenCL.std'))
SHORT_IMPORT = op(11, 30, lit('GLSL')[0])   # last in its module: the name would run past the module's words
PRODUCT = mul(24, 23, C255) + ext(25, TRUNC, 24)
CASES = [   # name, module, the rewritten module or None, sites
    ('no_bias', NO_BIAS, NO_BIAS_WANT, 3),
    ('has_bias', module([(C255, F255), (C6, F025)], BODY), module([(C255, F255), (C6, F025)], body_want(C6, range(60, 65)), bound=65), 3),
    ('left_alone', module(C2, TEXEL + mul(24, 23, C255) + mul(26, C255, 23) + KEEP), None, 0),
    ('uniform', module(C2, op(61, FLOAT, 23, 54) + PRODUCT, extra=op(32, 53, 2, FLOAT) + op(59, 53, 54, 2)), None, 0),
    ('vertex_input', module(C2, op(61, FLOAT, 23, 54) + PRODUCT, extra=op(32, 53, 1, FLOAT) + op(59, 53, 54, 1)), None, 0),
    ('log2', module(C2, ext(23, LOG2, X) + PRODUCT), None, 0),
    ('gather', module(C2, op(61, SIMG, 20, TEX) + op(96, V4, 21, 20, COORD, U0) + extract(23, 21, 3) + PRODUCT), None, 0),
    ('var_other_store', module(C2, SAMPLE + op(62, VAR, 21) + op(1, V4, 28) + op(62, VAR, 28) + op(61, V4, 29, VAR) + extract(23, 29, 3) + PRODUCT),
     None, 0),
    ('reg_other_store', module(C2, TEXEL + op(62, REG, 23) + op(62, REG, X) + op(61, FLOAT, 30, REG) + mul(24, 30, C255) + ext(25, TRUNC, 24)), None, 0),
    ('var_access_chain', module(C2, SAMPLE + op(62, VAR, 21) + op(65, PFF, 28, VAR, U0) + op(62, 28, X) + op(61, V4, 29, VAR) + extract(23, 29, 3) +
                                PRODUCT), None, 0),
    ('var_initializer', module(C2, SAMPLE + op(62, 55, 21) + op(61, V4, 29, 55) + extract(23, 29, 3) + PRODUCT, extra=op(46, V4, 54),
                               fvars=op(59, PFV4, 55, 7, 54)), None, 0),
    ('three_vars', module(C2, SAMPLE + VIA_VARS + op(62, 55, 31) + op(61, FLOAT, 23, 55) + PRODUCT, fvars=op(59, PFF, 55, 7)), None, 0),
    ('no_glsl', module(C2, TEXEL + mul(24, 23, C255) + op(109, UINT, 25, 24), imports=()), None, 0),
    ('f64', module(C2, op(1, DOUBLE, DX) + mul(20, DX, D255, t=DOUBLE) + ext(21, TRUNC, 20, t=DOUBLE) + ext(22, FLOOR, 20, t=DOUBLE), f64=True), None, 0),
    ('other_set', module(C2, TEXEL + mul(24, 23, C255) + ext(25, TRUNC, 24, s=OTHER) + ext(26, FLOOR, 24, s=OTHER) + ext(27, TRUNC, 24), imports=TWO_SETS),
     module(C2, TEXEL + mul(24, 23, C255) + ext(25, TRUNC, 24, s=OTHER) + ext(26, FLOOR, 24, s=OTHER) + biased(61, 62, 24, 60) + ext(27, TRUNC, 62),
            bound=63, imports=TWO_SETS, bias=60), 1),
    ('other_set_only', module(C2, TEXEL + mul(24, 23, C255) + ext(25, TRUNC, 24, s=OTHER), imports=((OTHER, 'OpenCL.std'),)), None, 0),
    ('short_import', NO_BIAS + SHORT_IMPORT, NO_BIAS_WANT + SHORT_IMPORT, 3),
    ('truncated', NO_BIAS + [6 << 16 | 12, FLOAT, 40], None, 0),   # an OpExtInst of 6 words with 3 left
    ('use_before_def', module(C2, TEXEL + ext(25, TRUNC, 24) + ext(27, FLOOR, 24) + mul(24, 23, C255) + ext(28, TRUNC, 24)),
     module(C2, TEXEL + biased(61, 62, 24, 60) + ext(25, TRUNC, 62) + fadd(63, 24, 60) + ext(27, FLOOR, 63) + mul(24, 23, C255) +
            biased(64, 65, 24, 60) + ext(28, TRUNC, 65), bound=66, bias=60), 3),
]
VALID = {'no_bias', 'has_bias', 'left_alone', 'log2', 'gather', 'var_other_store', 'reg_other_store', 'var_access_chain', 'var_initializer',
         'three_vars', 'no_glsl', 'f64'}


def f32(v):
    return struct.unpack('<f', struct.pack('<f', v))[0]


GLSL_FN = {TRUNC: math.trunc, FLOOR: math.floor, FSIGN: lambda v: (v > 0) - (v < 0), FMA: lambda a, b, c: a * b + c}


def evaluate(words, x):
    """The 32-bit float values of a module's constants and of its FMul, FAdd and GLSL.std.450 Trunc, Floor, FSign and Fma, with %9, every float
    extracted from a texel and every float loaded from a variable = x"""
    vals, i = {X: f32(x)}, 5
    while i < len(words):
        n, code = words[i] >> 16, words[i] & 0xffff
        a = words[i + 1:i + n]
        if code in (61, 81) and a[0] == FLOAT:
            vals[a[1]] = f32(x)
        elif code == 43 and a[0] == FLOAT:
            vals[a[1]] = struct.unpack('<f', struct.pack('<I', a[2]))[0]
        elif code in (129, 133) and a[0] == FLOAT:
            vals[a[1]] = f32(vals[a[2]] + vals[a[3]] if code == 129 else vals[a[2]] * vals[a[3]])
        elif code == 12 and a[0] == FLOAT and a[2] == GLSL and a[3] in GLSL_FN:
            vals[a[1]] = f32(GLSL_FN[a[3]](*(vals[j] for j in a[4:])))
        i += n
    return vals


def carray(name, words):
    return f'static const uint32_t {name}[] = {{{", ".join(f"0x{x:08x}u" for x in words)}}};'


class UnormTruncTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cc = shutil.which('cc') or shutil.which('clang') or shutil.which('gcc')
        if not cc:
            raise unittest.SkipTest('no C compiler')
        fn = csrc.function(csrc.read('nxnative/dm/android/gfx_vk_shader.c'), 'static uint32_t *spv_unorm_trunc(', 'gfx_vk_shader.c')
        arrays = '\n'.join(carray(name, src) for name, src, _, _ in CASES)
        runs = '\n'.join(f'    run("{name}", {name}, sizeof {name} / 4);' for name, _, _, _ in CASES)
        with tempfile.TemporaryDirectory() as d:
            src, exe = Path(d) / 't.c', Path(d) / 't.exe'
            src.write_text(HARNESS.replace('@FN@', fn).replace('@ARRAYS@', arrays).replace('@RUNS@', runs), encoding='utf-8')
            flags = ['-std=c11', '-Wall', '-Werror']
            r = subprocess.run([cc, *flags, '-fsanitize=address,undefined', str(src), '-o', str(exe)], capture_output=True, text=True) if sys.platform != 'win32' else None
            if not r or r.returncode:   # no sanitizer runtime: a plain build
                r = subprocess.run([cc, *flags, str(src), '-o', str(exe)], capture_output=True, text=True)
            if r.returncode:
                raise AssertionError(r.stderr)
            r = subprocess.run([str(exe)], capture_output=True, text=True)
        if r.returncode:
            raise AssertionError(r.stdout + r.stderr)
        cls.out = {}
        for line in r.stdout.splitlines():
            name, *rest = line.split()
            cls.out[name] = (int(rest[0]), [int(x, 16) for x in rest[1:]]) if rest else None

    def test_words(self):
        for name, _, want, sites in CASES:
            with self.subTest(name):
                got = self.out[name]
                if want is None:
                    self.assertIsNone(got)
                    continue
                self.assertIsNotNone(got)
                self.assertEqual(got[0], sites, 'sites')
                self.assertEqual([f'{x:08x}' for x in got[1]], [f'{x:08x}' for x in want])

    def test_values(self):
        self.assertEqual(evaluate(NO_BIAS, (64 - 0.06) / 255)[25], 63, 'unrewritten, a byte read low truncates to the integer below')
        for name in ('no_bias', 'has_bias'):
            words = self.out[name][1]
            for k in (0, 1, 63, 64, 68, 92, 127, 254, 255):
                for sign in (1, -1):
                    for d in (0, -0.06, -0.001, 0.001, 0.06):
                        with self.subTest(name, byte=sign * k, off=d):
                            v = evaluate(words, (sign * k + d) / 255)
                            self.assertEqual((v[25], v[27], v[33]), (sign * k,) * 3, '(trunc, floor, trunc through the variables)')

    def test_fixtures_valid(self):
        val = shutil.which('spirv-val')
        if not val:
            self.skipTest('no spirv-val')
        with tempfile.TemporaryDirectory() as d:
            for name, src, want, _ in CASES:
                for kind, words in (('in', src), ('want', want)):
                    if words is None or name not in VALID:
                        continue
                    p = Path(d) / f'{name}_{kind}.spv'
                    p.write_bytes(struct.pack(f'<{len(words)}I', *words))
                    r = subprocess.run([val, '--target-env', 'vulkan1.1', str(p)], capture_output=True, text=True)
                    self.assertEqual(r.returncode, 0, f'{name} {kind}: {r.stdout}{r.stderr}')


if __name__ == '__main__':
    unittest.main()
