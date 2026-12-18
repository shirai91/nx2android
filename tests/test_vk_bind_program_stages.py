"""Verify bind_program keeps the bound vertex shader when binding a non-vertex graphics program with 0x1f."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import csrc  # noqa: E402


@unittest.skipUnless(shutil.which('cc'), 'host C compiler required')
class VkBindProgramStagesTests(unittest.TestCase):
    def test_bind_program_stage_retention(self):
        src = csrc.unit('nxnative/dm/android/gfx_vk_exec.c')
        fn = csrc.function(src, 'static void bind_program(const p_bind_program *bp) {', 'gfx_vk_exec_pipelines.inc')
        code = (
            '#include <assert.h>\n'
            '#include <stdint.h>\n'
            '#include <string.h>\n'
            'typedef struct { uint64_t key; int stage; } vkshader_t;\n'
            'typedef struct { unsigned n; uint64_t keys[6]; } prog_t;\n'
            'typedef struct { const prog_t *prog; int stages; } p_bind_program;\n'
            'static struct { const prog_t *prog; vkshader_t *sh[6]; int prog_ok; } S;\n'
            'static vkshader_t sh_vs1 = {1, 0}, sh_vs2 = {2, 0}, sh_ps1 = {3, 1}, sh_gs1 = {4, 2}, sh_cs1 = {5, 5};\n'
            'static int g_missing_calls;\n'
            'static int prog_key(const prog_t *p, unsigned i, uint8_t out[8]) {\n'
            '    if (!p || i >= p->n) return 0;\n'
            '    memcpy(out, &p->keys[i], 8);\n'
            '    return 1;\n'
            '}\n'
            'static uint64_t key64(const uint8_t k[8]) { uint64_t v; memcpy(&v, k, 8); return v; }\n'
            'int vk_shader_stage(uint64_t key) {\n'
            '    switch (key) {\n'
            '        case 1: case 2: return 0;\n'
            '        case 3: return 1;\n'
            '        case 4: return 2;\n'
            '        case 5: return 5;\n'
            '        default: return -1;\n'
            '    }\n'
            '}\n'
            'static vkshader_t *vk_shader(uint64_t key, int st) {\n'
            '    (void)st;\n'
            '    switch (key) {\n'
            '        case 1: return &sh_vs1;\n'
            '        case 2: return &sh_vs2;\n'
            '        case 3: return &sh_ps1;\n'
            '        case 4: return &sh_gs1;\n'
            '        case 5: return &sh_cs1;\n'
            '        default: return NULL;\n'
            '    }\n'
            '}\n'
            'void vk_shader_missing(uint64_t key) { (void)key; g_missing_calls++; }\n'
            'static void shader_dump(const prog_t *p, unsigned i, uint64_t kk) { (void)p; (void)i; (void)kk; }\n'
            + fn +
            'int main(void) {\n'
            '    const prog_t p_vs1 = {1, {1}};\n'
            '    const prog_t p_ps1 = {1, {3}};\n'
            '    const prog_t p_gs1 = {1, {4}};\n'
            '    const prog_t p_vs2_only = {1, {2}};\n'
            '    const prog_t p_vs1_ps1 = {2, {1, 3}};\n'
            '    const prog_t p_cs1 = {1, {5}};\n'
            '    const prog_t p_unk = {1, {99}};\n'
            '    const prog_t p_empty = {0, {0}};\n'
            '    /* 1. Single-stage VS then PS bound with ALL_GRAPHICS_BITS (0x1f) keeps VS. */\n'
            '    memset(&S, 0, sizeof S);\n'
            '    bind_program(&(p_bind_program){&p_vs1, 0x1f});\n'
            '    assert(S.sh[0] == &sh_vs1 && S.sh[1] == NULL && S.prog_ok == 1);\n'
            '    bind_program(&(p_bind_program){&p_ps1, 0x1f});\n'
            '    assert(S.sh[0] == &sh_vs1 && S.sh[1] == &sh_ps1 && S.prog_ok == 1);\n'
            '    /* 2. Geometry-only program with 0x1f keeps VS and clears PS. */\n'
            '    bind_program(&(p_bind_program){&p_gs1, 0x1f});\n'
            '    assert(S.sh[0] == &sh_vs1 && S.sh[1] == NULL && S.sh[2] == &sh_gs1 && S.prog_ok == 1);\n'
            '    /* 3. Vertex-only depth pass with 0x1f replaces VS and clears PS. */\n'
            '    bind_program(&(p_bind_program){&p_vs1_ps1, 0x1f});\n'
            '    assert(S.sh[0] == &sh_vs1 && S.sh[1] == &sh_ps1);\n'
            '    bind_program(&(p_bind_program){&p_vs2_only, 0x1f});\n'
            '    assert(S.sh[0] == &sh_vs2 && S.sh[1] == NULL && S.prog_ok == 1);\n'
            '    /* 4. NULL program unbinds masked stages including VS. */\n'
            '    bind_program(&(p_bind_program){NULL, 0x1f});\n'
            '    assert(S.sh[0] == NULL && S.sh[1] == NULL && S.prog_ok == 0);\n'
            '    /* 5. Compute-only program with full mask clears VS and binds CS. */\n'
            '    bind_program(&(p_bind_program){&p_vs1, 0x1f});\n'
            '    bind_program(&(p_bind_program){&p_cs1, 0x3f});\n'
            '    assert(S.sh[0] == NULL && S.sh[5] == &sh_cs1 && S.prog_ok == 1);\n'
            '    /* 6. Unmapped shader does not silently reuse stale VS. */\n'
            '    memset(&S, 0, sizeof S);\n'
            '    bind_program(&(p_bind_program){&p_vs1, 0x1f});\n'
            '    bind_program(&(p_bind_program){&p_unk, 0x1f});\n'
            '    assert(S.sh[0] == NULL && S.prog_ok == 0 && g_missing_calls == 1);\n'
            '    /* 7. Empty program clears VS. */\n'
            '    memset(&S, 0, sizeof S);\n'
            '    bind_program(&(p_bind_program){&p_vs1, 0x1f});\n'
            '    bind_program(&(p_bind_program){&p_empty, 0x1f});\n'
            '    assert(S.sh[0] == NULL && S.prog_ok == 0);\n'
            '    return 0;\n'
            '}\n'
        )
        with tempfile.TemporaryDirectory(prefix='nx2a-bindprog-') as d:
            c_path = Path(d) / 'test.c'
            exe = Path(d) / ('test.exe' if sys.platform == 'win32' else 'test')
            c_path.write_text(code, encoding='utf-8')
            subprocess.run(['cc', '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror', str(c_path), '-o', str(exe)],
                           check=True, capture_output=True, text=True)
            r = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)


if __name__ == '__main__':
    unittest.main()
