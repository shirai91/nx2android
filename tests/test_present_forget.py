"""An image that goes while frames of it are queued for the present thread, or while it is the one a redraw shows again, is never read after it was freed."""
import shutil, subprocess, sys, tempfile, unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import csrc  # noqa: E402


class PresentForget(unittest.TestCase):
    def test_no_present_of_a_freed_image(self):
        cc = shutil.which('cc') or shutil.which('clang')
        if not cc: self.skipTest('a C compiler is needed')
        src = csrc.read('nxnative/dm/android/gfx_vk_present.c')
        production = src[(i := src.index('#define PQ_N 4')):src.index('void dm_perf_frame(double period);', i)]
        wait = src[(i := src.index('void mtl_present_wait(uint64_t tk) {')):src.index('\n}\n', i) + 3]
        harness = r'''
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
#ifdef __APPLE__
#define pthread_setname_np(t, n) ((void)(t))
#endif
typedef struct { uint32_t w; } vkimg_t;
typedef int VkFence; enum { VK_TRUE = 1 }; static VkFence g_pfence[8] = {1};
static struct { int dev; } V;
static _Atomic int in_present, shown, waits, menu = -1;
static int vkWaitForFences(int d, unsigned n, const VkFence *f, int all, uint64_t t) { (void)d; (void)f; (void)all; (void)t; assert(n == 8 && !in_present); waits++; return 0; }
static int dm_menu_state(void) { return menu; }
static void *dm_front_window(void) { return &V; }
static int swap_make(void) { return 1; }
static pthread_mutex_t g_present_mu = PTHREAD_MUTEX_INITIALIZER;
static void present_window(vkimg_t *im, const int *crop, double period, uint64_t n) {
    (void)crop; (void)period; (void)n; in_present = 1;
    for (int i = 0; i < 4; i++) { assert(im->w == 1280); usleep(150); }
    shown++; in_present = 0;
}
''' + production + wait + r'''
static vkimg_t *make(void) { vkimg_t *im = malloc(sizeof *im); im->w = 1280; return im; }
static void drop(vkimg_t *im) { vk_present_forget(im); memset(im, 0, sizeof *im); free(im); }   // as img_drop
int main(void) {
    uint64_t n = 0;
    for (int r = 0; r < 300; r++) {   // a window's textures go with frames queued and a redraw asked for
        vkimg_t *im[3] = {make(), make(), make()};
        for (int i = 0; i < r % 5; i++) present_enqueue(im[i % 3], NULL, ++n, 0.016);
        if (r % 3 == 0) dm_overlay_redraw();
        if (r % 4 == 0) usleep(300);
        for (int i = 0; i < 3; i++) drop(im[i]);
        dm_overlay_redraw();   // the menu before the next frame
        if (n) { struct timespec a, b; clock_gettime(CLOCK_MONOTONIC, &a); mtl_present_wait(n); clock_gettime(CLOCK_MONOTONIC, &b); assert(b.tv_sec - a.tv_sec < 1 || b.tv_nsec < a.tv_nsec); assert(g_pq_done == n); }
    }
    vkimg_t *im = make(); int before = shown;   // the usual case is as before: a frame, then redraws of it while the menu is open
    present_enqueue(im, NULL, ++n, 0.016); mtl_present_wait(n); assert(shown == before + 1);
    dm_overlay_redraw(); usleep(20000); assert(shown == before + 2);
    int w = waits; vkimg_t *other = make(); drop(other); assert(waits == w);   // an image that was never shown costs no wait
    drop(im); before = shown; dm_overlay_redraw(); usleep(20000); assert(shown == before);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix='nx2a_forget_') as tmp:
            c = Path(tmp) / 'check.c'; c.write_text(harness, encoding='utf-8')
            for san in ('address', 'thread', None):
                exe = Path(tmp) / f'check_{san}'; flags = [f'-fsanitize={san}'] if san else []
                r = subprocess.run([cc, '-std=gnu11', '-g', *flags, str(c), '-o', str(exe), '-lpthread'], capture_output=True, text=True)
                if san and r.returncode: continue   # this compiler has no sanitizer runtime
                self.assertEqual(r.returncode, 0, r.stderr)
                r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120); self.assertEqual(r.returncode, 0, f'{san}: {r.stderr[-3000:]}')


if __name__ == '__main__': unittest.main()
