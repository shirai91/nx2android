"""DM_VK_PROGRAM_PREP: the program list porter writes, and the panel's progress, which several threads report."""
from pathlib import Path
from types import SimpleNamespace
import shutil, struct, subprocess, sys, tempfile, unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT), str(ROOT / 'tests')]
import csrc  # noqa: E402
from porter import pipeline  # noqa: E402

CLS = next(c for c in vars(pipeline).values() if isinstance(c, type) and 'programs_file' in vars(c))


class ProgramPrep(unittest.TestCase):
    def files(self, d, env, option=False, source='a.bnsh#BNSH@0', **more):
        (d / 'shader_pairs.tsv').write_text('# kind: evidence\n00000000000000ff\t0000000000000002\n0000000000000001\t0000000000000003\n0000000000000001\t0000000000000003\n', encoding='utf-8')
        (d / 'shader_map.tsv').write_text('# keys\nx\t0\tvertex\t' + '0' * 15 + '1\t' + source + '\n', encoding='utf-8')
        return CLS.programs_file(SimpleNamespace(ap=SimpleNamespace(env=env), o=SimpleNamespace(prepare_shaders=option), **more, g=SimpleNamespace(table=lambda n: d / n), aw=d))

    def test_list_only_for_a_profile_that_asks(self):
        with tempfile.TemporaryDirectory() as t: self.assertEqual(self.files(Path(t), ['DM_VK_ASYNC_PIPE=0']), {})

    def test_option(self):   # --prepare-shaders: any NVN game; a game with a driver of its own has no list
        from porter import cli
        parse = lambda *a: pipeline.Options.from_args(cli._parser().parse_args(['port', 'x', *a])).prepare_shaders
        self.assertTrue(parse('--prepare-shaders')); self.assertFalse(parse())
        with tempfile.TemporaryDirectory() as t:
            self.assertIn('vk_programs.bin', self.files(Path(t), [], True)); self.assertEqual(self.files(Path(t), [], True, gl=True), {}); self.assertEqual(self.files(Path(t), [], True, vk_guest=True), {})

    def test_stand_ins_are_left_out(self):   # a vertex shader of its own has no real partner in the table
        with tempfile.TemporaryDirectory() as t:
            b = self.files(Path(t), [], True, source='/s/basic.nvn#GLSLC@0x0')['vk_programs.bin'].read_bytes()
        self.assertEqual(struct.unpack('<I2Q', b[4:]), (1, 0xff, 2))

    def test_list_is_what_the_host_reads(self):
        with tempfile.TemporaryDirectory() as t:
            b = self.files(Path(t), ['DM_VK_PROGRAM_PREP=1'])['vk_programs.bin'].read_bytes()
        src = (ROOT / 'nxnative/dm/android/gfx_vk_exec_pipelines.inc').read_text(encoding='utf-8')
        self.assertIn(f'#define PROGRAMS_MAGIC {struct.unpack("<I", b[:4])[0]:#x}u', src)
        self.assertEqual(struct.unpack('<I4Q', b[4:]), (2, 1, 3, 0xff, 2))

    @unittest.skipIf(sys.platform == 'win32', 'needs fork and mmap')
    def test_a_run_that_did_not_end(self):   # the pairs in work when the process died are left out by the next run; after five such runs no more; another list or driver begins anew
        cc = shutil.which('cc') or shutil.which('clang')
        if not cc: self.skipTest('a C compiler is needed')
        inc = (ROOT / 'nxnative/dm/android/gfx_vk_pipeline_cache.inc').read_text(encoding='utf-8')
        code = ('#include <assert.h>\n#include <fcntl.h>\n#include <stdint.h>\n#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n#include <sys/mman.h>\n#include <sys/stat.h>\n#include <sys/wait.h>\n#include <unistd.h>\n'
                'typedef struct { uint32_t driver; } pcache_header;\nstatic uint32_t g_driver = 1; static pcache_header pcache_identity(void) { return (pcache_header){g_driver}; }\nstatic char g_pcache_path[1024];\n'
                + csrc.between(inc, '#define PREP_IN_WORK 1', 'void vk_pipeline_cache_changed(void)')
                + 'static void crash(const uint8_t *list, int pair) { pid_t p = fork(); if (!p) { size_t k; uint8_t *m = vk_prep_begin(list, 100, &k); if (!m) _exit(1); m[3] = 1; m[3] = 0; m[pair] = 1; abort(); } int st; waitpid(p, &st, 0); assert(WIFSIGNALED(st)); }\n'
                  'int main(int c, char **v) { (void)c; snprintf(g_pcache_path, sizeof g_pcache_path, "%s", v[1]); uint8_t a[32] = {1}, b[32] = {2}; size_t k; uint8_t *m;\n'
                  'crash(a, 7); m = vk_prep_begin(a, 100, &k); assert(m && k == 1 && m[7] == 2 && !m[3]); m[9] = 1; m = vk_prep_begin(a, 100, &k); assert(m && k == 2 && m[7] == 2 && m[9] == 2);\n'
                  'crash(a, 11); crash(a, 12); assert(!vk_prep_begin(a, 100, &k));\n'
                  'm = vk_prep_begin(b, 100, &k); assert(m && !k && !m[7]); m[1] = 1; g_driver = 2; m = vk_prep_begin(b, 100, &k); assert(m && !k); m[1] = 1; m = vk_prep_begin(b, 50, &k); assert(m && !k);\n'
                  'm[1] = 1; vk_prep_end(); m = vk_prep_begin(b, 50, &k); assert(m && !k); g_pcache_path[0] = 0; assert(vk_prep_begin(b, 50, &k)); return 0; }\n')
        with tempfile.TemporaryDirectory() as t:
            c = Path(t) / 'm.c'; c.write_text(code, encoding='utf-8')
            r = subprocess.run([cc, '-Wall', '-Werror', str(c), '-o', str(Path(t) / 'm')], capture_output=True, text=True); self.assertEqual(r.returncode, 0, r.stderr)
            r = subprocess.run([str(Path(t) / 'm'), str(Path(t) / 'cache')], capture_output=True, text=True); self.assertEqual(r.returncode, 0, r.stderr)

    def test_late_progress_does_not_hold_the_game_again(self):
        cc = shutil.which('cc') or shutil.which('clang')
        if not cc: self.skipTest('a C compiler is needed')
        front = (ROOT / 'nxnative/dm/android/front_android.c').read_text(encoding='utf-8')
        code = ('#include <assert.h>\n#include <stdatomic.h>\n#define LOG(...) ((void)0)\nstatic void hold_sync(void) {}\nstatic void dm_overlay_redraw(void) {}\n'
                'static _Atomic int g_prep, g_prep_bg;\nstatic int prep_held(void) { return atomic_load(&g_prep) && !atomic_load(&g_prep_bg); }\n'
                + csrc.between(front, 'void dm_prep_progress(int permille)', 'static void shake_sensor(int on);')
                + 'int main(void) { assert(dm_prep_shown() == -1); dm_prep_progress(0); assert(dm_prep_shown() == 0); dm_prep_progress(500); dm_prep_progress(400); assert(dm_prep_shown() == 500);\n'
                  'dm_prep_progress(-1); dm_prep_progress(999); assert(dm_prep_shown() == -1 && dm_prep_background());\n'
                  'dm_prep_progress(0); prep_later(); assert(dm_prep_shown() == -1 && dm_prep_background()); return 0; }\n')
        with tempfile.TemporaryDirectory() as t:
            c = Path(t) / 'p.c'; c.write_text(code, encoding='utf-8')
            r = subprocess.run([cc, '-std=c11', str(c), '-o', str(Path(t) / 'p')], capture_output=True, text=True); self.assertEqual(r.returncode, 0, r.stderr)
            self.assertEqual(subprocess.run([str(Path(t) / 'p')]).returncode, 0)


if __name__ == '__main__':
    unittest.main()
