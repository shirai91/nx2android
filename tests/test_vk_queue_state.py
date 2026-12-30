"""The Vulkan backend's NVN state per queue (gfx_vk_exec_state.inc mtl_queue_activate, mtl_queue_forget): bindings, pool bases and transform feedback included."""
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import csrc  # noqa: E402

CODE = r'''
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#define die(...) abort()
typedef struct { int index; uint64_t addr, size; } p_tf_bind;
static struct { int bound, pool_tex_base, pool_samp_base; p_tf_bind tf[4]; uint64_t tf_off[4]; int tf_on, tf_cur; uint32_t tf_verts; } S;
static void state_reset(void) { memset(&S, 0, sizeof S); S.bound = -1; }
''' + '@STATE@' + r'''
int main(void) {
    mtl_queue_activate(1); assert(S.bound == -1);   // a new queue starts from the reset state
    S.bound = 7; S.pool_tex_base = 100; S.pool_samp_base = 200; S.tf[1].addr = 0x1000; S.tf_off[1] = 64; S.tf_on = 1; S.tf_cur = 3; S.tf_verts = 9;
    mtl_queue_activate(2);
    assert(S.bound == -1 && !S.pool_tex_base && !S.pool_samp_base && !S.tf[1].addr && !S.tf_off[1] && !S.tf_on && !S.tf_cur && !S.tf_verts);
    S.pool_tex_base = 5;
    mtl_queue_activate(1);   // two queues that submit in turn keep their own
    assert(S.bound == 7 && S.pool_tex_base == 100 && S.pool_samp_base == 200 && S.tf[1].addr == 0x1000 && S.tf_off[1] == 64 && S.tf_on && S.tf_cur == 3 && S.tf_verts == 9);
    mtl_queue_forget(1); assert(S.bound == -1 && !S.tf[1].addr);   // destroyed: nothing of it is left for the next queue
    mtl_queue_activate(3); assert(!S.pool_tex_base && !S.tf[1].addr);
    mtl_queue_activate(2); assert(S.pool_tex_base == 5);
    mtl_queue_forget(9); mtl_queue_forget(3); mtl_queue_forget(2); assert(!g_queue_states && !g_active_queue);
    return 0;
}
'''


class VkQueueState(unittest.TestCase):
    def test_state_belongs_to_the_queue(self):
        cc = shutil.which('cc') or shutil.which('clang')
        if not cc: self.skipTest('a C compiler is required')
        src = csrc.unit('nxnative/dm/android/gfx_vk_exec.c')
        state = csrc.between(src, 'typedef struct queue_state', 'static void prewarm_start(void);')
        with tempfile.TemporaryDirectory(prefix='nx2a_queue_') as t:
            c, x = Path(t) / 't.c', Path(t) / 't'; c.write_text(CODE.replace('@STATE@', state), encoding='utf-8')
            r = subprocess.run([cc, '-std=gnu11', '-Wall', '-Werror', str(c), '-o', str(x)], capture_output=True, text=True); self.assertEqual(r.returncode, 0, r.stderr)
            r = subprocess.run([str(x)], capture_output=True, text=True); self.assertEqual(r.returncode, 0, r.stderr)

    def test_no_bound_state_outside_it(self):   # what a command buffer binds lives in S, so it is saved with the queue
        src = csrc.unit('nxnative/dm/android/gfx_vk_exec.c')
        s = csrc.between(src, 'static struct {', '} S;', start=src.index('static struct {', max(0, src.index('} S;') - 9000)))
        for name in ('pool_tex_base', 'pool_samp_base', 'tf[4]', 'tf_off[4]', 'tf_on', 'tf_cur', 'tf_verts'): self.assertIn(name, s)
        self.assertIsNone(re.search(r'\bg_(pool_(tex|samp)_base|tf|tf_off|tf_on|tf_verts|tfc_cur)\b', src))


if __name__ == '__main__': unittest.main()
