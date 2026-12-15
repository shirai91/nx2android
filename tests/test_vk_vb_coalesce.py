"""gfx_vk_exec_draws.inc prepare_draw binds a draw's vertex buffers with one vkCmdBindVertexBuffers per run of consecutive bindings (DM_VK_VB_COALESCE,
default 1) instead of one per binding. Its vertex buffer loop is compiled from the source and driven with random draws, with and without the vb_rebind
quirk (every binding at every draw) and with coalescing on and off (a live switch: the coalesced runs turn it off for one draw in 16): no binding is
bound twice in a draw, the quirk still binds every binding of the draw, calls equal the runs (or the bindings with coalescing off), the counters of the
"replay per frame" line match, every binding holds its buffer after the draw, and the coalesced run binds the same bindings draw by draw as the
uncoalesced one, also when the key's bindings are out of order."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import csrc  # noqa: E402

HARNESS = r'''
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
static int reds;
#define VKRED_ONCE(id, ...) ((void)(id), reds++)
static struct { struct { uint64_t address, size; } vbuf[16]; } S;
static struct { VkBuffer vb[17]; VkDeviceSize vo[17]; } g_bc;
static int fresh_next, g_var_now, g_x_nobcm, g_vb_coalesce, rebind;
static uint64_t g_vb_calls, g_vb_binds;
enum { BCM_VB = 8, VQ_VB_REBIND = 1 };
typedef struct { uint64_t hi, end; } vkpool_t;
static VkBuffer gpu_vb[17]; static VkDeviceSize gpu_vo[17]; static uint64_t calls, binds; static uint32_t bound;   // the command buffer's bindings; bound: this draw's
static int bc_fresh(void) { if (fresh_next) { fresh_next = 0; memset(&g_bc, 0, sizeof g_bc); memset(gpu_vb, 0, sizeof gpu_vb); memset(gpu_vo, 0, sizeof gpu_vo); return 1; } return 0; }
static int dbg_draw(void) { return 0; }
static int vk_quirk(int q) { return q == VQ_VB_REBIND && rebind; }
static const void *nvn_sparse_address_pool(uint64_t a, uint64_t n) { (void)a; (void)n; return NULL; }
static vkpool_t *vk_pool_of(uint64_t a, uint64_t n) { (void)a; (void)n; return NULL; }
static void vk_cross(int k, uint64_t a, uint64_t n, const vkpool_t *p) { (void)k; (void)a; (void)n; (void)p; }
#define DEFAULTS ((VkBuffer)(uintptr_t)0xdef)
#define ZEROS ((VkBuffer)(uintptr_t)0x2e0)
static VkBuffer vk_default_attribute_buffer(void) { return DEFAULTS; }
static VkBuffer vk_zero_buffer(void) { return ZEROS; }
static VkBuffer buf_of(uint64_t a) { return (VkBuffer)(uintptr_t)(0x10000 + (a >> 12)); }
static int vk_buf_at(uint64_t a, uint64_t n, VkBuffer *b, VkDeviceSize *o) { (void)n; *b = buf_of(a); *o = a & 0xfff; return 1; }
static void vkCmdBindVertexBuffers(VkCommandBuffer cb, uint32_t first, uint32_t n, const VkBuffer *b, const VkDeviceSize *o) {
    (void)cb; assert(n >= 1 && (g_vb_coalesce || n == 1) && first + n <= 17); calls++;
    for (uint32_t j = 0; j < n; j++) { assert(!(bound >> (first + j) & 1)); bound |= 1u << (first + j); gpu_vb[first + j] = b[j]; gpu_vo[first + j] = o[j]; binds++; }
}
typedef struct { uint32_t nbind; struct { uint32_t binding, stride, rate, divisor; } bind[17]; } key;
static VkBuffer xvb[16]; static VkDeviceSize xvo[16];
static uint64_t trace;   // the bindings each draw bound, hashed
static void draw(key k, int fresh) {
    VkCommandBuffer cb = VK_NULL_HANDLE; bound = 0; uint64_t c0 = calls, vc0 = g_vb_calls, vb0 = g_vb_binds;
@BINDS@
    uint32_t all = 0; for (uint32_t i = 0; i < k.nbind; i++) all |= 1u << k.bind[i].binding;
    assert(!(bound & ~all) && (!(rebind || fresh) || bound == all));
    uint32_t nb = (uint32_t)__builtin_popcount(bound), runs = (uint32_t)__builtin_popcount(bound & ~(bound << 1));
    assert(calls - c0 == (g_vb_coalesce ? runs : nb) && g_vb_calls - vc0 == calls - c0 && g_vb_binds - vb0 == nb);
    for (uint32_t i = 0; i < k.nbind; i++) { uint32_t b = k.bind[i].binding;
        if (b == 16) assert(gpu_vb[b] == DEFAULTS && gpu_vo[b] == 0);
        else if (xvb[b]) assert(gpu_vb[b] == xvb[b] && gpu_vo[b] == xvo[b]);
        else assert(gpu_vb[b] == buf_of(S.vbuf[b].address) && gpu_vo[b] == (S.vbuf[b].address & 0xfff)); }
    trace = (trace ^ bound) * 1099511628211ull;
}
static uint64_t rng;
static uint32_t rnd(uint32_t n) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return (uint32_t)(rng % n); }
int main(void) {
    uint64_t traces[2] = {0}, multi = 0;
    for (int run = 0; run < 4; run++) {   // vb_rebind quirk, coalesced binds (live: off one draw in 16): the coalesced run binds what the other did, draw by draw
        rebind = run >> 1; rng = 88172645463325252ull; trace = 1469598103934665603ull;
        memset(&S, 0, sizeof S); memset(xvb, 0, sizeof xvb); memset(xvo, 0, sizeof xvo); fresh_next = 1;
        uint64_t c0 = calls, b0 = binds;
        for (int n = 0; n < 200000; n++) {
            for (int s = 0; s < 16; s++) if (rnd(8) == 0) { S.vbuf[s].address = 0x100000ull * (s + 1) + 0x1000ull * rnd(2) + 16 * rnd(4); S.vbuf[s].size = 0x1000;
                if (rnd(8) == 0) { xvb[s] = (VkBuffer)(uintptr_t)(0x900 + rnd(4)); xvo[s] = 16 * rnd(4); } else xvb[s] = VK_NULL_HANDLE; }
            uint32_t streams = rnd(8) == 0 ? 0xffffu : rnd(0x10000); key k; memset(&k, 0, sizeof k);
            for (uint32_t s = 0; s < 16; s++) if (streams >> s & 1 && S.vbuf[s].address) k.bind[k.nbind++].binding = s;
            if (rnd(2)) k.bind[k.nbind++].binding = 16;
            if (rnd(2)) for (uint32_t i = k.nbind; i > 1; i--) { uint32_t j = rnd(i), t = k.bind[i - 1].binding; k.bind[i - 1].binding = k.bind[j].binding; k.bind[j].binding = t; }
            if (rnd(64) == 0) fresh_next = 1;
            g_vb_coalesce = (run & 1) && n % 16;
            draw(k, fresh_next);
        }
        if (run & 1) { assert(trace == traces[rebind]); assert(calls - c0 < binds - b0); multi += binds - b0 - (calls - c0); } else traces[rebind] = trace;
    }
    assert(multi > 100000 && !reds);
    printf("ok\n");
    return 0;
}
'''


class VertexBufferCoalesceTest(unittest.TestCase):
    def test_runs_bind_what_single_calls_bound(self):
        cc = shutil.which('cc') or shutil.which('clang') or shutil.which('gcc')
        if not cc:
            self.skipTest('no C compiler')
        draws = csrc.read('nxnative/dm/android/gfx_vk_exec_draws.inc')
        binds = csrc.between(draws, '    // vertex buffers\n', '    (void)indexed;', 'gfx_vk_exec_draws.inc')
        with tempfile.TemporaryDirectory() as d:
            src, exe = Path(d) / 't.c', Path(d) / 't.exe'
            src.write_text(HARNESS.replace('@BINDS@', binds), encoding='utf-8')
            r = subprocess.run([cc, '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Wno-unused-parameter',
                                '-I', str(csrc.REPO / 'nxnative/dm/third_party/vulkan-headers/include'), str(src), '-o', str(exe)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            r = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


if __name__ == '__main__':
    unittest.main()
