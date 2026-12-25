"""The table of sparse virtual pools (gfx/nvn/hle_nvn.c g_vp): kept by address, so that an address finds its pool by a binary search. Checked against a walk of every pool."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import csrc   # noqa: E402

SRC = 'nxnative/dm/gfx/nvn/hle_nvn.c'
HARNESS = r'''
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
enum { NVRUN = 4, N = 600, UNIT = 0x10000 };
struct vpool { uint8_t *base; uint64_t len; int nrun; struct { uint64_t lo, hi; } run[NVRUN]; };
typedef struct { struct vpool *vp; } pool_t;
static struct vpool **g_vp; static int g_nvp; static _Atomic int g_vp_count; static pthread_mutex_t g_vp_mu = PTHREAD_MUTEX_INITIALIZER;
static int vpool_any(void) { return atomic_load(&g_vp_count) != 0; }
AFTER
static void add(pool_t *o, struct vpool *v) { void *a = v->base; INSERT }
static void del(pool_t *o) { struct vpool *v = o->vp; REMOVE o->vp = NULL; }
READABLE
ADDRESS
static struct vpool all[N]; static pool_t pool[N];
static struct vpool *walk(uint64_t a, uint64_t n) {
    for (int i = 0; i < N; i++) if (pool[i].vp) { uint64_t b = (uint64_t)(uintptr_t)all[i].base; if (a >= b && a - b < all[i].len && n <= all[i].len - (a - b)) return &all[i]; }
    return NULL;
}
static int walk_readable(uint64_t a, uint64_t n) {
    struct vpool *v = walk(a, 0); if (!v) return 1;
    uint64_t o = a - (uint64_t)(uintptr_t)v->base;
    for (int r = 0; r < v->nrun; r++) if (o >= v->run[r].lo && o + n <= v->run[r].hi) return 1;
    return 0;
}
int main(void) {
    g_vp = calloc(N, sizeof *g_vp); srand(5);
    if (vpool_address(UNIT, 1) || !nvn_host_readable(UNIT, 1)) { printf("an empty table found a pool\n"); return 1; }
    for (int i = 0; i < N; i++) {   // 1 to 4 units each, some of them side by side, the first two units mapped
        all[i].base = (uint8_t *)(uintptr_t)(UNIT * (uint64_t)(4 * i + 8)); all[i].len = UNIT * (uint64_t)(1 + i % 4);
        all[i].nrun = 1; all[i].run[0].lo = 0; all[i].run[0].hi = all[i].len < 2 * UNIT ? all[i].len : 2 * UNIT;
    }
    for (int step = 0; step < 20000; step++) {
        int i = rand() % N; if (pool[i].vp) del(&pool[i]); else add(&pool[i], &all[i]);
        int live = 0; for (int k = 0; k < N; k++) live += pool[k].vp != NULL;
        if (live != g_nvp || live != atomic_load(&g_vp_count)) { printf("step %d: %d pools, table %d\n", step, live, g_nvp); return 1; }
        for (int k = 1; k < g_nvp; k++) if (g_vp[k - 1]->base >= g_vp[k]->base) { printf("step %d: out of order at %d\n", step, k); return 1; }
        for (int q = 0; q < 8; q++) {
            uint64_t a = UNIT * (uint64_t)(rand() % (4 * N + 16)) + (q & 1 ? 0 : (uint64_t)(rand() % UNIT)), n = 1 + (uint64_t)(rand() % (3 * UNIT));
            if (vpool_address(a, n) != walk(a, n) || nvn_host_readable(a, n) != walk_readable(a, n)) { printf("step %d: %#llx+%#llx differs\n", step, (unsigned long long)a, (unsigned long long)n); return 1; }
        }
    }
    return 0;
}
'''


class VpoolLookup(unittest.TestCase):
    @unittest.skipUnless(shutil.which('cc'), 'a host C compiler is required')
    def test_same_as_a_walk(self):
        src = csrc.read(SRC)
        parts = {
            'AFTER': csrc.function(src, 'static int vpool_after(uint64_t a) {', SRC),
            'INSERT': csrc.between(src, 'int at = vpool_after(', '\n    o->vmode = ', SRC),
            'REMOVE': csrc.between(src, 'int i = vpool_after(', '    free(v->pt); free(v); o->vp = NULL;', SRC),
            'READABLE': csrc.function(src, 'int nvn_host_readable(uint64_t a, uint64_t n) {', SRC),
            'ADDRESS': csrc.function(src, 'static struct vpool *vpool_address(uint64_t a, uint64_t n) {', SRC),
        }
        text = HARNESS
        for k, v in parts.items(): text = text.replace(k, v, 1)
        with tempfile.TemporaryDirectory(prefix='nx2a-vpool-') as tmp:
            c, exe = Path(tmp) / 'check.c', Path(tmp) / 'check.exe'
            c.write_text(text, encoding='utf-8')
            subprocess.run(['cc', '-std=gnu11', '-O1', '-Wall', '-Wextra', str(c), '-o', str(exe), '-lpthread'], check=True)
            r = subprocess.run([str(exe)], capture_output=True, text=True, encoding='utf-8', errors='replace', timeout=60)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


if __name__ == '__main__':
    unittest.main()
