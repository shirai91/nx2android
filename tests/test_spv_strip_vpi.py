"""gfx_vk_shader.c spv_strip_vpi (no VK_EXT_shader_viewport_index_layer): a vertex shader's ViewportIndex output becomes a Private variable of a newly declared
pointer type. Its capability, extension, BuiltIn decoration and (before SPIR-V 1.4) entry point interface entry go. A module with no ViewportIndex is left alone
quietly; one whose output the rewrite cannot carry over (beside Layer, an initializer, an access chain, stored as a value) is left alone with a reason; a malformed
OpEntryPoint is refused. With spirv-val on the PATH, every input and expected output is validated too."""
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import csrc  # noqa: E402


def op(code, *operands):
    return [(len(operands) + 1) << 16 | code, *operands]


def string(s):
    b = s.encode() + b'\0'
    b += b'\0' * (-len(b) % 4)
    return list(struct.unpack(f'<{len(b) // 4}I', b))


EXT = string('SPV_EXT_shader_viewport_index_layer')


def module(version=0x10300, layer=False, vpi=True, private_ptr=False, name='main', init=False, chain=False, store_ptr=False):
    """%1 int, %2 Output int*, %3 ViewportIndex, %8 int 0, %10 InstanceIndex (Input), %11 Input int*, %13 Private int* (private_ptr), %14 Layer (layer),
    %16 Function int* (store_ptr), %17 its variable"""
    iface = [3, 10] if vpi else [10]
    if layer:
        iface.append(14)
    w = [0x07230203, version, 0, 18, 0]
    w += op(17, 1) + (op(17, 5254) if vpi or layer else []) + (op(10, *EXT) if vpi or layer else []) + op(14, 0, 1)
    w += op(15, 0, 6, *string(name), *iface)
    w += (op(71, 3, 11, 10) if vpi else []) + op(71, 10, 11, 43) + (op(71, 14, 11, 9) if layer else [])
    w += op(21, 1, 32, 1) + op(32, 2, 3, 1) + op(32, 11, 1, 1) + (op(32, 13, 6, 1) if private_ptr else []) + op(43, 1, 8, 0)
    w += (op(59, 2, 3, 3, 8) if init else op(59, 2, 3, 3) if vpi else []) + op(59, 11, 10, 1) + (op(59, 2, 14, 3) if layer else [])
    w += (op(32, 16, 7, 2) if store_ptr else [])
    w += op(19, 4) + op(33, 5, 4)
    w += op(54, 4, 6, 0, 5) + op(248, 7) + (op(59, 16, 17, 7) if store_ptr else []) + op(61, 1, 12, 10)
    if vpi:
        w += op(65, 2, 9, 3) + op(62, 9, 12) if chain else op(62, 3, 12)
    w += (op(62, 17, 3) if store_ptr else []) + (op(62, 14, 12) if layer else []) + op(253) + op(56)
    return w


def stripped(version=0x10300, private_ptr=False, name='main'):
    w = [0x07230203, version, 0, 19, 0]
    w += op(17, 1) + op(14, 0, 1)
    w += op(15, 0, 6, *string(name), *([10] if version < 0x10400 else [3, 10]))
    w += op(71, 10, 11, 43)
    w += op(21, 1, 32, 1) + op(32, 2, 3, 1) + op(32, 11, 1, 1) + (op(32, 13, 6, 1) if private_ptr else []) + op(43, 1, 8, 0)
    w += op(32, 18, 6, 1) + op(59, 18, 3, 6) + op(59, 11, 10, 1)
    w += op(19, 4) + op(33, 5, 4)
    w += op(54, 4, 6, 0, 5) + op(248, 7) + op(61, 1, 12, 10) + op(62, 3, 12) + op(253) + op(56)
    return w


def malformed_entry():
    w = module()
    at = w.index(op(15, 0, 6, *string('main'), 3, 10)[0])
    return w[:at] + op(15, 0, 6) + w[at + len(op(15, 0, 6, *string('main'), 3, 10)):]


