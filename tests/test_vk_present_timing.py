"""Exercise the Android presentation history without a Vulkan device."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import csrc  # noqa: E402


SOURCE = Path(__file__).resolve().parents[1] / 'nxnative/dm/android/gfx_vk_present.c'


class PresentTiming(unittest.TestCase):
    def test_swapchain_recreated_on_window_resize(self):
        cc = shutil.which('cc') or shutil.which('clang')
        if not cc:
            self.skipTest('a C compiler is needed for the resize check')
        src = SOURCE.read_text(encoding='utf-8')
        start = src.index('static int swap_make(void)')
        prefix = src[start:src.index('    VkAndroidSurfaceCreateInfoKHR', start)]
        harness = r'''
#include <assert.h>
#include <stdint.h>
typedef struct { int width, height; } ANativeWindow;
static ANativeWindow *g_win, *current;
static int g_swap, destroys;
static struct { uint32_t width, height; } g_sext;
static ANativeWindow *dm_front_window(void) { return current; }
static int ANativeWindow_getWidth(ANativeWindow *w) { return w->width; }
static int ANativeWindow_getHeight(ANativeWindow *w) { return w->height; }
static void swap_destroy(void) { g_swap = 0; destroys++; }
''' + prefix + r'''
    return 2;
}
int main(void) {
    ANativeWindow w = {3200, 1440}; current = g_win = &w;
    g_swap = 1; g_sext.width = 3200; g_sext.height = 1440;
    assert(swap_make() == 1 && destroys == 0);
    w.width = 1440; w.height = 3200;
    assert(swap_make() == 2 && destroys == 1);
    g_swap = 1; g_sext.width = 1440; g_sext.height = 3200;
    w.width = 3200; w.height = 1440;
    assert(swap_make() == 2 && destroys == 2);
    g_swap = 1; w.width = 0;
    assert(swap_make() == 1 && destroys == 2);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix='nx2a_present_resize_') as tmp:
            c, exe = Path(tmp) / 'check.c', Path(tmp) / 'check'
            c.write_text(harness, encoding='utf-8')
            result = subprocess.run([cc, '-std=c11', '-Wall', '-Wextra', '-Werror', str(c), '-o', str(exe)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            result = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_ticket_history(self):
        cc = shutil.which('cc') or shutil.which('clang')
        if not cc:
            self.skipTest('a C compiler is needed for the presentation history check')
        src = SOURCE.read_text(encoding='utf-8')
        history = csrc.between(src, 'enum { PRES_TIMES', 'static VkSurfaceKHR g_surf')
        harness = r'''
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
static char g_log[1024]; static int g_logs;
#define VKLOG(...) (snprintf(g_log, sizeof g_log, __VA_ARGS__), g_logs++)
''' + history + r'''
// the latency stages of one frame: called at 0, taken by the present thread 1 ms on, an image at 2 ms, presented at 3 ms, on screen at 20 ms
static void lat_frame(uint64_t tk, uint32_t id) {
    present_time_begin(tk, 0); g_lat[tk % PRES_TIMES].call = 1000000000ull;
    lat_mark(tk, 1); lat_mark(tk, 2); lat_mark(tk, 3);
    g_lat[tk % PRES_TIMES].deq = 1001000000ull; g_lat[tk % PRES_TIMES].acq = 1002000000ull; g_lat[tk % PRES_TIMES].qp = 1003000000ull;
    present_time_map(id, tk); present_time_record(id, 1020000000ull);
}
int main(void) {
    for (uint64_t i = 0; i < 599; i++) lat_frame(1000 + i, (uint32_t)(5000 + i));
    assert(g_logs == 0);
    lat_frame(1599, 5599);   // the 600th: one line, the stages as measured
    assert(g_logs == 1 && strstr(g_log, "present call to on screen 20.0 / 20.0") && strstr(g_log, "queued for the present thread 1.0 / 1.0")
           && strstr(g_log, "waiting for a swapchain image 1.0 / 1.0") && strstr(g_log, "blit and present call 1.0 / 1.0") && strstr(g_log, "held for the display 17.0 / 17.0"));
    present_time_begin(1700, 0); present_time_map(5700, 1700); present_time_record(5700, 1);   // a frame the present thread never took counts for nothing
    present_time_reset();
    assert(present_time_get(0) == 0);
    assert(present_time_get(1) == 0);
    present_time_begin(1, 0);
    assert(present_time_get(1) == 0);  // queued is not displayed
    present_time_map(42, 1);
    present_time_begin(2, 0);
    present_time_map(43, 2);
    present_time_record(43, 2000000000ull);  // results need not be in ticket order
    present_time_record(42, 1000000000ull);
    assert(present_time_get(1) == 1);
    assert(present_time_get(2) == 2);
    present_time_record(43, 0);
    assert(present_time_get(2) == 2);
    present_time_map(44, 0);  // a menu redraw has a Vulkan ID but no game ticket
    present_time_record(44, 3000000000ull);
    assert(present_time_get(2) == 2);
    assert(present_time_get(0) == 0);

    present_time_begin(3, 0);
    present_time_map(42 + PRES_TIMES, 3);
    present_time_record(42, 9000000000ull);  // overwritten Vulkan ID mapping
    assert(present_time_get(3) == 0);
    present_time_record(42 + PRES_TIMES, 3000000000ull);
    assert(present_time_get(3) == 3);
    present_time_begin(1 + PRES_TIMES, 0);
    present_time_map(200, 1);  // a delayed result must not overwrite a newer ticket
    present_time_record(200, 9000000000ull);
    assert(present_time_get(1) == 0);
    assert(present_time_get(1 + PRES_TIMES) == 0);

    present_time_begin(5, 7000000000ull);  // no display times: the hand-over time stands in at once
    assert(present_time_get(5) == 7);
    present_time_reset();
    assert(present_time_get(2) == 0);
    present_time_begin(3, 0);
    present_time_record(42 + PRES_TIMES, 9000000000ull);  // old swapchain feedback
    assert(present_time_get(3) == 0);
    present_time_map(UINT32_MAX, 3);
    present_time_record(UINT32_MAX, 3000000000ull);
    assert(present_time_get(3) == 3);
    present_time_begin(4, 0);
    present_time_map(0, 4);  // Vulkan's 32-bit present ID may wrap
    present_time_record(0, 4000000000ull);
    assert(present_time_get(4) == 4);
    present_time_begin(5, 0);  // failed, headless or unsupported presents get no result
    assert(present_time_get(5) == 0);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix='nx2a_present_timing_') as tmp:
            c = Path(tmp) / 'check.c'
            exe = Path(tmp) / 'check'
            c.write_text(harness, encoding='utf-8')
            result = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-pthread', str(c), '-o', str(exe)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            result = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_cadence_pull_in(self):
        """The desired-time cadence comes back to the frames after a hitch (issue #147): no lead kept for good, no two frames on one vsync, no oscillation"""
        cc = shutil.which('cc') or shutil.which('clang')
        if not cc:
            self.skipTest('a C compiler is needed for the cadence check')
        src = SOURCE.read_text(encoding='utf-8')
        cut = (csrc.between(src, 'typedef struct { uint64_t ideal, target', '\nstatic pace_cad g_cad;') + '\n'
               + csrc.function(src, 'static uint64_t pace_snap(') + csrc.function(src, 'static uint64_t pace_cadence('))
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
''' + cut + r'''
#define MS 1000000ull
static const uint64_t GPU = 7 * MS;
typedef struct { uint64_t resyncs, shared, slack_min, slack_max, hitch_lead, slack_200; } run_t;
// frames at the game's own period from 1 s on, at phase ms against the vsync grid; one frame 12 ms late at frame 100 (the game keeps its phase); jit: up to 2 ms
// of call jitter. The slack (vsync less what the resync test needs) measured over the last 1000 of n frames
static uint64_t phase = 2 * MS, hitch = 12 * MS;
static run_t run(uint64_t r, uint64_t per, int pull, int n, int jit, int slips_at, pace_cad *out) {
    pace_cad c = {0}; run_t o = {0, 0, UINT64_MAX, 0, 0, 0}; uint64_t prev = 0, slips = 0, seed = 1; int skip = 0;
    for (int k = 0; k < n; k++) {
        uint64_t call = 1000 * MS + (uint64_t)k * per + phase + (k == 100 ? hitch : 0);
        if (jit) { seed = seed * 6364136223846793005ull + 1442695040888963407ull; call += (seed >> 33) % (2 * MS); }
        if (skip) { skip = 0; continue; }   // present_window left this frame out
        if (slips_at && k == slips_at) slips++;
        int rs; uint64_t t = pace_cadence(&c, call, per, r, 0, GPU, slips, pull, &rs);
        if (c.drop) { c.drop = 0; skip = 1; }
        if (k > 200) o.resyncs += rs;
        if (prev && t < prev + r) o.shared++;
        if (k == 150) o.hitch_lead = t - (call + GPU + r);
        if (k == 200) o.slack_200 = t - (call + GPU + r);
        if (k >= n - 1000) { uint64_t s = t - (call + GPU + r); if (s < o.slack_min) o.slack_min = s; if (s > o.slack_max) o.slack_max = s; }
        prev = t;
    }
    if (out) *out = c;
    return o;
}
int main(void) {
    const uint64_t r120 = 8333333, r60 = 16666666, p60 = 16666666, p40 = 25000000, p30 = 33333333;
    pace_cad c;
    // 60 fps on 120 Hz: without the pull-in the hitch's lead stays; with it the slack comes back into [r/2, 1.5r) by pulling a vsync earlier
    run_t a = run(r120, p60, 0, 6000, 0, 0, NULL);
    assert(a.slack_min >= r120 * 3 / 2 && a.shared == 0);
    run_t b = run(r120, p60, 1, 6000, 0, 0, &c);
    assert(b.slack_min >= r120 / 2 && b.slack_max < r120 * 3 / 2 && b.shared == 0 && b.resyncs == 0 && c.pulls >= 1 && c.drops == 0);
    // a long hitch (40 ms: 4-5 vsyncs of lead) is gone within two windows, a vsync a frame
    hitch = 40 * MS;
    a = run(r120, p60, 0, 6000, 0, 0, NULL); assert(a.slack_200 >= r120 * 4);
    b = run(r120, p60, 1, 6000, 0, 0, &c);
    assert(b.slack_200 >= r120 / 2 && b.slack_200 < r120 * 3 / 2 && b.shared == 0 && b.resyncs == 0 && c.pulls >= 4);
    hitch = 12 * MS;
    // 60 fps on 60 Hz: frames every vsync cannot be pulled, one is left out instead (a phase where the hitch leaves 1.5 vsyncs or more)
    phase = 0;
    a = run(r60, p60, 0, 6000, 0, 0, NULL); assert(a.slack_min >= r60 * 3 / 2);
    b = run(r60, p60, 1, 6000, 0, 0, &c);
    assert(b.slack_min >= r60 / 2 && b.slack_max < r60 * 3 / 2 && b.shared == 0 && b.resyncs == 0 && c.drops >= 1 && c.pulls == 0);
    phase = 2 * MS;
    // 40 fps on 60 Hz (vsyncs 2, 1, 2, 1): never two frames on one vsync
    b = run(r60, p40, 1, 6000, 0, 0, &c);
    assert(b.shared == 0 && b.resyncs == 0 && b.slack_min >= r60 / 2 && b.slack_min < r60 * 3 / 2);
    // 30 fps on 60 Hz and on 120 Hz
    b = run(r60, p30, 1, 6000, 0, 0, &c); assert(b.shared == 0 && b.resyncs == 0 && b.slack_min >= r60 / 2 && b.slack_max < r60 * 3 / 2);
    b = run(r120, p30, 1, 6000, 0, 0, &c); assert(b.shared == 0 && b.resyncs == 0 && b.slack_min >= r120 / 2 && b.slack_max < r120 * 3 / 2);
    // jitter: it settles once and stays (no pull-in, resync, pull-in ... cycle)
    b = run(r120, p60, 1, 30000, 1, 0, &c);
    assert(b.shared == 0 && b.resyncs == 0 && c.pulls <= 3 && b.slack_min >= r120 / 2 && b.slack_max < r120 * 3 / 2);
    // off (DM_VK_PACE_PULL=0) the cadence is the old one: no step at all
    run(r120, p60, 0, 6000, 1, 0, &c); assert(c.pulls == 0 && c.drops == 0);
    // a frame shown late right after a step takes the step back and doubles the window
    run(r120, p60, 1, 6000, 0, 0, &c); uint64_t at = c.last_step;
    assert(at);
    pace_cad d = {0}; uint64_t prev_ideal = 0; int rs;
    for (int k = 0; k < (int)at + 1; k++) {   // replay to just after the step, then report a slip
        uint64_t call = 1000 * MS + (uint64_t)k * p60 + 2 * MS + (k == 100 ? 12 * MS : 0);
        pace_cadence(&d, call, p60, r120, 0, GPU, 0, 1, &rs);
    }
    assert(d.pulls == c.pulls && d.pulls >= 1 && d.hold == 60);
    prev_ideal = d.ideal;
    pace_cadence(&d, 1000 * MS + (uint64_t)(at + 1) * p60 + 2 * MS, p60, r120, 0, GPU, 1, 1, &rs);
    assert(!rs && d.hold == 120 && d.ideal == prev_ideal + p60 + r120 && d.last_step == 0);
    printf("ok\n");
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix='nx2a_present_cadence_') as tmp:
            c, exe = Path(tmp) / 'check.c', Path(tmp) / 'check'
            c.write_text(harness, encoding='utf-8')
            result = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', str(c), '-o', str(exe)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            result = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_low_latency_servo(self):
        """DM_VK_LOW_LATENCY: the vsync event settles just before the display's latch from any phase, drains a backlog and does not hunt"""
        cc = shutil.which('cc') or shutil.which('clang')
        if not cc:
            self.skipTest('a C compiler is needed for the low latency check')
        src = SOURCE.read_text(encoding='utf-8')
        cut = csrc.between(src, 'enum { LL_N = 128', '\nstatic int64_t lowlat_step(') + '\n' + csrc.function(src, 'static int64_t lowlat_step(')
        harness = r'''
#include <assert.h>
#include <stdint.h>
''' + cut + r'''
#define MS 1000000ll
typedef struct { int64_t slack_min, slack_max; uint64_t repeats; int settled; } run_t;
// n frames started by the event: work ms (and up to jit ms more) until the GPU is done, then the first latch no other frame has. The servo hears of a frame 3 frames later.
// Frame 1000 takes long ms more. settled: the first frame whose slack is under 5 ms; the slacks and the repeated vsyncs are taken over the last 1000 frames
static run_t run(int64_t r, int64_t per, int64_t phase, int64_t work, int64_t jit, int64_t longer, int n, lowlat *c) {
    run_t o = {INT64_MAX, 0, 0, 0}; int64_t ev = 1000 * MS / r * r + phase, moved = 0, last = 0; uint64_t seed = 1; *c = (lowlat){0};
    struct { int64_t slack, cum, shown; } q[4] = {{0}};
    for (int k = 0; k < n; k++) {
        seed = seed * 6364136223846793005ull + 1442695040888963407ull;
        int64_t done = ev + work + (jit ? (int64_t)((seed >> 33) % (uint64_t)jit) : 0) + (k == 1000 ? longer : 0), cum = moved, latch = (done / r + 1) * r;
        if (last && latch < last + per) latch = last + per;
        if (k >= n - 1000) { if (latch > last + per + r / 2) o.repeats++; if (latch - done < o.slack_min) o.slack_min = latch - done; if (latch - done > o.slack_max) o.slack_max = latch - done; }
        if (!o.settled && k > 20 && latch - done < 5 * MS) o.settled = k;
        last = latch;
        if (k >= 3) { int j = (k - 3) & 3; int64_t m = lowlat_step(c, q[j].slack, q[j].cum, (uint64_t)q[j].shown, (uint64_t)per, (uint64_t)r); moved += m; ev += m; assert(moved == c->cum && m <= 1 * MS && m >= -MS / 2); }
        q[k & 3].slack = latch - done; q[k & 3].cum = cum; q[k & 3].shown = latch;
        ev += per;
    }
    return o;
}
int main(void) {
    const int64_t r60 = 16666667, r120 = 8333333; lowlat c;
    for (int64_t ph = 0; ph < 16; ph += 3) {   // any phase of the event, 60 Hz and 120 Hz
        run_t a = run(r60, r60, ph * MS, 6 * MS, 0, 0, 4000, &c);
        assert(a.repeats == 0 && a.slack_min >= MS && a.slack_max < 4 * MS && a.settled < 120);
        a = run(r120, 2 * r120, ph * MS, 6 * MS, 0, 0, 4000, &c); assert(a.repeats == 0 && a.slack_min >= MS && a.slack_max < 4 * MS);
    }
    // a hitch: its backlog is gone, nothing repeated afterwards, and the margin is not widened by it
    run_t a = run(r60, r60, 0, 6 * MS, 0, 40 * MS, 4000, &c); assert(a.repeats == 0 && a.slack_max < 4 * MS && c.hitch >= 1 && c.margin <= 7 * MS / 2);
    // 3 ms of jitter: the smallest slacks stay above the latch, at most one repeated frame in 1000
    a = run(r60, r60, 0, 6 * MS, 3 * MS, 0, 8000, &c); assert(a.repeats <= 1 && a.slack_max < 9 * MS);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix='nx2a_present_lowlat_') as tmp:
            c, exe = Path(tmp) / 'check.c', Path(tmp) / 'check'
            c.write_text(harness, encoding='utf-8')
            result = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', str(c), '-o', str(exe)], capture_output=True, text=True, encoding='utf-8')
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            result = subprocess.run([str(exe)], capture_output=True, text=True, encoding='utf-8')
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_measured_vsync(self):
        """DM_VK_PACE_MEASURE: the panel's vsync from actual present times, and the game's period in it"""
        cc = shutil.which('cc') or shutil.which('clang')
        if not cc:
            self.skipTest('a C compiler is needed for the measured vsync check')
        src = SOURCE.read_text(encoding='utf-8')
        cut = (csrc.between(src, 'typedef struct { uint64_t t0, last, n, span, per; } vsync_est;', '\nstatic void vsync_est_add(') + '\n'
               + csrc.function(src, 'static void vsync_est_add(') + csrc.function(src, 'static uint64_t vsync_period('))
        harness = r'''
#include <assert.h>
#include <stdint.h>
''' + cut + r'''
static uint64_t t = 1000000000ull, seed = 1;
static void feed(vsync_est *e, double vsync, int k, int n, uint64_t nominal) {   // n frames, each k vsyncs after the last, up to 20 us of jitter
    double at = (double)t;
    for (int i = 0; i < n; i++) { at += vsync * k; seed = seed * 6364136223846793005ull + 1442695040888963407ull; vsync_est_add(e, (uint64_t)at + (seed >> 33) % 20000, nominal); }
    t = (uint64_t)at;
}
static int near_(uint64_t a, double b, double ppm) { double d = (double)a - b; return (d < 0 ? -d : d) * 1e6 <= b * ppm; }
int main(void) {
    const uint64_t n60 = 16666667, n120 = 8333333; const double odin3 = 16758300;
    vsync_est e = {0};
    feed(&e, odin3, 2, 60, n60); assert(e.per == 0);   // under 4 s: not known
    feed(&e, odin3, 2, 100, n60); assert(near_(e.per, odin3, 20));
    feed(&e, odin3, 2, 4000, n60); assert(near_(e.per, odin3, 25));
    uint64_t p = e.per;
    t += 700000000ull; feed(&e, odin3, 2, 20, n60); assert(e.per == p);   // a load: the window starts again, the period stays
    t += 5000000; feed(&e, odin3, 1, 20, n60); assert(e.per == p);        // a gap that is no whole number of vsyncs
    vsync_est_add(&e, t - 100000000ull, n60); assert(e.per == p);         // an older time
    feed(&e, 8379150, 2, 10, n120); assert(e.per == 0);                   // the display went to 120 Hz
    feed(&e, 8379150, 2, 400, n120); assert(near_(e.per, 8379150, 20));
    // the game's period follows a panel near 60 Hz, a multiple or a half of it, and no other
    assert(vsync_period(33333333, 0) == 33333333 && vsync_period(0, 16758300) == 0);
    assert(near_(vsync_period(33333333, 16758300), 2 * odin3, 1) && near_(vsync_period(16666666, 16758300), odin3, 1));
    assert(near_(vsync_period(33333333, 8379150), 2 * odin3, 1) && near_(vsync_period(33333333, 33516600), 2 * odin3, 1));
    assert(vsync_period(33333333, 6944444) == 33333333 && vsync_period(33333333, 11111111) == 33333333 && vsync_period(33333333, 6060606) == 33333333);
    // a panel at its nominal rate changes nothing that shows
    assert(near_(vsync_period(33333333, 16666667), 33333333, 1));
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix='nx2a_present_vsync_') as tmp:
            c, exe = Path(tmp) / 'check.c', Path(tmp) / 'check'
            c.write_text(harness, encoding='utf-8')
            result = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', str(c), '-o', str(exe)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            result = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == '__main__':
    unittest.main()
