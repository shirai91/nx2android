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
    def test_sgsr_on_alternating_presents(self):
        src = SOURCE.read_text(encoding='utf-8')
        # Use the presenter's actual source selection, SGSR decision, log and shader constants.
        harness = r'''
#include <assert.h>
#include <stdint.h>
typedef int VkImage, VkImageView;
typedef struct { int x, y, z; } VkOffset3D;
typedef struct { unsigned w, h; int samples, layers, d, img; } vkimg_t;
static struct { int has_dynrender; } V = {1};
static struct { unsigned width, height; } g_sext = {800, 400};
static int logs, sharpness = 50, selected;
#define VKLOG(...) (++logs)
#define VK_NULL_HANDLE 0
static int sr_on(void) { return 1; }
static int sr_sharp(void) { return sharpness; }
static int sr_ready(unsigned slot, vkimg_t *im, VkImageView midpoint) {
    (void)slot; selected = midpoint ? midpoint : im->img; return 1;
}
static VkImage vk_lsfg_record(int cb, VkImage source, int generated, VkImageView *view) {
    (void)cb; assert(source == 1);
    if (generated) *view = 2;
    return generated ? 3 : 0;
}
''' + csrc.between(src, 'typedef struct { float vp[4]', 'static int sr_on(') + r'''
static void present(int generated, int bottom_up) {
    vkimg_t image = {640, 400, 1, 1, 1, 1}, *im = &image;
    int cx = 32, cy = 40, cw = 400, ch = 200, dw = 800, dh = 400, dx = 0, dy = 0;
    VkOffset3D offsets[2] = {{cx, bottom_up ? cy + ch : cy, 0}, {cx+cw, bottom_up ? cy : cy+ch, 1}};
    int capture = generated, cb = 0, k = 0, ticket = 1; double period = 1.0/30; uint64_t early_slot = 0;
''' + csrc.between(src, '    VkImage source = im->img;', '    int external = dm_external_active();') + csrc.between(
            src, '    int sr = ', '    VkImageLayout lay;') + r'''
    assert(sr && selected == (generated ? 2 : 1));
    assert(source == (generated ? 3 : 1)); (void)period; (void)ticket;
''' + csrc.between(src, '        float src_w = generated', '        vkCmdBindPipeline(') + r'''
    assert(pc.vp[2] == (generated ? cw : 640) && pc.vp[3] == (generated ? ch : 400));
    assert(pc.vp[0] == 1.f / pc.vp[2] && pc.vp[1] == 1.f / pc.vp[3]);
    assert(pc.uv[0] == (generated ? 0 : cx / 640.f) && pc.uv[1] == (generated ? 0 : cy / 400.f));
    assert(pc.uv[2] == (generated ? 1 : (cx+cw) / 640.f) && pc.uv[3] == (generated ? 1 : (cy+ch) / 400.f));
    assert(pc.flip == (!generated && bottom_up) && pc.sharp == sharpness / 100.f);
}
int main(void) {
    for (int i = 0; i < 16; ++i) present(i % 2, (i / 2) % 2);
    assert(logs == 1);
    sharpness = 75; present(1, 1); present(0, 1); assert(logs == 2);
}
'''
        cc = shutil.which('cc') or shutil.which('clang')
        if not cc: self.skipTest('a C compiler is required')
        with tempfile.TemporaryDirectory() as tmp:
            c, exe = Path(tmp) / 'check.c', Path(tmp) / 'check'
            c.write_text(harness, encoding='utf-8')
            subprocess.run([cc, '-std=c11', str(c), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True)

    def test_frame_pairs_without_driver_display_times(self):
        cc = shutil.which('cc') or shutil.which('clang')
        if not cc: self.skipTest('a C compiler is required')
        src = SOURCE.read_text(encoding='utf-8')
        front = SOURCE.with_name('front_android.c').read_text(encoding='utf-8')
        start = src.index('enum framegen_outcome {')
        cadence = src[start:src.index('static framegen_cadence g_fg_cadence;', start)]
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdatomic.h>
#include <math.h>
#include <string.h>
static const char *pace_setting;
static const char *test_getenv(const char *name) {
    assert(strcmp(name, "DM_VK_PACE") == 0);
    return pace_setting;
}
#define getenv test_getenv
#define VKLOG(...) ((void)0)
typedef struct { int unused; } vkimg_t;
static struct { int has_dtiming; } V;
static uint64_t g_pace_anchor, g_refresh_ns, g_fg_sample_ns, g_fg_cpu_present_ns;
static uint64_t platform_refresh = 16666667;
static int refresh_queries, external;
static double window_vote, real_period;
static int g_pace_on = 1, held, menu = -1, captures, followups, histories, forgets, goal, usable_rate, fail_setup;
static _Atomic int g_set_framegen = 1;
static int available;
static int vk_lsfg_available(void) { return available; }
uint8_t *dm_fps_state;
''' + csrc.function(front, 'int dm_framegen_enabled(void)') + csrc.between(src, 'enum { PRESENT_REAL, PRESENT_CAPTURE', 'static enum present_result present_window(') + cadence + r'''
static framegen_cadence g_fg_cadence;
static enum framegen_outcome last_outcome;
static uint64_t mono_ns(void) { return 1; }
static uint64_t dm_display_refresh_ns(void) { ++refresh_queries; return platform_refresh; }
static int dm_opmode(void) { return 0; }
static int dm_external_active(void) { return external; }
static int dm_framegen_target(void) { return goal; }
static void dm_perf_framegen_rate(int fps) { usable_rate = fps; }
static int dm_game_held(void) { return held; }
static int dm_menu_state(void) { return menu; }
static int window_uncapped, window_mode_changes, retry_pending, early_attempts, spare_slot;
static int vk_lsfg_retry_pending(uint64_t now) { (void)now; return retry_pending; }
static void dm_framegen_window_mode(int on) { window_uncapped = on; window_mode_changes++; }
static int vk_lsfg_poll(uint64_t n) { (void)n; return 0; }
static int dm_pacing_window_game_rate(void) { return 0; }
int nvn_game_fps(void) { return 30; }
static void window_rate(double p, uint64_t n) { window_vote = p; (void)n; }
static void vk_lsfg_forget(void) { forgets++; }
static int swap_make(void) { return 1; }
static void log_framegen_rate(uint64_t n, enum framegen_outcome outcome, uint64_t refresh, uint64_t pair) {
    g_fg_sample_ns = n; last_outcome = outcome; (void)refresh; (void)pair;
}
static enum present_result present_window(vkimg_t *im, const int c[4], double p, uint64_t t, int m) {
    (void)im; (void)c; (void)t;
    if (m == PRESENT_REAL || m == PRESENT_QUEUED_HISTORY) real_period = p;
    if ((m == PRESENT_CAPTURE || m == PRESENT_HISTORY) && fail_setup) {
        if (fail_setup == 2) available = 0;
        if (fail_setup == 3) retry_pending = 1;
        return PRESENT_SETUP_FAILED;
    }
    if (m == PRESENT_EARLY) {
        ++early_attempts;
        assert(fabs(p - g_refresh_ns / 1e9) < 1e-12);
        m = spare_slot ? PRESENT_CAPTURE : PRESENT_HISTORY;
    }
    if (m == PRESENT_CAPTURE) { captures++; return PRESENT_GENERATED; }
    if (m == PRESENT_HISTORY || m == PRESENT_QUEUED_HISTORY) histories++;
    if (m == PRESENT_AFTER_MIDPOINT) followups++;
    return PRESENT_SUBMITTED;
}
''' + csrc.between(src, 'static int framegen_display_clock(void) {', 'static void framegen_wait_followup(') + csrc.function(src, 'static int poll_framegen(') + csrc.function(src, 'static void present_game_frame(') + r'''
static void run_frames(void) {
    g_fg_cadence = (framegen_cadence){0}; captures = followups = histories = 0;
    for (int i = 1; i <= 8; ++i) present_game_frame(NULL, NULL, 1.0/30, i, 1000000000ull + i * 33333333ull, 0);
}
int main(void) {
    goal = 0; poll_framegen(mono_ns()); assert(window_mode_changes == 0);
    available = 1; poll_framegen(mono_ns()); poll_framegen(mono_ns()); assert(window_uncapped && window_mode_changes == 1);
    goal = 60; poll_framegen(mono_ns()); assert(!window_uncapped && window_mode_changes == 2);
    goal = 0; poll_framegen(mono_ns()); g_set_framegen = 0; poll_framegen(mono_ns()); assert(!window_uncapped);
    g_set_framegen = 1; poll_framegen(mono_ns()); available = 0; poll_framegen(mono_ns()); assert(!window_uncapped);
    V.has_dtiming = 1; goal = 60;
    run_frames(); assert(captures == 0 && histories == 0 && usable_rate == 0 && real_period == 1.0/30);
    assert(fabs(window_vote - 1.0/30) < 1e-9);  // Missing DLL retains ordinary presentation pacing.
    assert(!refresh_queries);
    available = 1; run_frames(); assert(captures > 0 && captures == followups && refresh_queries > 0); // extension with no feedback
    refresh_queries = 0;
    assert(fabs(window_vote - 1.0/60) < 1e-9);
    available = 0; run_frames(); assert(captures == 0 && histories == 0 && usable_rate == 0);
    available = 1;
    g_pace_anchor = 1; g_refresh_ns = 16666667; platform_refresh = 0;
    run_frames(); assert(captures > 0 && captures == followups);  // actual driver timing
    assert(!refresh_queries);
    g_pace_anchor = 0; run_frames(); assert(captures == 0);       // unknown refresh: no guess
    assert(last_outcome == FG_NO_REFRESH && refresh_queries > 0);
    refresh_queries = 0;
    external = 1; run_frames(); assert(captures == 0); external = 0;
    present_game_frame(NULL, NULL, 1.0/30, 9, 0, 0);
    uint32_t movie_state[2] = {0, 1}; dm_fps_state = (uint8_t *)movie_state;
    run_frames(); assert(captures == 0 && last_outcome == FG_MOVIE); dm_fps_state = NULL;
    platform_refresh = 16666667; g_set_framegen = 0; run_frames(); assert(captures == 0 && usable_rate == 0);
    g_set_framegen = 1; goal = 0; held = 1; run_frames(); assert(captures == 0);
    held = 0; menu = 0; run_frames(); assert(captures == 0);
    menu = -1; pace_setting = "0"; run_frames(); assert(captures == 0);
    assert(!refresh_queries);
    pace_setting = NULL; run_frames(); assert(captures > 0 && refresh_queries > 0);
    retry_pending = 1; run_frames(); assert(captures == 0 && real_period == 1.0/30 && usable_rate == 0);
    assert(last_outcome == FG_SETUP_FAILED);
    retry_pending = 0; run_frames(); assert(captures > 0 && captures == followups);
    int previous = captures;
    int previous_forgets = forgets, previous_histories = histories;
    present_game_frame(NULL, NULL, 1.0/30, 9, 1300000000ull, 1); assert(captures == previous);
    assert(last_outcome == FG_QUEUED && forgets == previous_forgets && histories == previous_histories + 1 && real_period == 0);
    present_game_frame(NULL, NULL, 1.0/30, 10, 1333333333ull, 0);
    assert(captures == previous + 1 && last_outcome == FG_PAIR);  // first frame after the queue drains
    for (int i = 1; i <= 3; ++i) {
        present_game_frame(NULL, NULL, 1.0/30, 10+i, 1333333333ull + i*33333333ull, 1);
        assert(last_outcome == FG_QUEUED && real_period == 0 && captures == previous + 1);
        assert(histories == previous_histories + 1 + (i < 3 ? i : 2));
    }
    assert(forgets == previous_forgets + 1 && g_fg_cadence.stable == 0);
    present_game_frame(NULL, NULL, 1.0/30, 14, 1466666665ull, 0);
    assert(last_outcome == FG_WARMUP && captures == previous + 1);
    platform_refresh = 8333333; g_fg_cadence = (framegen_cadence){0}; captures = followups = 0;
    for (int i = 1; i <= 8; ++i) present_game_frame(NULL, NULL, 1.0/60, i, 2000000000ull + i * 16666667ull, 0);
    assert(captures > 0 && captures == followups);
    assert(fabs(window_vote - 1.0/120) < 1e-9);  // request room for 60 -> 120 too
    goal = 60; platform_refresh = 16666667; run_frames();
    assert(usable_rate == 60 && captures == 4 && captures == followups);
    goal = 0; platform_refresh = 8333333; captures = followups = 0;
    for (int i = 1; i <= 8; ++i) present_game_frame(NULL, NULL, 1.0/60, i, 3000000000ull + i * 16666667ull, 0);
    assert(usable_rate == 0 && captures == 4 && captures == followups);
    assert(fabs(window_vote - 1.0/120) < 1e-9);  // no cap: 60 -> 120 when the display permits it
    // An isolated early real frame seeds history; the next regular interval can pair.
    int pairs_before = captures, history_before = histories, forgot_before = forgets;
    uint64_t last_ready = g_fg_cadence.last_ns;
    present_game_frame(NULL, NULL, 1.0/60, 9, last_ready + 4000000, 0);
    assert(last_outcome == FG_BUNCHED && histories == history_before + 1 && forgets == forgot_before);
    present_game_frame(NULL, NULL, 1.0/60, 10, last_ready + 33333334, 0);
    assert(last_outcome == FG_PAIR && captures == pairs_before + 1 && followups == captures);
    present_game_frame(NULL, NULL, 1.0/60, 11, last_ready + 37333334, 0);
    present_game_frame(NULL, NULL, 1.0/60, 12, last_ready + 41333334, 0);
    assert(last_outcome == FG_BUNCHED && g_fg_cadence.short_count == 2 && forgets == forgot_before);
    present_game_frame(NULL, NULL, 1.0/60, 13, last_ready + 83333334, 0);
    assert(last_outcome == FG_PAIR && captures == pairs_before + 2 && followups == captures);
    // The producer still recognizes repeated bursts even after recovering an isolated midpoint.
    goal = 0; g_pace_anchor = 1; g_refresh_ns = 11111111; spare_slot = 1;
    for (int i = 1; i <= 8; ++i)
        present_game_frame(NULL, NULL, 1.0/45, i, 4000000000ull + i * 22222222ull, 0);
    last_ready = g_fg_cadence.last_ns; pairs_before = captures;
    present_game_frame(NULL, NULL, 1.0/45, 9, last_ready + 4000000, 0);
    assert(last_outcome == FG_PAIR && captures == pairs_before + 1 && captures == followups && early_attempts == 1);
    present_game_frame(NULL, NULL, 1.0/45, 10, last_ready + 8000000, 0);
    assert(last_outcome == FG_BUNCHED && g_fg_cadence.stable == 4 && early_attempts == 1);
    present_game_frame(NULL, NULL, 1.0/45, 11, last_ready + 12000000, 0);
    assert(last_outcome == FG_BUNCHED && g_fg_cadence.stable == 0 && early_attempts == 1);
    // A lower selected limit on a faster display keeps the fractional-pair budget.
    goal = 60; g_refresh_ns = 8333333; run_frames();
    present_game_frame(NULL, NULL, 1.0/30, 9, g_fg_cadence.last_ns + 4000000, 0);
    assert(last_outcome == FG_BUNCHED && early_attempts == 1);
    g_pace_anchor = 0; goal = 0;
    // An uncapped 40 fps producer on a 60 Hz display gets twenty midpoints per
    // second, without publishing a 30 fps cap to the game's pacing thread.
    platform_refresh = 16666667; captures = followups = histories = 0;
    for (int i = 1; i <= 44; ++i) present_game_frame(NULL, NULL, 1.0/40, i, 3500000000ull + i * 25000000ull, 0);
    assert(usable_rate == 0 && captures == 20 && followups == 20 && histories == 20);
    goal = 60;
    captures = followups = histories = 0;
    uint32_t patched_step[2] = {0}; dm_fps_state = (uint8_t *)patched_step;  // a game with its own timing
    for (int i = 1; i <= 12; ++i) present_game_frame(NULL, NULL, 1.0/40, i, 4000000000ull + i * 25000000ull, 0);
    assert(usable_rate == 0 && captures == 4 && followups == 4 && histories == 4);
    dm_fps_state = NULL;
    goal = 60; platform_refresh = 16666667;
    fail_setup = 3; run_frames(); assert(retry_pending && available && usable_rate == 0);
    retry_pending = 0; fail_setup = 0; run_frames(); assert(captures > 0 && usable_rate == 60);
    fail_setup = 1;
    for (int i = 1; i <= 12; ++i) present_game_frame(NULL, NULL, 1.0/30, i, 5000000000ull + i * 33333334ull, 0);
    assert(last_outcome == FG_SETUP_FAILED && usable_rate == 0);
    fail_setup = 0; g_set_framegen = 0; run_frames();
    assert(usable_rate == 0 && captures == 0);
    fail_setup = 2; g_set_framegen = 1; run_frames();
    assert(!available && usable_rate == 0 && captures == 0 && histories == 0);
    assert(framegen_followup_deadline(1000000000ull, .025) == 1025000000ull);
    assert(forgets > 0);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix='nx2a_fg_no_timing_') as tmp:
            c, exe = Path(tmp) / 'check.c', Path(tmp) / 'check'
            c.write_text(harness, encoding='utf-8')
            result = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', str(c), '-lm', '-o', str(exe)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            result = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)

    def test_framegen_tracks_render_cadence(self):
        cc = shutil.which('cc') or shutil.which('clang')
        if not cc:
            self.skipTest('a C compiler is needed for the frame cadence check')
        src = SOURCE.read_text(encoding='utf-8')
        start = src.index('enum framegen_outcome {')
        cadence = src[start:src.index('static framegen_cadence g_fg_cadence;', start)]
        harness = r'''
#include <assert.h>
#include <math.h>
#include <stdint.h>
''' + cadence + r'''
int main(void) {
    const uint64_t refresh = 16666667;
    assert(framegen_output_rate(60, refresh) == 60);
    assert(framegen_output_rate(60, 11111111) == 60);
    assert(framegen_output_rate(60, 20833333) == 48);
    assert(framegen_output_rate(0, 11111111) == 90);
    framegen_cadence budget = {.interval_ns = 25000000};
    assert(framegen_pair_budget(&budget, 60) == 0 && framegen_pair_budget(&budget, 60) == 1);
    // Smoothed input near 30 fps crosses the full-pair threshold in both directions.
    int pairs = 0;
    for (int i = 0; i < 100; ++i) {
        budget.interval_ns = i % 2 ? 33800000 : 32800000;
        pairs += framegen_pair_budget(&budget, 60);
    }
    assert(pairs == 99);  // 3.33 seconds at 60 Hz fit 100 real frames and 99 midpoints
    framegen_cadence cadence = {0};
    uint64_t now = 1000000000;
    for (int i = 0; i < 4; ++i, now += 50000000)
        assert(framegen_step(&cadence, now, refresh) == 0);
    assert(fabs(framegen_step(&cadence, now, refresh) - 0.025) < 1e-9);
    for (int i = 0; i < 2; ++i) {
        now += 50000000;
        assert(framegen_frame_step(&cadence, now, refresh, 1) == 0);
        assert(cadence.stable == 4);
    }
    now += 50000000;
    assert(framegen_frame_step(&cadence, now, refresh, 0) > 0);
    for (int i = 0; i < 4; ++i) {
        now += 50000000;
        assert(framegen_frame_step(&cadence, now, refresh, 1) == 0);
    }
    assert(cadence.stable == 0 && cadence.queued_frames == 3);
    for (int i = 0; i < 4; ++i) {
        now += 50000000;
        assert(framegen_frame_step(&cadence, now, refresh, 0) == 0);
    }
    now += 50000000;
    assert(framegen_frame_step(&cadence, now, refresh, 0) > 0);
    now += 54000000;
    assert(fabs(framegen_step(&cadence, now, refresh) - 0.0255) < 1e-9);

    now += 101000000;
    assert(framegen_step(&cadence, now, refresh) == 0);
    assert(cadence.outcome == FG_STALL);
    for (int i = 0; i < 3; ++i) {
        now += 50000000;
        assert(framegen_step(&cadence, now, refresh) == 0);
    }
    now += 50000000;
    assert(framegen_step(&cadence, now, refresh) > 0);
    // Two short intervals and their recovery span three native periods.
    // The second still qualifies against the original 22.2 ms estimate. The first normal frame pairs.
    for (int rate = 30; rate <= 60; rate += 15) {
        const uint64_t r = 1000000000ull / (2 * rate), per = 2 * r, start = now;
        framegen_cadence burst = {.interval_ns = per, .stable = 4, .last_ns = start};
        uint64_t short_ns = per * 45 / 100;
        assert(!framegen_step(&burst, start + short_ns, r));
        assert(!framegen_step(&burst, start + 2 * short_ns, r));
        assert(burst.short_count == 2 && burst.stable == 4);
        assert(framegen_step(&burst, start + 3 * per, r) > 0);
        assert(burst.short_count == 0 && burst.interval_ns == per && framegen_pair_budget(&burst, 2 * rate) == 1);
        assert(!framegen_step(&burst, start + 3 * per + short_ns, r));
        assert(!framegen_step(&burst, start + 3 * per + 2 * short_ns, r));
        framegen_cadence interrupted = burst;
        assert(!framegen_step(&interrupted, interrupted.last_ns + 101000000, r));
        assert(interrupted.outcome == FG_STALL && !interrupted.stable && !interrupted.short_count);
        interrupted = burst;
        assert(!framegen_step(&interrupted, interrupted.last_ns - 1, r));
        assert(interrupted.outcome == FG_WARMUP && !interrupted.short_count);
        assert(!framegen_step(&burst, start + 3 * per + 3 * short_ns, r));
        assert(burst.outcome == FG_BUNCHED && !burst.stable && !burst.short_count);
    }
    assert(framegen_step(&cadence, now + 10000000, refresh) == 0);  // bunched input
    assert(cadence.outcome == FG_BUNCHED);
    assert(framegen_step(&cadence, 0, refresh) == 0);  // pause or backlog
    assert(framegen_step(&cadence, now + 50000000, refresh) == 0);
    assert(cadence.outcome == FG_WARMUP);

    cadence = (framegen_cadence){0};
    for (int i = 0; i < 12; ++i, now += refresh)
        assert(framegen_step(&cadence, now, refresh) == 0);  // no spare refresh at 60 real fps
    cadence = (framegen_cadence){0};
    for (int i = 0; i < 4; ++i, now += 33333333)
        assert(framegen_step(&cadence, now, refresh) == 0);
    assert(fabs(framegen_step(&cadence, now, refresh) - refresh / 1e9) < 1e-9);
    // A brief burst around a sustainable 30 fps cadence keeps its history.
    for (int i = 0; i < 3; ++i) {
        now += 28000000;
        assert(fabs(framegen_step(&cadence, now, refresh) - refresh / 1e9) < 1e-9);
    }
    now += 49200000;
    assert(framegen_step(&cadence, now, refresh) > 0);
    // Sustained input above half the refresh rate can keep a fractional cadence.
    cadence.interval_ns = 31000000;
    for (int i = 0; i < 6; ++i) {
        now += 31000000;
        assert(framegen_step(&cadence, now, refresh) > 0);
    }
    assert(framegen_step(&cadence, now + 33333333, 0) == 0);
    assert(framegen_followup_deadline(1000000000ull, 0.025) == 1025000000ull);
    assert(framegen_followup_deadline(0, 0.025) == 0);
    assert(framegen_followup_deadline(1000000000ull, 0) == 0);
    assert(framegen_followup_deadline(1000000000ull, -0.1) == 0);
    assert(framegen_followup_deadline(1000000000ull, 0.1) == 0);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix='nx2a_framegen_cadence_') as tmp:
            c, exe = Path(tmp) / 'check.c', Path(tmp) / 'check'
            c.write_text(harness, encoding='utf-8')
            result = subprocess.run([cc, '-std=c11', '-Wall', '-Wextra', '-Werror', str(c), '-lm', '-o', str(exe)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            result = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_present_cadence_recovers_from_gpu_timestamp_spike(self):
        cc = shutil.which('cc') or shutil.which('clang')
        if not cc:
            self.skipTest('a C compiler is needed for the pacing check')
        src = SOURCE.read_text(encoding='utf-8')
        harness = r'''
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#define VKLOG(...) do { if (0) fprintf(stderr, __VA_ARGS__); } while (0)
#define VK_SUCCESS 0
typedef struct { uint64_t refreshDuration; } VkRefreshCycleDurationGOOGLE;
typedef struct {
    uint32_t presentID;
    uint64_t desiredPresentTime, actualPresentTime, earliestPresentTime, presentMargin;
} VkPastPresentationTimingGOOGLE;
static struct { int has_dtiming, dev; } V = {1, 0};
static int g_swap = 1;
static uint32_t g_nsimg = 4, g_pace_id;
static uint64_t g_refresh_ns, g_pace_target, g_pace_ideal, g_pace_anchor, g_pace_n, g_pace_resync, g_pace_slip;
static int g_pace_on = 1;
static uint64_t now = 10000000000ull;
static double gpu_ms;
static uint64_t mono_ns(void) { return now; }
double vk_gpu_ms_recent(void) { return gpu_ms; }
static int vkGetRefreshCycleDurationGOOGLE(int dev, int swap, VkRefreshCycleDurationGOOGLE *cycle) {
    (void)dev; (void)swap; cycle->refreshDuration = g_refresh_ns; return VK_SUCCESS;
}
static int vkGetPastPresentationTimingGOOGLE(int dev, int swap, uint32_t *count, VkPastPresentationTimingGOOGLE *frames) {
    (void)dev; (void)swap; (void)frames; *count = 0; return VK_SUCCESS;
}
static void present_time_record(uint32_t id, uint64_t ns) { (void)id; (void)ns; }
static int fg_enabled;
static int dm_framegen_enabled(void) { return fg_enabled; }
static int framegen_display_clock(void) { return V.has_dtiming && g_pace_anchor && g_refresh_ns; }
''' + csrc.between(src, 'typedef struct { uint64_t ideal, target', 'static uint64_t g_refresh_ns') + csrc.function(src, 'static uint64_t pace_snap(') + csrc.function(src, 'static uint64_t pace_cadence(') + csrc.between(src, 'static uint64_t pace_fg_slot(', 'static uint64_t pace_desired(') + csrc.function(src, 'static uint64_t pace_desired(') + r'''
int main(void) {
    const uint64_t refreshes[] = {16666667, 8333333};
    for (unsigned i = 0; i < sizeof refreshes / sizeof refreshes[0]; ++i) {
        uint64_t refresh = g_refresh_ns = refreshes[i];
        g_pace_anchor = now;
        g_cad = (pace_cad){0};
        g_pace_target = 0;
        gpu_ms = 12;
        uint64_t ordinary = pace_desired(1.0 / 30, 0, 0, 0);
        assert(ordinary == pace_snap(now + 15000000 + refresh + refresh / 2, g_pace_anchor, refresh) - refresh / 2);

        // FSR4's first context load once put a 5.3 s sample in the GPU timing.
        gpu_ms = 5325;
        now += 33333333;
        uint64_t spike = pace_desired(1.0 / 30, 0, 0, 0);
        assert(spike > now && spike <= now + (g_nsimg + 2) * refresh);

        // The upstream ordinary-frame pull-in path must also discard an old outlier.
        gpu_ms = 12;
        g_cad.target = g_cad.ideal = now + 5300000000ull;
        ordinary = pace_desired(1.0 / 30, 0, 0, 0);
        assert(ordinary > now && ordinary <= now + (g_nsimg + 2) * refresh);

        // Recover even if a stale target was already far ahead of the display.
        gpu_ms = 12;
        g_pace_target = g_pace_ideal = now + 5300000000ull;
        uint64_t half = refresh * (i + 1);
        double step = half / 1e9;
        uint64_t midpoint = pace_desired(step, 1, 0, 0);
        uint64_t original = pace_desired(step, 0, 1, 0);
        assert(midpoint > now && midpoint <= now + 3 * refresh);
        assert(original == midpoint + half);
        now += 2 * half;
        assert(pace_desired(step, 1, 0, 0) == original + half);
    }
    // 45 real FPS on a 90 Hz grid. Compare the actual pair timestamps with
    // the unmodified history-only path from exactly the same scheduler state.
    uint64_t r = g_refresh_ns = 11111111;
    double period = r / 1e9;
    uint64_t anchor = g_pace_anchor = now;
    gpu_ms = 4; fg_enabled = 1;
    g_pace_target = g_pace_ideal = anchor;
    now += 12 * 1000000;
    uint64_t slot = pace_early_midpoint(now);
    assert(slot == anchor + 3*r);
    uint64_t old_real = pace_desired(period, 0, 0, 0);
    // The real-only frame uses the framegen pacer in production even without a midpoint.
    g_pace_target = g_pace_ideal = anchor;
    uint64_t mid = pace_desired(period, 1, 0, slot);
    uint64_t real = pace_desired(period, 0, 1, 0);
    assert(real == mid + r && real == old_real);
    // The previous frame owns the adjacent refresh, or the GPU misses the spare slot.
    g_pace_target = g_pace_ideal = anchor + 3*r;
    assert(pace_early_midpoint(now) == 0);
    g_pace_target = g_pace_ideal = anchor;
    now = anchor + 16*1000000;
    assert(pace_early_midpoint(now) == 0);
    gpu_ms = 40;
    assert(pace_early_midpoint(now) == 0);
    g_pace_target = 0;
    assert(pace_early_midpoint(now) == 0);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix='nx2a_present_pacing_') as tmp:
            c, exe = Path(tmp) / 'check.c', Path(tmp) / 'check'
            c.write_text(harness, encoding='utf-8')
            result = subprocess.run([cc, '-std=c11', str(c), '-lm', '-o', str(exe)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            result = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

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
    present_time_begin(tk, 0, 0); g_lat[tk % PRES_TIMES].call = 1000000000ull;
    lat_mark(tk, 1); lat_mark(tk, 2); lat_mark(tk, 3);
    g_lat[tk % PRES_TIMES].deq = 1001000000ull; g_lat[tk % PRES_TIMES].acq = 1002000000ull; g_lat[tk % PRES_TIMES].qp = 1003000000ull;
    present_time_map(id, tk, 0); present_time_record(id, 1020000000ull);
}
int main(void) {
    for (uint64_t i = 0; i < 599; i++) lat_frame(1000 + i, (uint32_t)(5000 + i));
    assert(g_logs == 0);
    lat_frame(1599, 5599);   // the 600th: one line, the stages as measured
    assert(g_logs == 1 && strstr(g_log, "present call to on screen 20.0 / 20.0") && strstr(g_log, "queued for the present thread 1.0 / 1.0")
           && strstr(g_log, "waiting for a swapchain image 1.0 / 1.0") && strstr(g_log, "blit and present call 1.0 / 1.0") && strstr(g_log, "held for the display 17.0 / 17.0"));
    present_time_begin(1700, 0, 0); present_time_map(5700, 1700, 0); present_time_record(5700, 1);   // a frame the present thread never took counts for nothing
    present_time_reset();
    g_real_displayed = g_generated_displayed = 0;
    memset(&g_real_latency, 0, sizeof g_real_latency);
    assert(present_time_get(0) == 0);
    assert(present_time_get(1) == 0);
    present_time_begin(1, 0, 950000000ull);
    assert(present_time_get(1) == 0);  // queued is not displayed
    present_time_map(42, 1, 0);
    present_time_begin(2, 0, 1980000000ull);
    present_time_map(43, 2, 0);
    present_time_record(43, 2000000000ull);  // results need not be in ticket order
    present_time_record(42, 1000000000ull);
    assert(present_time_get(1) == 1);
    assert(present_time_get(2) == 2);
    assert(g_real_latency.samples == 2 && g_real_latency.total_ns == 70000000ull && g_real_latency.max_ns == 50000000ull);
    present_time_record(43, 0);
    assert(present_time_get(2) == 2);
    present_time_map(44, 0, 0);  // a menu redraw has a Vulkan ID but no game ticket
    present_time_record(44, 3000000000ull);
    assert(present_time_get(2) == 2);
    assert(present_time_get(0) == 0);
    assert(g_real_displayed == 2 && g_generated_displayed == 0);
    present_time_map(45, 0, 1);
    present_time_record(45, 3500000000ull);
    present_time_record(45, 3500000000ull);  // driver feedback may be repeated
    assert(g_real_displayed == 2 && g_generated_displayed == 1);
    assert(g_real_latency.samples == 2);
    assert(present_time_get(2) == 2 && present_time_get(0) == 0);

    present_time_begin(3, 0, 0);
    present_time_map(42 + PRES_TIMES, 3, 0);
    present_time_record(42, 9000000000ull);  // overwritten Vulkan ID mapping
    assert(present_time_get(3) == 0);
    present_time_record(42 + PRES_TIMES, 3000000000ull);
    assert(present_time_get(3) == 3);
    present_time_begin(1 + PRES_TIMES, 0, 0);
    present_time_map(200, 1, 0);  // a delayed result must not overwrite a newer ticket
    present_time_record(200, 9000000000ull);
    assert(present_time_get(1) == 0);
    assert(present_time_get(1 + PRES_TIMES) == 0);

    present_time_begin(5, 7000000000ull, 0);  // no display times: the hand-over time stands in at once
    assert(present_time_get(5) == 7);
    present_time_reset();
    assert(present_time_get(2) == 0);
    present_time_begin(3, 0, 0);
    present_time_record(42 + PRES_TIMES, 9000000000ull);  // old swapchain feedback
    assert(present_time_get(3) == 0);
    present_time_map(UINT32_MAX, 3, 0);
    present_time_record(UINT32_MAX, 3000000000ull);
    assert(present_time_get(3) == 3);
    present_time_begin(4, 0, 0);
    present_time_map(0, 4, 0);  // Vulkan's 32-bit present ID may wrap
    present_time_record(0, 4000000000ull);
    assert(present_time_get(4) == 4);
    present_time_begin(5, 0, 0);  // failed, headless or unsupported presents get no result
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


if __name__ == '__main__':
    unittest.main()
