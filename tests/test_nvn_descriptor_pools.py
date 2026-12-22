"""Exercise the production descriptor pool table, replay-gated recycling, same-pointer revival, range clearing, and memory-pool teardown."""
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
static int async_on;
static uint64_t mock_queued, mock_done;
static int clear_tex_calls, clear_tex_base, clear_tex_n;
static int clear_samp_calls, clear_samp_base, clear_samp_n;
static void test_log(const char *fmt, ...) {
    if (strstr(fmt, "[RED]")) red_logs++;
}
#define LOG(...) test_log(__VA_ARGS__)
static void mtl_set_tex_pool_n(int n) { tex_pool_n_last = n; }
static uint64_t nvn_jobs_queued(void) { return async_on ? mock_queued : 0; }
static uint64_t nvn_jobs_done(void) { return async_on ? mock_done : 0; }
static void mtl_clear_tex_range(int base, int n) {
    clear_tex_calls++; clear_tex_base = base; clear_tex_n = n;
}
static void mtl_clear_samp_range(int base, int n) {
    clear_samp_calls++; clear_samp_base = base; clear_samp_n = n;
}
#define NVN(name,ret,...) static ret h_##name(__VA_ARGS__); static NVNT_##name entry_##name=h_##name; static ret h_##name(__VA_ARGS__)
''' + types + '\n' + body + '''
int main(void) {
    NVNmemoryPool memA = {0}, memB = {0};

    /* 1. Initial numbering and 256-entry alignment */
    async_on = 0; mock_queued = 0; mock_done = 0;
    NVNtexturePool t0 = {0}, t1 = {0};
    assert(entry_nvnTexturePoolInitialize(&t0, &memA, 0, 272));
    assert(nvn_dpool_base(&t0, 1) == 0);
    assert(tex_pool_n_last == 512);
    assert(entry_nvnTexturePoolInitialize(&t1, &memB, 0, 128));
    assert(nvn_dpool_base(&t1, 1) == 512);
    assert(tex_pool_n_last == 768);
    assert(red_logs == 0);
    assert(clear_tex_calls == 0);

    /* 2. Synchronous mode (async = 0): same-address same-(mem,off) revive preserves registrations; new owner clears */
    entry_nvnTexturePoolFinalize(&t0);
    assert(nvn_dpool_base(&t0, 1) == 0);
    assert(entry_nvnTexturePoolInitialize(&t0, &memA, 0, 272));
    assert(nvn_dpool_base(&t0, 1) == 0);
    assert(clear_tex_calls == 0);
    entry_nvnTexturePoolFinalize(&t0);
    assert(nvn_dpool_base(&t0, 1) == 0);
    NVNtexturePool t_sync = {0};
    assert(entry_nvnTexturePoolInitialize(&t_sync, &memB, 0, 300));
    assert(nvn_dpool_base(&t_sync, 1) == 0);
    assert(clear_tex_calls == 1 && clear_tex_base == 0 && clear_tex_n == 512);
    assert(tex_pool_n_last == 768);

    /* 3. Asynchronous mode: >20 queued jobs behind replay keep finalized slot protected until replay reaches dead_job */
    async_on = 1;
    mock_queued = 100; mock_done = 80;
    entry_nvnTexturePoolFinalize(&t_sync);
    mock_queued = 125; /* 25 submissions queued after finalize, replay still at 80 (< 100) */

    NVNtexturePool t_early = {0};
    assert(entry_nvnTexturePoolInitialize(&t_early, &memB, 0, 200));
    assert(nvn_dpool_base(&t_early, 1) == 768);
    assert(nvn_dpool_base(&t_sync, 1) == 0); /* queued jobs before finalize still resolve old base */
    assert(clear_tex_calls == 1);

    mock_done = 100; /* replay finished job 100 */
    /* Oversized pool (600 > 512) must not steal t_sync's 512-entry slot */
    NVNtexturePool t_big = {0};
    assert(entry_nvnTexturePoolInitialize(&t_big, &memB, 0, 600));
    assert(nvn_dpool_base(&t_big, 1) == 1024);
    assert(clear_tex_calls == 1);

    /* Smallest-fit reuse: let both a 768-entry slot and a 256-entry slot expire, then request 200 */
    NVNtexturePool t_256 = {0};
    assert(entry_nvnTexturePoolInitialize(&t_256, &memB, 0, 200));
    int base_t_256 = nvn_dpool_base(&t_256, 1); /* allocates at 1792 since t_sync(512) is free */
    assert(base_t_256 == 0); /* wait: t_sync(512) was smallest free fitting 200 */
    assert(clear_tex_calls == 2 && clear_tex_base == 0 && clear_tex_n == 512);

    /* Verify smallest-fit prefers 256 over 768 when both are dead and ready */
    mock_queued = 130;
    entry_nvnTexturePoolFinalize(&t_big);   /* 768 entries at base 1024 */
    entry_nvnTexturePoolFinalize(&t_early); /* 256 entries at base 768 */
    mock_done = 130;
    NVNtexturePool t_fit_small = {0};
    assert(entry_nvnTexturePoolInitialize(&t_fit_small, &memB, 0, 128));
    assert(nvn_dpool_base(&t_fit_small, 1) == 768);
    assert(clear_tex_calls == 3 && clear_tex_base == 768 && clear_tex_n == 256);

    /* 4. Same-object address reuse under async replay */
    /* 4a. Fitting size while queued jobs are still in flight (done < dead_job): revives in place, keeps base, does NOT clear */
    mock_queued = 140;
    entry_nvnTexturePoolFinalize(&t_fit_small); /* dead_job = 140, base = 768, n = 256 */
    int clears_before_4a = clear_tex_calls;
    assert(entry_nvnTexturePoolInitialize(&t_fit_small, &memB, 0, 200));
    assert(nvn_dpool_base(&t_fit_small, 1) == 768);
    assert(clear_tex_calls == clears_before_4a);

    /* 4b. Oversized at same pointer while live or in flight: detaches pointer, allocates new range, protects old until done >= dead_job */
    mock_queued = 150;
    entry_nvnTexturePoolFinalize(&t_fit_small); /* dead_job = 150, base = 768, n = 256 */
    assert(entry_nvnTexturePoolInitialize(&t_fit_small, &memB, 0, 400));
    assert(nvn_dpool_base(&t_fit_small, 1) == 1024); /* reuses t_big's 768-slot at 1024 */
    assert(clear_tex_calls == clears_before_4a + 1 && clear_tex_base == 1024 && clear_tex_n == 768);

    /* Old 256-entry slot (768) must stay protected until mock_done >= 150 */
    NVNtexturePool t_probe = {0};
    assert(entry_nvnTexturePoolInitialize(&t_probe, &memB, 0, 100));
    assert(nvn_dpool_base(&t_probe, 1) == 1792);
    mock_done = 150;
    NVNtexturePool t_reclaim = {0};
    assert(entry_nvnTexturePoolInitialize(&t_reclaim, &memB, 0, 100));
    assert(nvn_dpool_base(&t_reclaim, 1) == 768);
    assert(clear_tex_base == 768 && clear_tex_n == 256);

    /* 4c. Same-address reuse after replay finished (done >= dead_job): same (mem,off) keeps registrations */
    mock_queued = 160;
    entry_nvnTexturePoolFinalize(&t_reclaim); /* dead_job = 160, base = 768, n = 256, memB, off 0 */
    mock_done = 160;
    int clears_before_4c = clear_tex_calls;
    assert(entry_nvnTexturePoolInitialize(&t_reclaim, &memB, 0, 128));
    assert(nvn_dpool_base(&t_reclaim, 1) == 768);
    assert(clear_tex_calls == clears_before_4c);

    /* 4d. Same-address reuse after replay finished with changed offset: keeps base and clears range */
    mock_queued = 170;
    entry_nvnTexturePoolFinalize(&t_reclaim); /* dead_job = 170, memB, off 0 */
    mock_done = 170;
    assert(entry_nvnTexturePoolInitialize(&t_reclaim, &memB, 4096, 128));
    assert(nvn_dpool_base(&t_reclaim, 1) == 768);
    assert(clear_tex_calls == clears_before_4c + 1 && clear_tex_base == 768 && clear_tex_n == 256);

    /* 4e. Same-address reuse after replay finished with changed memory pool: keeps base and clears range */
    mock_queued = 180;
    entry_nvnTexturePoolFinalize(&t_reclaim); /* dead_job = 180, memB, off 4096 */
    mock_done = 180;
    assert(entry_nvnTexturePoolInitialize(&t_reclaim, &memA, 4096, 128));
    assert(nvn_dpool_base(&t_reclaim, 1) == 768);
    assert(clear_tex_calls == clears_before_4c + 2 && clear_tex_base == 768 && clear_tex_n == 256);

    /* 4f. Same-address reuse with changed memory pool while dead_job is still in flight: keeps base and does NOT clear */
    mock_queued = 190;
    entry_nvnTexturePoolFinalize(&t_reclaim); /* dead_job = 190, memA, off 4096 */
    assert(entry_nvnTexturePoolInitialize(&t_reclaim, &memB, 0, 128));
    assert(nvn_dpool_base(&t_reclaim, 1) == 768);
    assert(clear_tex_calls == clears_before_4c + 2);

    /* 5. Memory-pool teardown drops both texture and sampler pools backed by memA, gated by done >= dead_job */
    NVNtexturePool t_memA = {0};
    NVNsamplerPool s_memA = {0}, s_memB = {0};
    assert(entry_nvnTexturePoolInitialize(&t_memA, &memA, 0, 100));
    int t_memA_base = nvn_dpool_base(&t_memA, 1);
    assert(t_memA_base == 2048);
    assert(entry_nvnSamplerPoolInitialize(&s_memA, &memA, 0, 100));
    assert(nvn_dpool_base(&s_memA, 0) == 0);
    assert(entry_nvnSamplerPoolInitialize(&s_memB, &memB, 0, 100));
    assert(nvn_dpool_base(&s_memB, 0) == 256);

    mock_queued = 200;
    dpool_drop_mem_all(&memA); /* dead_job = 200 */
    assert(nvn_dpool_base(&t_memA, 1) == t_memA_base);
    assert(nvn_dpool_base(&s_memA, 0) == 0);

    NVNsamplerPool s_early = {0};
    assert(entry_nvnSamplerPoolInitialize(&s_early, &memB, 0, 100));
    assert(nvn_dpool_base(&s_early, 0) == 512);
    assert(clear_samp_calls == 0);

    mock_done = 200;
    NVNtexturePool t_reused_memA = {0};
    NVNsamplerPool s_reused_memA = {0};
    assert(entry_nvnTexturePoolInitialize(&t_reused_memA, &memB, 0, 100));
    assert(nvn_dpool_base(&t_reused_memA, 1) == t_memA_base);
    assert(clear_tex_base == t_memA_base && clear_tex_n == 256);
    assert(entry_nvnSamplerPoolInitialize(&s_reused_memA, &memB, 0, 100));
    assert(nvn_dpool_base(&s_reused_memA, 0) == 0);
    assert(clear_samp_calls == 1 && clear_samp_base == 0 && clear_samp_n == 256);
    assert(nvn_dpool_base(&s_memB, 0) == 256);

    /* 6. Fill all NDPOOL live slots without eviction; 1025th live pool logs [RED] and keeps live pools intact */
    mock_queued = 210;
    entry_nvnSamplerPoolFinalize(&s_memB);
    entry_nvnSamplerPoolFinalize(&s_early);
    entry_nvnSamplerPoolFinalize(&s_reused_memA);
    mock_done = 210;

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
