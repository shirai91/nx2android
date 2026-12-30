"""The 3D resolution's shader side (nxnative/dm/android/gfx_vk_res_scale.c) on real modules: compiled with glslangValidator, checked with spirv-val.

Both tools are needed (on PATH); without them the module tests are skipped.
"""
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import csrc  # noqa: E402
from porter.toolchain import find_ndk  # noqa: E402

SOURCE = Path(__file__).resolve().parents[1] / 'nxnative/dm/android/gfx_vk_res_scale.c'
HARNESS = r'''
#define _CRT_SECURE_NO_WARNINGS
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
uint32_t *spv_frag_coord_scale(const uint32_t *w, uint32_t nw, float k, uint32_t *onw);
int spv_uses_frag_coord(const uint32_t *w, uint32_t nw);
uint64_t spv_texel_bindings(const uint32_t *w, uint32_t nw, const uint16_t *binding, int nb);
int main(int argc, char **argv) {   // harness <in.spv> <out.spv>: "<uses gl_FragCoord> <rewritten> <texel bindings of 0..3>"
    (void)argc; FILE *f = fopen(argv[1], "rb"); fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint32_t *w = malloc((size_t)n); if (fread(w, 1, (size_t)n, f) != (size_t)n) return 2; fclose(f);
    uint32_t nw = (uint32_t)(n / 4), no = 0, *o = spv_frag_coord_scale(w, nw, 1.25f, &no); const uint16_t b[4] = {0, 1, 2, 3};
    printf("%d %d %llx\n", spv_uses_frag_coord(w, nw), o != NULL, (unsigned long long)spv_texel_bindings(w, nw, b, 4));
    if (o) { f = fopen(argv[2], "wb"); fwrite(o, 4, no, f); fclose(f); }
    return 0;
}
'''
HEAD = '#version 450\nlayout(location=0) out vec4 c;\n'

SAN = [] if sys.platform == 'win32' else ['-fsanitize=address,undefined']   # MinGW ships no sanitizer libraries


@unittest.skipUnless(shutil.which('cc') and shutil.which('glslangValidator') and shutil.which('spirv-val'), 'needs cc, glslangValidator and spirv-val')
class ResScaleShaders(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.dir = tempfile.TemporaryDirectory()
        d = Path(cls.dir.name)
        (d / 'h.c').write_text(HARNESS)
        cls.exe = d / 'h'
        subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror', *SAN, '-o', cls.exe, d / 'h.c', SOURCE], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.dir.cleanup()

    def run_glsl(self, body):
        d = Path(self.dir.name)
        (d / 'a.frag').write_text(HEAD + body)
        subprocess.run(['glslangValidator', '-V', '--target-env', 'vulkan1.1', '-o', d / 'a.spv', d / 'a.frag'], check=True, stdout=subprocess.DEVNULL)
        if (d / 'b.spv').exists():
            os.remove(d / 'b.spv')
        uses, rewritten, bits = subprocess.run([self.exe, d / 'a.spv', d / 'b.spv'], check=True, capture_output=True, text=True).stdout.split()
        if rewritten == '1':
            subprocess.run(['spirv-val', '--target-env', 'vulkan1.1', d / 'b.spv'], check=True)
        return int(uses), int(rewritten), int(bits, 16)

    def test_whole_and_component_loads(self):
        self.assertEqual(self.run_glsl('void main() { c = gl_FragCoord; }'), (1, 1, 0))
        self.assertEqual(self.run_glsl('void main() { c = vec4(gl_FragCoord.x, gl_FragCoord.y, gl_FragCoord.z, gl_FragCoord.w); }'), (1, 1, 0))

    def test_run_time_component(self):
        self.assertEqual(self.run_glsl('layout(location=0) flat in int i; void main() { c = vec4(gl_FragCoord[i & 3]); }'), (1, 1, 0))

    def test_shader_without_it(self):
        self.assertEqual(self.run_glsl('void main() { c = vec4(1); }'), (0, 0, 0))

    def test_texel_reads_name_their_binding(self):
        tex = 'layout(binding=0) uniform sampler2D a; layout(binding=1) uniform sampler2D b; layout(binding=2) uniform sampler2D d[2]; layout(location=0) in vec2 u;\n'
        self.assertEqual(self.run_glsl(tex + 'void main() { c = texture(a, u) + texture(b, u); }')[2], 0)
        self.assertEqual(self.run_glsl(tex + 'void main() { c = texture(a, u) + texelFetch(b, ivec2(u), 0); }')[2], 2)
        self.assertEqual(self.run_glsl(tex + 'void main() { c = texture(a, u / vec2(textureSize(a, 0))) + texture(b, u); }')[2], 1)
        self.assertEqual(self.run_glsl(tex + 'void main() { c = texture(a, u) + texelFetch(d[1], ivec2(u), 0); }')[2], 4)
        self.assertEqual(self.run_glsl(tex + 'void main() { c = textureGather(a, u) + textureOffset(b, u, ivec2(1)); }')[2], 0)


class ResScaleImages(unittest.TestCase):
    def test_which_image_is_drawn_filled_and_read(self):
        cc = shutil.which('cc') or shutil.which('clang')
        ndk, _ = find_ndk()
        headers = next(ndk.glob('toolchains/llvm/prebuilt/*/sysroot/usr/include'), None) if ndk else None
        if not cc or not headers:
            self.skipTest('a host C compiler and the NDK\'s Vulkan headers are required')
        root = SOURCE.parents[3]
        header = (SOURCE.parent / 'gfx_vk.h').read_text(encoding='utf-8')
        types = (csrc.between(header, 'typedef struct { VkFormat vk;', 'const vkfmt_t *vk_fmt') + csrc.between(header, 'typedef struct vkimg vkimg_t;', 'vkimg_t *vk_tex('))
        passes = (SOURCE.parent / 'gfx_vk_exec_passes.inc').read_text(encoding='utf-8')
        functions = (SOURCE.parent / 'gfx_vk_exec_res_scale.inc').read_text(encoding='utf-8') + csrc.function(passes, 'static VkRect2D scissor_rect(void) {')
        code = (Path(__file__).parent / 'vk_res_scale_harness.c').read_text(encoding='utf-8').replace('/* TYPES */', types).replace('/* FUNCTIONS */', functions)
        with tempfile.TemporaryDirectory(prefix='nx2a-res-scale-') as tmp:
            c = Path(tmp) / 'check.c'
            c.write_text(code, encoding='utf-8')
            exe = Path(tmp) / 'check'
            build = subprocess.run([cc, '-std=gnu11', '-I' + str(root), '-I' + str(root / 'nxnative/dm/gfx/nvn/include'), '-I' + str(root / 'nxnative/dm/gfx/tex'), '-idirafter', str(headers), str(c), str(SOURCE), '-o', str(exe)], capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stderr)
            run = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual((run.returncode, run.stdout), (0, 'ok\n'), run.stderr)


if __name__ == '__main__':
    unittest.main()
