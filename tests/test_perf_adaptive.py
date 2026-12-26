"""Exercise the Android adaptive controller's recovery using its actual C code."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import csrc  # noqa: E402


SOURCE = Path(__file__).resolve().parents[1] / 'nxnative/dm/android/perf_android.c'


class AdaptiveFrameRate(unittest.TestCase):
    def test_downshift_veto_allows_median_recovery(self):
        cc = shutil.which('cc') or shutil.which('clang')
        if not cc:
            self.skipTest('a C compiler is required')
        src = SOURCE.read_text(encoding='utf-8')
        controller = csrc.between(src, 'static const int64_t STEPS[]', '// hle_nvn.c, the first acquire')
        hint, shown = controller.index('// The frame\'s work to the CPU hint'), controller.index('// The frames\' time on screen')
        controller = controller[:hint] + controller[shown:]   # without hint_report: the Android hint API (H, g_hint), called only from dm_perf_frame
        weak = '__attribute__((weak)) uint64_t dm_nvn_interval_changes(void) { return 0; }'
        self.assertIn(weak, controller)
        controller = controller.replace(weak, 'static uint64_t g_test_itv; uint64_t dm_nvn_interval_changes(void) { return g_test_itv; }')   # the game's interval changes, set by the test
        ceiling = '__attribute__((weak)) int dm_fps_ceiling(void) { return 0; }'
        self.assertIn(ceiling, controller)
        controller = controller.replace(ceiling, 'static int g_test_ceiling; int dm_fps_ceiling(void) { return g_test_ceiling; }')   # the pause menu's Frame rate row, set by the test
        harness = r'''
#include <assert.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define LOG(...) do { if (0) printf(__VA_ARGS__); } while (0)
#ifdef _WIN32  // MinGW (the Windows release runner) has no setenv; "NAME=" removes the variable
static int setenv(const char *k, const char *v, int o) { char s[256]; (void)o; snprintf(s, sizeof s, "%s=%s", k, v); return _putenv(s); }
static int unsetenv(const char *k) { char s[256]; snprintf(s, sizeof s, "%s=", k); return _putenv(s); }
#endif
''' + csrc.PACING_INCLUDE + controller + r'''
static int64_t mixed_work(int i) { return i % 64 < 48 ? 15000000 : 27000000; }
// A GPU whose governor lowers the clock with the slack (#154): the work is 80% of the period it runs at, whatever the scene. heavy: 60 fps really does not fit
static int64_t trap(int64_t now, double s, int heavy, int *tries) {
    for (int64_t end = now + (int64_t)(s * 1e9); now < end; ) {
        int was = g_step; int64_t per = STEPS[g_step], work = heavy ? 20000000 : per * 8 / 10;
        dm_perf_present(heavy && !g_step ? 33.3 : per / 1e6);
        adapt_frame(work, now); now += heavy && !g_step ? 33300000 : per;
        if (g_step < was) ++*tries;
    }
    return now;
}
static int stuck(int retry) {
    int64_t t = 1000000000ll; int tries = 0;
    g_step = 1; g_last_change = t; g_last_up = 0; g_nwork = g_nshown = 0;
    if (!retry) { trap(t, 600, 0, &tries); assert(g_step == 1 && tries == 0); return 0; }   // the trap itself: 32 ms of 40 fps work never fits 16.7 again
    t = trap(t, 9, 0, &tries); assert(g_step == 1);
    t = trap(t, 3, 0, &tries); assert(g_step == 0 && tries == 1);
    t = trap(t, 120, 0, &tries); assert(g_step == 0 && tries == 1);   // and it stays
    // a scene that does not fit: the tries at 60 fps get rare (10, 20, 40, ... 300 s apart)
    tries = 0; t = trap(t, 600, 1, &tries); assert(tries >= 4 && tries <= 6);
    tries = 0; t = trap(t, 1200, 1, &tries); assert(tries >= 3 && tries <= 4 && g_try_hold == 300000000000ll);
    // a rate that held for a minute takes the wait back to the shortest
    g_step = 0; g_last_change = g_last_up = t; t = trap(t, 61, 0, &tries); assert(g_step == 0);
    t = trap(t, 6, 1, &tries); assert(g_step == 1 && g_try_hold <= 10000000000ll);
    // frames late at the rate they have: no try
    g_nwork = g_nshown = 0; g_last_change = t; tries = 0;
    for (int i = 0; i < 2000; i++) { dm_perf_present(i % 8 ? 25 : 50); adapt_frame(24000000, t += 25000000); assert(g_step == 1); }
    return 0;
}
int main(int argc, char **argv) {
    int median = argc > 1 && !strcmp(argv[1], "median");
    setenv("DM_ADAPT_RETRY", argc > 1 && !strcmp(argv[1], "retry") ? "10" : "0", 1);
    if (argc > 1 && !median) { unsetenv("DM_FPS_PIN"); unsetenv("DM_ADAPTIVE_FPS"); unsetenv("DM_ADAPT_UP_PCT"); game_mode_sync(); return stuck(!strcmp(argv[1], "retry")); }
    unsetenv("DM_FPS_PIN"); unsetenv("DM_ADAPTIVE_FPS");
    if (median) setenv("DM_ADAPT_UP_PCT", "50", 1); else unsetenv("DM_ADAPT_UP_PCT");
    game_mode_sync();   // presenting-frame policy initialization
    assert(dm_present_period_adapt(16666667) == 16666667);
    // launch: the first frame starts the four-second settle, so slow start-up frames step nothing down
    for (int i = 0; i < 64; i++) g_work_hist[i] = 30000000;
    g_nwork = 64;
    adapt_frame(30000000, 500000000ll);
    assert(g_step == 0 && g_last_change == 500000000ll);
    adapt_frame(30000000, 3000000000ll);
    assert(g_step == 0);
    g_step = 1; g_last_change = 1000000000ll; g_up_hold = 20000000000ll;
    g_nwork = 64; g_nshown = 64;
    for (int i = 0; i < 64; i++) g_work_hist[i] = mixed_work(i);
    assert(work_pct(50) == 15000000 && work_pct(90) == 27000000);
    adapt_frame(mixed_work(0), 2000000000ll);  // four-second settling hold
    assert(g_step == 1 && g_ok_frames == 0);
    for (int i = 1; i <= 121; i++) adapt_frame(mixed_work(i), 6000000000ll + i * 25000000ll);
    assert(g_step == 1);  // the longer recovery hold still applies
    assert(g_held_back == 121);
    assert(g_ok_frames == (median ? 121 : 0));
    adapt_frame(mixed_work(122), 21000000000ll);
    assert(g_step == (median ? 0 : 1));  // default p90 policy stays at 40

    g_step = 0; g_last_change = g_last_up = 21000000000ll;
    g_nwork = 64; g_nshown = 64;
    for (int i = 0; i < 64; i++) { g_work_hist[i] = 19000000; g_late[i] = i < 7; }
    adapt_frame(19000000, 24000000000ll);
    assert(g_step == 0);  // no early downshift within four seconds
    adapt_frame(19000000, 26000000000ll);
    assert(g_step == 1 && g_last_change == 26000000000ll);
    assert(g_up_hold == 40000000000ll);  // a failed recovery doubles the hold
    assert(g_nwork == 0 && g_nshown == 0 && g_ok_frames == 0);

    // a game that flips its own present interval under our 40 fps step (its own 60/30 controller) goes back to the top step for good
    g_last_change = 26000000000ll;   // (the changes are counted from the last frame at the top step)
    adapt_frame(19000000, 26100000000ll);
    g_test_itv += 5; adapt_frame(19000000, 26600000000ll);
    assert(g_step == 1 && !g_game_paces);   // five changes: not yet
    g_test_itv += 1; adapt_frame(19000000, 26900000000ll);
    assert(g_step == 0 && g_game_paces);
    g_nwork = 64; g_nshown = 64; for (int i = 0; i < 64; i++) { g_work_hist[i] = 30000000; g_late[i] = 1; }
    adapt_frame(30000000, 40000000000ll);
    assert(g_step == 0);   // no more steps
    assert(dm_present_period_adapt(16666667) == 16666667);
    // the pause menu's Frame rate row: 30 and back to 60 both hold at the next present, also with g_game_paces set, and the settle starts again
    g_test_ceiling = 30; assert(dm_present_period_adapt(16666667) == 33333333 && g_step == 2);
    adapt_frame(5000000, 41000000000ll); assert(g_last_change == 41000000000ll);
    g_test_ceiling = 0; assert(dm_present_period_adapt(16666667) == 16666667 && g_step == 0 && !g_last_change && !g_nwork && !g_nshown);
    atomic_store(&g_game_paces, 0);
    g_test_ceiling = 30; dm_present_period_adapt(16666667); g_test_ceiling = 0; assert(dm_present_period_adapt(16666667) == 16666667);
    adapt_frame(5000000, 42000000000ll); assert(g_step == 0 && g_last_change == 42000000000ll);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix='nx2a_adaptive_') as tmp:
            c = Path(tmp) / 'check.c'
            exe = Path(tmp) / 'check'
            c.write_text(harness, encoding='utf-8'); csrc.pacing_files(tmp)   # perf_android.c asks dm_pacing.c
            result = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-I' + tmp, str(c), '-o', str(exe)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            for args in ([], ['median'], ['retry'], ['no-retry']):
                with self.subTest(policy=args or 'default'):
                    result = subprocess.run([str(exe), *args], capture_output=True, text=True)
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == '__main__':
    unittest.main()
