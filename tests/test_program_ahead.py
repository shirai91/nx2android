"""DM_VK_PROGRAM_AHEAD (gfx_vk_exec_pipelines.inc): programs compiled from the moment the game sets them. The queue as it is, with stand-ins for the compile: each pair
is built once, by a thread or left to the replay thread; a draw that meets a pair in work waits until it is done, and one whose pair was never set goes on at once."""
from pathlib import Path
import shutil, subprocess, sys, tempfile, unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT), str(ROOT / 'tests')]
import csrc  # noqa: E402

HEAD = r'''
#define _GNU_SOURCE
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/resource.h>
#include "nvn_hmap.h"
#define VKLOG(...) ((void)0)
#define pthread_setname_np(...) ((void)0)
#define setpriority(...) ((void)0)
static uint64_t tick(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000000000ull + t.tv_nsec; }
static uint64_t key64(const uint8_t k[8]) { uint64_t v = 0; for (int i = 0; i < 8; i++) v = v << 8 | k[i]; return v; }
static struct { void *pcache; } V = {(void *)1};
typedef int VkFormat; typedef struct { uint64_t key[3]; uint32_t nattr; struct { uint32_t loc, fmt; } attr[16]; } pkey;
typedef struct { uint32_t local[3]; } vkshader_t; typedef struct { uint32_t fmt; } va_st;   // here a format is its kind: 1 signed, 2 unsigned, 3 float
static vkshader_t g_v = {{3, 1, 2}}; static vkshader_t *vk_shader(uint64_t k, int st) { (void)k; (void)st; return &g_v; }   // input 0 is declared signed, 1 unsigned
static int vertex_integer_kind(VkFormat f) { return f == 3 ? 0 : f; } static VkFormat vertex_format(int f, int i, int s) { (void)i; (void)s; return f; }
typedef struct { int x; } NVNcommandBuffer; typedef struct { uint32_t nstage; uint64_t serial; } prog_t;
void (*g_nvn_on_program)(const uint8_t (*)[8], int); void (*g_nvn_on_bind)(const NVNcommandBuffer *, const prog_t *, int); void (*g_nvn_on_vattr)(const NVNcommandBuffer *, int, const uint32_t *); void (*g_nvn_on_draw)(const NVNcommandBuffer *);
int vk_shader_stage(uint64_t key) { return key >= 3000 ? -1 : key >= 2000 ? 1 : key >= 1000 ? 0 : 2; }   // 1000..: vertex, 2000..: fragment, below: geometry, 3000..: not in the bundle
static uint64_t g_keys[20][2];   // by serial: the stages' keys, 0 = not keyed yet
int prog_key_known(uint64_t serial, unsigned st, uint8_t k[8]) { uint64_t v = g_keys[serial][st]; for (int i = 0; i < 8; i++) k[i] = v >> (56 - 8 * i); return v != 0; }
static _Atomic int built[1000], started, hold;
static _Atomic uint32_t flips[1000]; static _Atomic int depth_only;
static void program_build(uint64_t vs, uint64_t fs, uint32_t flip) { if (!fs) { depth_only++; return; } assert(fs == vs + 1000); if (flip) { flips[vs - 1000] = flip; return; } started++; while (hold) usleep(100); usleep(200); built[vs - 1000]++; }
'''
MAIN = r'''
static void set(uint64_t a, uint64_t b) { uint8_t k[6][8] = {{0}}; for (int i = 0; i < 8; i++) { k[0][i] = a >> (56 - 8 * i); k[1][i] = b >> (56 - 8 * i); } g_nvn_on_program(k, 2); }
static void take(uint64_t vs) { pkey k = {{vs, vs + 1000, 0}, 0, {{0}}}; program_ahead_take(&k); }
static void *let_go(void *a) { (void)a; usleep(50000); hold = 0; return NULL; }
int main(int argc, char **argv) {
    vk_program_ahead_init(); (void)argv; if (argc > 1) { assert(!g_nvn_on_program && !g_nvn_on_bind && !g_nvn_on_draw); program_ahead_start(); take(1000); return 0; }   // the switch is off: nothing is queued, a draw goes on
    set(1000, 2000); set(1000, 2000); set(2001, 1001); set(5, 2002); set(1003, 3003);   // twice; the stages the other way round; geometry; not in the bundle
    assert(g_pa_n == 2);
    take(1000); hold = 1; program_ahead_start(); while (!started) usleep(100);   // 1000 was still queued: the draw builds it, no thread does
    assert(started == 1 && !built[0]);
    pthread_t t; pthread_create(&t, NULL, let_go, NULL); take(1001); assert(built[1] == 1); pthread_join(t, NULL);   // in work: the draw waited for it
    take(1500);   // never set
    for (int i = 10; i < 900; i++) set(1000 + i, 2000 + i);
    for (int i = 899; i >= 10; i--) take(1000 + i);
    for (int w = 0; w < 5000 && g_pa_built + g_pa_taken < 892; w++) usleep(1000);
    assert(g_pa_built + g_pa_taken == 892 && !built[0]); int n = 0; for (int i = 0; i < 1000; i++) { assert(built[i] <= 1); n += built[i]; } assert(n == (int)g_pa_built);
    set(1950, 2950); for (int w = 0; w < 5000 && !built[950]; w++) usleep(1000); assert(built[950] == 1);   // and again after the queue was empty
    // stages set as programs of their own: the pair counts when it is drawn, not while only half of it is bound
    NVNcommandBuffer c1, c2; prog_t p[8]; for (int i = 1; i < 8; i++) p[i] = (prog_t){1, i};
    g_keys[1][0] = 1901; g_keys[2][0] = 2901; g_keys[3][0] = 1902; g_keys[4][0] = 2902; g_keys[5][0] = 7; g_keys[7][0] = 2903;   // 5: a geometry shader; 6: not keyed yet
#define N() (pthread_mutex_lock(&g_pa_mu), n = (int)g_pa_seen.n, pthread_mutex_unlock(&g_pa_mu), n)
    int n0 = N(); g_nvn_on_bind(&c1, &p[1], 1); g_nvn_on_draw(&c1); assert(N() == n0);   // no fragment stage yet
    g_nvn_on_bind(&c1, &p[2], 2); g_nvn_on_draw(&c1); g_nvn_on_draw(&c1); assert(N() == n0 + 1);
    g_nvn_on_bind(&c1, &p[3], 1); g_nvn_on_bind(&c1, &p[4], 2); g_nvn_on_draw(&c1); assert(N() == n0 + 2);   // 1902 + 2901 was never drawn
    g_nvn_on_bind(&c2, &p[2], 2); g_nvn_on_draw(&c2); assert(N() == n0 + 2);   // another command buffer has no vertex stage yet
    g_nvn_on_bind(&c1, &p[3], 1); g_nvn_on_bind(&c1, &p[7], 2); g_nvn_on_bind(&c1, &p[5], 4); g_nvn_on_draw(&c1); assert(N() == n0 + 2);   // with a geometry stage: left to the draw
    uint32_t va[2] = {2, 1}; g_nvn_on_bind(&c1, NULL, 4); g_nvn_on_bind(&c1, &p[1], 1); g_nvn_on_bind(&c1, &p[2], 2); g_nvn_on_vattr(&c1, 2, va); g_nvn_on_draw(&c1); assert(N() == n0 + 3);   // both inputs with the other sign
    for (int w = 0; w < 5000 && !flips[901]; w++) usleep(1000); assert(flips[901] == 3);
    pkey fk = {{1901, 2901, 0}, 2, {{0, 2}, {1, 1}}}; program_ahead_take(&fk); assert(g_pa_seen.n == (uint32_t)n0 + 3);   // the draw's own key names the same variant
    va[0] = 1; va[1] = 2; g_nvn_on_vattr(&c1, 2, va); g_nvn_on_draw(&c1); assert(N() == n0 + 3);   // as declared: known already
    g_nvn_on_bind(&c1, NULL, 2); g_nvn_on_draw(&c1); assert(N() == n0 + 4); for (int w = 0; w < 5000 && !depth_only; w++) usleep(1000); assert(depth_only == 1);   // no fragment stage: a depth pass
    g_nvn_on_bind(&c1, NULL, 4); g_nvn_on_bind(&c1, &p[6], 1); g_nvn_on_draw(&c1); assert(N() == n0 + 4);   // not keyed: nothing
    for (int w = 0; w < 5000 && !(built[901] && built[902]); w++) usleep(1000); assert(built[901] == 1 && built[902] == 1);
    return 0;
}
'''


class ProgramAhead(unittest.TestCase):
    def test_queue(self):
        cc = shutil.which('cc') or shutil.which('clang')
        if not cc or sys.platform == 'win32': self.skipTest('a POSIX C compiler is needed')
        src = (ROOT / 'nxnative/dm/android/gfx_vk_exec_pipelines.inc').read_text(encoding='utf-8')
        code = HEAD + csrc.between(src, 'enum { PA_QUEUED = 1', '// ---- what each thread is building, for the crash dump') + MAIN
        with tempfile.TemporaryDirectory() as t:
            c, x = Path(t) / 'a.c', Path(t) / 'a'; c.write_text(code, encoding='utf-8')
            r = subprocess.run([cc, '-std=gnu11', '-pthread', '-I', str(ROOT / 'nxnative/dm/gfx/nvn'), str(c), '-o', str(x)], capture_output=True, text=True); self.assertEqual(r.returncode, 0, r.stderr)
            for env, arg in (({'DM_VK_PROGRAM_AHEAD': '1'}, []), ({}, ['off'])):
                r = subprocess.run([str(x), *arg], env=env, capture_output=True, text=True, timeout=60); self.assertEqual(r.returncode, 0, r.stderr)


if __name__ == '__main__':
    unittest.main()
