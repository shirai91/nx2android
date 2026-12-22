"""The on-screen time of a present is found by the backend's ticket, also after the game made its window again (its present count starts over, the tickets go on)."""
import shutil, subprocess, sys, tempfile, unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import csrc  # noqa: E402


def cut(src, start, end): return src[(i := src.index(start)):src.index(end, i)]


class PresentTickets(unittest.TestCase):
    def test_a_new_window_keeps_the_display_times(self):
        cc = shutil.which('cc') or shutil.which('clang')
        if not cc: self.skipTest('a C compiler is needed')
        nvn, vk = csrc.read('nxnative/dm/gfx/nvn/hle_nvn.c'), csrc.read('nxnative/dm/android/gfx_vk_present.c')
        harness = r'''
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
enum { PRES_TIMES = 64 };
static struct { uint64_t ticket, ns; } g_pres_t[PRES_TIMES];
static pthread_mutex_t g_pres_mu = PTHREAD_MUTEX_INITIALIZER;
''' + cut(vk, 'static double present_time_get(uint64_t ticket)', '\n}\n') + r'''
}
static double mtl_presented_time(uint64_t n) { return present_time_get(n); }
''' + cut(nvn, 'static uint64_t g_shown_ticket[64];', 'static double pres_expect_ms') + r'''
static uint64_t presents, tickets;   // the window's count and the backend's
static void present(void) {
    uint64_t *shown = &g_shown_ticket[++presents % 64]; *shown = 0;
    uint64_t tk = ++tickets; g_pres_t[tk % PRES_TIMES].ticket = tk; g_pres_t[tk % PRES_TIMES].ns = tk * 16000000ull; *shown = tk;
}
static double interval_ms(void) { double a = shown_time(presents - 8), b = shown_time(presents - 9); return a > 0 && b > 0 ? (a - b) * 1e3 : 0; }
int main(void) {
    for (int w = 0; w < 3; w++) {
        presents = 0;   // nvnWindowInitialize clears the window
        for (int i = 0; i < 200 + w; i++) { present(); if (presents > 9) { double ms = interval_ms(); assert(ms > 15.9 && ms < 16.1); } }
        if (w) assert(mtl_presented_time(presents - 8) == 0);   // by the window's own count nothing is found any more
    }
    g_shown_ticket[(presents - 8) % 64] = 0; assert(interval_ms() == 0);   // still in the replay thread's queue
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix='nx2a_tickets_') as tmp:
            c, exe = Path(tmp) / 'check.c', Path(tmp) / 'check'; c.write_text(harness, encoding='utf-8')
            r = subprocess.run([cc, '-std=gnu11', '-Wall', '-Werror', str(c), '-o', str(exe), '-lpthread'], capture_output=True, text=True); self.assertEqual(r.returncode, 0, r.stderr)
            r = subprocess.run([str(exe)], capture_output=True, text=True); self.assertEqual(r.returncode, 0, r.stderr)


if __name__ == '__main__': unittest.main()
