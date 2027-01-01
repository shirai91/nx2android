"""DM_VK_BIND_SYNC: a timestamp before the replay's graphics pipeline binds, from queries the host resets per submission slot."""
from pathlib import Path

import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))
import csrc  # noqa: E402
import re
import shutil
import subprocess
import tempfile
import unittest

DM = Path(__file__).resolve().parents[1] / 'nxnative/dm/android'

HARNESS = r'''
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
typedef int VkCommandBuffer; typedef uint64_t VkPipeline, VkQueryPool;
#define VK_NULL_HANDLE 0
enum { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO = 1, VK_QUERY_TYPE_TIMESTAMP, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, VK_PIPELINE_BIND_POINT_GRAPHICS, NSLOT = 3 };
typedef struct { int sType; const void *pNext; uint32_t flags; int queryType; uint32_t queryCount, stats; } VkQueryPoolCreateInfo;
typedef struct { int nbq; } vksub_t;
static struct { int dev, has_hqreset; struct { struct { int timestampComputeAndGraphics; } limits; } props; } V = {1, HQRESET, {{1}}};
static vksub_t g_slot[NSLOT]; static int g_cur = -1;
static const char *setting; static int quirk = 1, made, binds, stamps, reds, logs; static uint8_t *ready;   // ready: a query is reset and not written since
#define VKLOG(...) (logs++)
#define VKRED_ONCE(n, ...) (reds++)
enum { VQ_BIND_SYNC }; static int vk_quirk(int q) { assert(q == VQ_BIND_SYNC); return quirk; }
#define getenv(k) (assert(!strcmp(k, "DM_VK_BIND_SYNC")), setting)
static int vkCreateQueryPool(int d, const VkQueryPoolCreateInfo *ci, const void *a, VkQueryPool *q) {
    (void)d; (void)a; made++; ready = calloc(ci->queryCount, 1); *q = 5; return 0;
}
static void vkResetQueryPool(int d, VkQueryPool q, uint32_t first, uint32_t n) { (void)d; assert(q == 5); memset(ready + first, 1, n); }
static void vkCmdWriteTimestamp(VkCommandBuffer cb, int stage, VkQueryPool q, uint32_t i) {
    (void)cb; assert(stage == VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT && q == 5 && stamps == binds && ready[i]);   // before its bind, from a reset query
    assert(i / 4096 == (uint32_t)g_cur); ready[i] = 0; stamps++;
}
static void vkCmdBindPipeline(VkCommandBuffer cb, int point, VkPipeline p) { (void)cb; assert(point == VK_PIPELINE_BIND_POINT_GRAPHICS && p == 9); binds++; }
CODE
static int submission(int slot, const char *v, int n) {   // the timestamps of a submission of n binds
    setting = v; g_cur = slot; bind_sync_begin(&g_slot[slot]); stamps = binds = 0;
    for (int i = 0; i < n; i++) vk_bind_graphics(1, 9);
    assert(binds == n); return stamps;
}
int main(void) {
    assert(submission(0, NULL, 10) == 0 && submission(1, "0", 10) == 0 && !made);   // off: only the bind, no pool
    quirk = 0; assert(submission(0, "1", 10) == 0 && !made && !logs); quirk = 1;   // asked for on a GPU or driver without the fault: the same
    if (!V.has_hqreset) { assert(submission(0, "1", 10) == 0 && submission(1, "1", 10) == 0 && !made && logs == 1); return 0; }
    for (int i = 0; i < 9; i++) assert(submission(i % NSLOT, "1", 700 + i) == 700 + i);   // every slot again and again
    assert(made == 1);
    assert(submission(0, "0", 10) == 0 && submission(0, "1", 800) == 800 && made == 1);   // switched while it runs
    assert(!reds && submission(1, "1", 4100) == 4096 && reds);   // past the limit: bound, said, no query of the next slot
    assert(submission(2, "1", 4096) == 4096 && submission(1, "1", 5) == 5);
}
'''

QUIRK_HARNESS = r'''
#include <assert.h>
#include <stdint.h>
enum { VK_DRIVER_ID_QUALCOMM_PROPRIETARY = 8, VK_DRIVER_ID_MESA_TURNIP = 18 };
typedef struct { uint32_t vendor, device, version, api; int driver; } vk_gpu;
CODE
static int on(uint32_t device, int driver) { vk_gpu g = {0x5143, device, 0, 0, driver}; return ROW(&g); }
int main(void) {
    assert(on(0x43050a01, VK_DRIVER_ID_MESA_TURNIP));               // Adreno 740
    assert(!on(0x43050a01, VK_DRIVER_ID_QUALCOMM_PROPRIETARY));     // the same GPU with Qualcomm's driver
    assert(!on(0x44050000, VK_DRIVER_ID_MESA_TURNIP));              // Adreno 830
    assert(!on(0x43051401, VK_DRIVER_ID_MESA_TURNIP) && !on(0, VK_DRIVER_ID_MESA_TURNIP));
}
'''


class BindSync(unittest.TestCase):
    def test_the_replay_binds_graphics_pipelines_only_through_it(self):
        source = csrc.unit(DM / 'gfx_vk_exec.c')
        self.assertNotRegex(source, r'vkCmdBindPipeline\([^;]*POINT_GRAPHICS')
        self.assertIn('vk_bind_graphics(cb, ', source)

    @unittest.skipUnless(shutil.which('cc'), 'a host C compiler is required')
    def test_every_bind_writes_its_own_reset_query(self):
        core = (DM / 'gfx_vk_core.c').read_text(encoding='utf-8')
        start = core.index('enum { BINDQ')
        code = core[start:core.index('\n}\n', core.index('void vk_bind_graphics(', start)) + 3]
        for hqreset in (1, 0):
            with self.subTest(hqreset=hqreset), tempfile.TemporaryDirectory(prefix='nx2a-bind-sync-') as tmp:
                c, exe = Path(tmp) / 'check.c', Path(tmp) / 'check'
                c.write_text(HARNESS.replace('CODE', code).replace('HQRESET', str(hqreset)), encoding='utf-8')
                subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-Wno-address', str(c), '-o', str(exe)], check=True)
                subprocess.run([str(exe)], check=True, timeout=15)

    @unittest.skipUnless(shutil.which('cc'), 'a host C compiler is required')
    def test_the_quirk_is_on_for_turnip_on_the_adreno_740_only(self):
        source = (DM / 'gfx_vk_quirks.c').read_text(encoding='utf-8')
        row = re.search(r'\{VQ_BIND_SYNC, "bind_sync", "DM_VK_QUIRK_BIND_SYNC", (\w+),', source)
        code = next(line for line in source.splitlines() if line.startswith(f'static int {row[1]}('))
        with tempfile.TemporaryDirectory(prefix='nx2a-bind-sync-') as tmp:
            c, exe = Path(tmp) / 'check.c', Path(tmp) / 'check'
            c.write_text(QUIRK_HARNESS.replace('CODE', code).replace('ROW', row[1]), encoding='utf-8')
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', str(c), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=15)


if __name__ == '__main__':
    unittest.main()
