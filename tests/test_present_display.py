"""The pause menu's Display (Fit, Fill, Stretch) and DM_PRESENT_ASPECT: the picture's place in the window (overlay_layout.h ov_fit, as gfx_vk_present.c
present_window uses it), the signed picture rectangle the front end's touches read, the menu row's steps and settings.txt, without a device.
Fit and Fill and the aspect switch came from minhoag's #660; Stretch is new (issue #750)."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import csrc   # noqa: E402

from porter.upstream import android_profile   # noqa: E402

DM = Path(__file__).resolve().parents[1] / 'nxnative/dm'


class PresentDisplay(unittest.TestCase):
    def build(self, harness, tmp):
        cc = shutil.which('cc') or shutil.which('clang')
        if not cc: self.skipTest('a C compiler is needed for the picture geometry check')
        (tmp / 'android_profile.h').write_text(android_profile.header(None), encoding='utf-8')
        c, exe = tmp / 'check.c', tmp / 'check'
        c.write_text(harness, encoding='utf-8')
        r = subprocess.run([cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', f'-I{tmp}', f'-I{DM / "android"}', f'-I{DM / "host"}', str(c), '-lm', '-o', str(exe)],
                           capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        return exe

    def test_geometry(self):
        present = csrc.read('nxnative/dm/android/gfx_vk_present.c')
        pic = csrc.between(present, 'static _Atomic int32_t g_pic[4]', '__attribute__((weak)) int dm_overlay_visible(void)', 'gfx_vk_present.c')
        aspect = csrc.function(present, 'static double present_aspect(void) {', 'gfx_vk_present.c')
        harness = r'''
#include <assert.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "overlay_layout.h"
int dm_ui_zh(void) { return 0; }
int dm_external_active(void) { return 0; }
int dm_overlay_dpi(void) { return 0; }
#define VKLOG(...) ((void)0)
''' + pic + aspect + r'''
static int eq(const int a[4], int x, int y, int w, int h) { return a[0] == x && a[1] == y && a[2] == w && a[3] == h; }
int main(int argc, char **argv) {
    int p[4], d[4], s[4];
    (void)argv; if (argc == 2) { printf("%.4f\n", present_aspect()); return 0; }   // (the env switch, read once)
    // Fit is the present pass's old placement, to the pixel, for every window and frame size (the default must not move anything)
    int frames[][2] = {{1920, 1080}, {1280, 720}, {1600, 900}, {1280, 1024}, {1, 1}}, wins[][2] = {{2400, 1080}, {2560, 1600}, {1080, 2400}, {3040, 1904}, {2184, 1968}, {7, 3}};
    for (int f = 0; f < 5; f++) for (int w = 0; w < 6; w++) {
        int cw = frames[f][0], ch = frames[f][1], W = wins[w][0], H = wins[w][1];
        double sc = fmin((double)W / cw, (double)H / ch); int dw = (int)(cw * sc), dh = (int)(ch * sc), dx = (W - dw) / 2, dy = (H - dh) / 2;
        if (dw < 1) dw = 1;
        if (dh < 1) dh = 1;
        ov_fit(OV_FIT, 0, cw, ch, W, H, p, d, s);
        assert(eq(d, dx, dy, dw, dh) && eq(p, dx, dy, dw, dh) && eq(s, 0, 0, cw, ch));
    }
    // a 16:9 frame on a 20:9 phone: Fit with bars at the sides; Fill as wide as the window, its top and bottom cut; Stretch the whole frame over the whole window
    ov_fit(OV_FIT, 0, 1920, 1080, 2400, 1080, p, d, s); assert(eq(d, 240, 0, 1920, 1080) && eq(s, 0, 0, 1920, 1080));
    ov_fit(OV_FILL, 0, 1920, 1080, 2400, 1080, p, d, s);
    assert(eq(p, 0, -135, 2400, 1350) && eq(d, 0, 0, 2400, 1080) && eq(s, 0, 108, 1920, 864));
    ov_fit(OV_STRETCH, 0, 1920, 1080, 2400, 1080, p, d, s); assert(eq(p, 0, 0, 2400, 1080) && eq(d, 0, 0, 2400, 1080) && eq(s, 0, 0, 1920, 1080));
    // on a 16:10 tablet: Fill cuts the sides
    ov_fit(OV_FILL, 0, 1920, 1080, 2560, 1600, p, d, s); assert(eq(d, 0, 0, 2560, 1600) && s[1] == 0 && s[3] == 1080 && s[0] > 0 && s[0] + s[2] < 1920 && p[0] < 0);
    // an ultrawide mod's 21:9 scene squeezed into the 16:9 frame (DM_PRESENT_ASPECT 21:9) on a 20:9 phone: Fit is as wide as the window with thin bars
    // above and below; Fill as tall as the window with the sides cut; Stretch ignores the aspect
    double uw = 21.0 / 9;
    ov_fit(OV_FIT, uw, 1920, 1080, 2400, 1080, p, d, s); assert(d[0] == 0 && d[2] == 2400 && d[1] > 0 && d[3] < 1080 && abs(d[2] * 9 - d[3] * 21) < 30 && eq(s, 0, 0, 1920, 1080));
    ov_fit(OV_FILL, uw, 1920, 1080, 2400, 1080, p, d, s); assert(eq(d, 0, 0, 2400, 1080) && p[2] == 2520 && p[0] == -60 && s[1] == 0 && s[3] == 1080 && s[0] > 0);
    ov_fit(OV_STRETCH, uw, 1920, 1080, 2400, 1080, p, d, s); assert(eq(d, 0, 0, 2400, 1080) && eq(s, 0, 0, 1920, 1080));
    // the area above the gamepad's band (a portrait window): every mode stays inside it
    for (int m = 0; m < OV_DISPLAY_N; m++) {
        ov_fit(m, 0, 1920, 1080, 800, 600, p, d, s);
        assert(d[0] >= 0 && d[1] >= 0 && d[0] + d[2] <= 800 && d[1] + d[3] <= 600 && s[0] >= 0 && s[1] >= 0 && s[0] + s[2] <= 1920 && s[1] + s[3] <= 1080 && s[2] > 0 && s[3] > 0);
    }
    // a frame's crop that rounds to nothing still shows a pixel
    ov_fit(OV_FILL, 0, 4, 1, 1, 1000, p, d, s); assert(s[2] >= 1 && s[3] >= 1 && d[2] >= 1 && d[3] >= 1);
    // the picture's place, Fill's corner outside the window, goes to the front end signed (a tap under the finger is that point of the game's touch screen)
    float r[4]; vk_pic_set(-0.025f, -0.125f, 1.05f, 1.25f); dm_picture_rect(r);
    assert(fabsf(r[0] + 0.025f) < 1e-5f && fabsf(r[1] + 0.125f) < 1e-5f && fabsf(r[2] - 1.05f) < 1e-5f && fabsf(r[3] - 1.25f) < 1e-5f);
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix='nx2a_display_') as t:
            exe = self.build(harness, Path(t))
            r = subprocess.run([str(exe)], capture_output=True, text=True); self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            import os
            for value, want in (('', '0.0000'), ('21:9', '2.3333'), ('43:18', '2.3889'), ('32:9', '3.5556'), ('0:9', '0.0000'), ('21:9x', '0.0000'), ('nan:9', '0.0000'), ('100:1', '0.0000')):
                with self.subTest(aspect=value):
                    r = subprocess.run([str(exe), 'aspect'], capture_output=True, text=True, env={**os.environ, 'DM_PRESENT_ASPECT': value})
                    self.assertEqual((r.returncode, r.stdout.strip()), (0, want), r.stderr)

    def test_menu_row_and_setting(self):
        front = csrc.read('nxnative/dm/android/front_android.c')
        load = csrc.between(front, '        else if (sscanf(line, "display=%d", &v) == 1)', '\n', 'front_android.c settings_load')
        harness = r'''
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "overlay_layout.h"
int dm_ui_zh(void) { return 0; }
int dm_external_active(void) { return 0; }
int dm_overlay_dpi(void) { return 0; }
static _Atomic int g_set_display, g_fps_ver; static int saves, taps, redraws;
static void settings_save(void) { saves++; }
static void dm_haptics_android_tap(void) { taps++; }
static void dm_overlay_redraw(void) { redraws++; }
''' + csrc.function(front, 'static void menu_display(int v) {', 'front_android.c') + r'''
static void load(const char *line) { int v; if (0) {}
''' + load + r'''
}
int main(void) {
    assert(OV_FIT == 0 && OV_FILL == 1 && OV_STRETCH == 2 && OV_DISPLAY_N == 3);
    menu_display(OV_STRETCH); assert(g_set_display == OV_STRETCH && saves == 1 && taps == 1 && redraws == 1 && g_fps_ver == 1);
    menu_display(OV_STRETCH); assert(saves == 1 && g_fps_ver == 1);   // (no change, nothing redrawn)
    menu_display(OV_STRETCH + 1); assert(g_set_display == OV_STRETCH && saves == 1);   // a controller's right on the last value stays there
    menu_display(-1); assert(g_set_display == OV_FIT && saves == 2 && g_fps_ver == 2);
    load("display=1\n"); assert(g_set_display == OV_FILL);
    load("display=7\n"); assert(g_set_display == OV_FIT);   // an unknown value is the default
    return 0;
}
'''
        with tempfile.TemporaryDirectory(prefix='nx2a_display_menu_') as t:
            exe = self.build(harness, Path(t))
            r = subprocess.run([str(exe)], capture_output=True, text=True); self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn('display=%d\\n', front)   # settings_save writes it
        self.assertIn("'display': ('0', '1', '2')", (DM / 'android/tools/android_profile.py').read_text(encoding='utf-8'))   # also a profile setting


if __name__ == '__main__':
    unittest.main()
