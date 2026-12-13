"""Exercise the production descriptor pool table, recycling, grace window, and memory-pool teardown."""
from pathlib import Path
import shutil, subprocess, tempfile, unittest

ROOT = Path(__file__).resolve().parents[1]
NVN = ROOT / 'nxnative/dm/gfx/nvn'


def production():
    source = (NVN / 'hle_nvn.c').read_text(encoding='utf-8')
    obj = (NVN / 'nvn_obj.h').read_text(encoding='utf-8')
    types = '\n'.join(line for line in obj.splitlines() if any('} ' + name + ';' in line for name in ('pool_t', 'dpool_t')))
    start = source.index('enum { NDPOOL =')
    fin = source.index('NVN(nvnSamplerPoolFinalize,')
    end = source.index('\n', fin) + 1
    body = source[start:end].replace('\nNVN(nvnTexturePoolRegisterTexture,', '\n#if 0\nNVN(nvnTexturePoolRegisterTexture,')
    body = body.replace('\nNVN(nvnSamplerPoolInitialize,', '\n#endif\nNVN(nvnSamplerPoolInitialize,')
    return '''#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "nvn_protos.h"
#define FITS(T, H) _Static_assert(sizeof(T) <= sizeof(H), #T " exceeds NVN ABI")
#define OLOG(...) ((void)0)
static int red_logs;
static int tex_pool_n_last;
static void test_log(const char *fmt, ...) {
    if (strstr(fmt, "[RED]")) red_logs++;
}
#define LOG(...) test_log(__VA_ARGS__)
static void mtl_set_tex_pool_n(int n) { tex_pool_n_last = n; }
#define NVN(name,ret,...) static ret h_##name(__VA_ARGS__); static NVNT_##name entry_##name=h_##name; static ret h_##name(__VA_ARGS__)
''' + types + '\n' + body + '''
static void advance_submits(unsigned count) {
    atomic_fetch_add(&g_dpool_submits, count);
}

int main(void) {
    NVNmemoryPool memA = {0}, memB = {0};

    /* 1. Initial numbering and 256-entry alignment */
    NVNtexturePool t0 = {0}, t1 = {0};
    assert(entry_nvnTexturePoolInitialize(&t0, &memA, 0, 272));
    assert(nvn_dpool_base(&t0, 1) == 0);
    assert(tex_pool_n_last == 512);
    assert(entry_nvnTexturePoolInitialize(&t1, &memB, 0, 128));
    assert(nvn_dpool_base(&t1, 1) == 512);
    assert(tex_pool_n_last == 768);
    assert(red_logs == 0);

    /* 2. Grace window: dead pool keeps its base for DPOOL_DEAD_SUBMITS submissions */
    entry_nvnTexturePoolFinalize(&t0);
    assert(nvn_dpool_base(&t0, 1) == 0);
    advance_submits(DPOOL_DEAD_SUBMITS - 1);
    assert(nvn_dpool_base(&t0, 1) == 0);

    NVNtexturePool t_early = {0};
    assert(entry_nvnTexturePoolInitialize(&t_early, &memB, 0, 200));
    assert(nvn_dpool_base(&t_early, 1) == 768);

    advance_submits(1);   /* now DPOOL_DEAD_SUBMITS have passed since t0 finalize */

    /* A larger pool (600 > 512) must not steal t0's 512-entry slot */
    NVNtexturePool t_big = {0};
    assert(entry_nvnTexturePoolInitialize(&t_big, &memB, 0, 600));
    assert(nvn_dpool_base(&t_big, 1) == 1024);

    /* A pool fitting t0's 512-entry range reuses slot 0 cleanly */
    NVNtexturePool t_fit = {0};
    assert(entry_nvnTexturePoolInitialize(&t_fit, &memB, 0, 400));
    assert(nvn_dpool_base(&t_fit, 1) == 0);

    /* 3. Memory-pool teardown drops both texture and sampler pools backed by memA */
    NVNtexturePool t_memA = {0};
    NVNsamplerPool s_memA = {0}, s_memB = {0};
    assert(entry_nvnTexturePoolInitialize(&t_memA, &memA, 0, 100));
    int t_memA_base = nvn_dpool_base(&t_memA, 1);
    assert(t_memA_base == 1792);
    assert(entry_nvnSamplerPoolInitialize(&s_memA, &memA, 0, 100));
    assert(nvn_dpool_base(&s_memA, 0) == 0);
    assert(entry_nvnSamplerPoolInitialize(&s_memB, &memB, 0, 100));
    assert(nvn_dpool_base(&s_memB, 0) == 256);

    dpool_drop_mem_all(&memA);
    assert(nvn_dpool_base(&t_memA, 1) == t_memA_base);
    assert(nvn_dpool_base(&s_memA, 0) == 0);
    advance_submits(DPOOL_DEAD_SUBMITS);

    NVNtexturePool t_reused_memA = {0};
    NVNsamplerPool s_reused_memA = {0};
    assert(entry_nvnTexturePoolInitialize(&t_reused_memA, &memB, 0, 100));
    assert(nvn_dpool_base(&t_reused_memA, 1) == t_memA_base);
    assert(entry_nvnSamplerPoolInitialize(&s_reused_memA, &memB, 0, 100));
    assert(nvn_dpool_base(&s_reused_memA, 0) == 0);
    assert(nvn_dpool_base(&s_memB, 0) == 256);

    /* 4. Same-object address reuse before DPOOL_DEAD_SUBMITS gets a new slot and protects old range */
    entry_nvnTexturePoolFinalize(&t_fit);
    assert(entry_nvnTexturePoolInitialize(&t_fit, &memB, 0, 200));
    int t_fit_new_base = nvn_dpool_base(&t_fit, 1);
    assert(t_fit_new_base != 0);
    assert(t_fit_new_base == 2048);

    advance_submits(DPOOL_DEAD_SUBMITS);
    NVNtexturePool t_reclaim_zero = {0};
    assert(entry_nvnTexturePoolInitialize(&t_reclaim_zero, &memB, 0, 200));
    assert(nvn_dpool_base(&t_reclaim_zero, 1) == 0);

    /* 5. Fill all NDPOOL live slots without eviction; 1025th live pool logs [RED] and keeps live pools intact */
    entry_nvnSamplerPoolFinalize(&s_memB);
    entry_nvnSamplerPoolFinalize(&s_reused_memA);
    advance_submits(DPOOL_DEAD_SUBMITS);

    static NVNsamplerPool live[NDPOOL];
    for (int i = 0; i < NDPOOL; i++) {
        assert(entry_nvnSamplerPoolInitialize(&live[i], &memB, 0, 16));
        assert(nvn_dpool_base(&live[i], 0) == i * 256);
    }
    assert(red_logs == 0);
    NVNsamplerPool overflow = {0};
    assert(entry_nvnSamplerPoolInitialize(&overflow, &memB, 0, 16));
    assert(red_logs == 1);
    for (int i = 0; i < NDPOOL; i++) {
        assert(nvn_dpool_base(&live[i], 0) == i * 256);
    }

    puts("NVN descriptor pools: PASS");
    return 0;
}
'''


@unittest.skipUnless(shutil.which('cc'), 'host C compiler required; the same fixture can run on Android with the NDK')
class NvnDescriptorPools(unittest.TestCase):
    def test_recycling_grace_window_and_teardown(self):
        with tempfile.TemporaryDirectory() as td:
            src = Path(td) / 'dpool.c'
            exe = Path(td) / 'dpool'
            src.write_text(production(), encoding='utf-8')
            subprocess.run(
                ['cc', '-std=gnu11', '-O2', '-Wall', '-Wextra', '-Werror', '-pthread', '-I' + str(NVN), '-I' + str(NVN / 'include'), str(src), '-o', str(exe)],
                check=True, capture_output=True, text=True,
            )
            self.assertIn('PASS', subprocess.check_output([str(exe)], text=True))


if __name__ == '__main__':
    unittest.main()