# name, input, expected output (None: left alone), whether a reason is given
CASES = [
    ('basic', module(), stripped(), False),
    ('spirv14', module(version=0x10400), stripped(version=0x10400), False),
    ('private_ptr', module(private_ptr=True), stripped(private_ptr=True), False),
    ('long_name', module(name='vertex_main_entry'), stripped(name='vertex_main_entry'), False),
    ('none', module(vpi=False), None, False),
    ('layer', module(layer=True), None, True),
    ('init', module(init=True), None, True),
    ('chain', module(chain=True), None, True),
    ('stored', module(store_ptr=True), None, True),
    ('bad_entry', malformed_entry(), None, False),
]
VALID = {'basic', 'spirv14', 'private_ptr', 'long_name', 'none', 'layer', 'init', 'chain'}   # (stored: a pointer stored as a value needs VariablePointers)

HARNESS = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
@FN@
@ARRAYS@
static int check(const uint32_t *in, uint32_t nin, const uint32_t *want, uint32_t nwant, int reason, const char *what) {
    uint32_t n = 0; const char *why = NULL; uint32_t *got = spv_strip_vpi(in, nin, &n, &why);
    if (!why) { printf("%s: why not set\n", what); free(got); return 1; }
    if (!want) {
        if (got) { printf("%s: rewritten, want left alone\n", what); free(got); return 1; }
        if (!!why[0] != reason) { printf("%s: reason '%s', want %s\n", what, why, reason ? "one" : "none"); return 1; }
        return 0; }
    if (got && n == nwant && !memcmp(got, want, nwant * 4) && !why[0]) { free(got); return 0; }
    printf("%s: %u words, want %u (why '%s')\n", what, got ? n : 0, nwant, why);
    for (uint32_t i = 0; got && i < (n > nwant ? n : nwant); i++) printf("  %2u: %08x %08x\n", i, i < n ? got[i] : 0, i < nwant ? want[i] : 0);
    free(got); return 1;
}
int main(void) {
    int bad = 0;
@CHECKS@
    if (!bad) printf("ok\n");
    return bad;
}
'''


def carray(name, words):
    return f'static const uint32_t {name}[] = {{{", ".join(f"0x{x:08x}u" for x in words)}}};'


class StripVpiTest(unittest.TestCase):
    def test_rewrite(self):
        cc = shutil.which('cc') or shutil.which('clang') or shutil.which('gcc')
        if not cc:
            self.skipTest('no C compiler')
        fn = csrc.function(csrc.read('nxnative/dm/android/gfx_vk_shader.c'), 'static uint32_t *spv_strip_vpi(', 'gfx_vk_shader.c')
        arrays, checks = [], []
        for name, src, want, reason in CASES:
            arrays.append(carray(f'{name}_in', src))
            if want:
                arrays.append(carray(f'{name}_want', want))
            w = f'{name}_want, sizeof {name}_want / 4' if want else 'NULL, 0'
            checks.append(f'    bad |= check({name}_in, sizeof {name}_in / 4, {w}, {int(reason)}, "{name}");')
        with tempfile.TemporaryDirectory() as d:
            src, exe = Path(d) / 't.c', Path(d) / 't.exe'
            src.write_text(HARNESS.replace('@FN@', fn).replace('@ARRAYS@', '\n'.join(arrays)).replace('@CHECKS@', '\n'.join(checks)), encoding='utf-8')
            flags = ['-std=c11', '-Wall', '-Werror']
            r = subprocess.run([cc, *flags, '-fsanitize=address,undefined', str(src), '-o', str(exe)], capture_output=True, text=True) if sys.platform != 'win32' else None
            if not r or r.returncode:   # no sanitizer runtime: a plain build
                r = subprocess.run([cc, *flags, str(src), '-o', str(exe)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            r = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_fixtures_valid(self):
        val = shutil.which('spirv-val')
        if not val:
            self.skipTest('no spirv-val')
        with tempfile.TemporaryDirectory() as d:
            for name, src, want, _ in CASES:
                for kind, words in (('in', src), ('want', want)):
                    if words is None or (kind == 'in' and name not in VALID):
                        continue
                    p = Path(d) / f'{name}_{kind}.spv'
                    p.write_bytes(struct.pack(f'<{len(words)}I', *words))
                    r = subprocess.run([val, '--target-env', 'vulkan1.2', str(p)], capture_output=True, text=True)
                    self.assertEqual(r.returncode, 0, f'{name} {kind}: {r.stdout}{r.stderr}')


if __name__ == '__main__':
    unittest.main()
