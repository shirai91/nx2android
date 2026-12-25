"""Vulkan objects freed outside a submission (android/gfx_vk_core.c df_add): image and buffer views wait for the next submission's completion without holding the
caller, objects with memory are destroyed after the GPU wait, the views before them."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import csrc   # noqa: E402

CORE = 'nxnative/dm/android/gfx_vk_core.c'
HARNESS = r'''
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef void *VkBuffer, *VkDeviceMemory, *VkImage, *VkImageView, *VkBufferView;
typedef struct { int kind; void *a; void *b; } dfree_t;
typedef struct { uint64_t fence; dfree_t *df; int ndf, capdf; } vksub_t;
static struct { void *dev; } V; static vksub_t g_slot[3]; static int g_cur = -1; static uint64_t g_fence;
static pthread_mutex_t g_df_mu = PTHREAD_MUTEX_INITIALIZER;
static char out[1 << 20]; static size_t at; static int waits, fails;
static void put(char k, void *a) { at += (size_t)snprintf(out + at, sizeof out - at, "%c%d ", k, (int)(intptr_t)a); }
#define VKLOG(...) (printf(__VA_ARGS__), putchar('\n'))
#define die(...) (printf(__VA_ARGS__), exit(3))
static void wait_fence(uint64_t f) { waits++; put('w', (void *)(intptr_t)f); }
#define vkDestroyBuffer(d, h, n) put('b', h)
#define vkDestroyImage(d, h, n) put('i', h)
#define vkDestroyImageView(d, h, n) put('v', h)
#define vkDestroyBufferView(d, h, n) put('t', h)
#define vkFreeMemory(d, h, n) put('m', h)
void img_sub_free_(void *b) { put('s', b); }
CUT
#define H(n) ((void *)(intptr_t)(n))
static void want(const char *name, const char *text, int w) {
    if (strcmp(out, text) || waits != w) { printf("%s: want \"%s\" and %d waits, got \"%.200s\" and %d\n", name, text, w, out, waits); fails++; }
    out[0] = 0; at = 0; waits = 0;
}
static void finish(vksub_t *s) { for (int i = 0; i < s->ndf; i++) df_free(&s->df[i]); free(s->df); s->df = NULL; s->ndf = s->capdf = 0; }
int main(void) {
    g_fence = 7;
    df_add(3, H(1), NULL); df_add(2, H(2), NULL); want("views between submissions", "", 0);
    df_open(1); if (g_cur != 1) { printf("the submission is not open\n"); fails++; }
    df_add(3, H(3), NULL); df_add(0, H(4), H(5)); want("in a submission", "", 0);
    g_cur = -1; finish(&g_slot[1]); want("the submission completed", "t1 v2 t3 b4 m5 ", 0);
    df_open(2); g_cur = -1; finish(&g_slot[2]); want("nothing left over", "", 0);
    df_add(3, H(6), NULL); df_add(0, H(7), H(8)); want("a buffer after its view", "w7 t6 b7 m8 ", 1);
    df_add(1, H(9), NULL); df_add(4, H(10), H(11)); want("images", "w7 i9 w7 i10 s11 ", 2);
    for (int i = 0; i < DFO_MAX; i++) df_add(3, H(1), NULL);
    want("the list filled", "", 0);
    df_add(3, H(2), NULL); if (waits != 1 || at != 3 + 3 * (size_t)DFO_MAX + 3) { printf("a full list: %d waits, %d bytes\n", waits, (int)at); fails++; }
    out[0] = 0; at = 0; waits = 0; df_open(0); g_cur = -1; finish(&g_slot[0]); want("the full list went", "", 0);
    return fails != 0;
}
'''


class DeferredViews(unittest.TestCase):
    @unittest.skipUnless(shutil.which('cc'), 'a host C compiler is required')
    def test_frees(self):
        cut = csrc.between(csrc.read(CORE), 'enum { DFO_MAX = ', '// Image memory. Small images share blocks', CORE)
        with tempfile.TemporaryDirectory(prefix='nx2a-df-') as tmp:
            c, exe = Path(tmp) / 'check.c', Path(tmp) / 'check.exe'
            c.write_text(HARNESS.replace('CUT', cut), encoding='utf-8')
            subprocess.run(['cc', '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Wno-unused-parameter', str(c), '-o', str(exe), '-lpthread'], check=True)
            r = subprocess.run([str(exe)], capture_output=True, text=True, encoding='utf-8', errors='replace', timeout=60)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_slot_opens_after_recycle(self):
        body = csrc.function(csrc.read(CORE), 'static void begin_segment(int continuing) {', CORE)
        self.assertLess(body.index('slot_recycle(s);'), body.index('df_open(slot);'))
        self.assertNotIn('g_cur = ', body)


if __name__ == '__main__':
    unittest.main()
