"""The movie decoder's native texture output into a B G R A texture (hle_movie.c md_out_tex): red and blue change places, an R G B A texture gets the picture as it is."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

import sys; sys.path.insert(0, str(Path(__file__).resolve().parent))
import csrc   # noqa: E402

HARNESS = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int said, fails;
#define LOG(...) (said++, printf(__VA_ARGS__), putchar('\n'))
#define MD_TRACE(d, n, ...) ((void)(d))
typedef struct { int w, h, red_img, red_dec; uint8_t *bgra; size_t bgra_cap; struct { uint8_t *frm; int pic; } out[2]; } mdec_t;
static uint8_t object[8], screen[64]; static int format, writes; static size_t row_bytes;
static uint8_t *data_of(void *b) { (void)b; return object; }
static size_t cap_of(void *b) { (void)b; return sizeof object; }
static struct { uint8_t *(*data)(void *); size_t (*cap)(void *); void *(*nvn_sync)(void *); } G = {data_of, cap_of, NULL};
#define guest_sym(name) NULL
static int nvn_host_signal_sync(void *s) { (void)s; return 0; }
static int nvn_host_write_texture(const void *t, const void *src, int w, int h, size_t row, int *tw, int *th) {
    (void)t; if (tw) *tw = 2; if (th) *th = 2;
    if (src) { writes++; row_bytes = row; for (int y = 0; y < h; y++) memcpy(screen + y * 8, (const uint8_t *)src + y * row, (size_t)w * 4); }
    return format;
}
CUT
static void want(const char *name, int f, int swapped, int logs) {
    // the picture is wider than the texture: the row stride stays the picture's
    uint8_t pic[3 * 2 * 4]; for (int i = 0; i < (int)sizeof pic; i++) pic[i] = (uint8_t)(i + 1);
    mdec_t d = {0}; d.w = 3; d.h = 2; d.out[1].frm = pic; d.out[1].pic = 1;
    format = f; said = writes = 0;
    for (int again = 0; again < 2; again++) {   // the same output asked for twice
        memset(screen, 0, sizeof screen);
        if (md_out_tex(&d, 1, object)) { printf("%s: failed\n", name); fails++; }
        for (int y = 0; y < 2; y++) for (int x = 0; x < 2; x++) for (int c = 0; c < 4; c++) {
            int from = swapped && c != 1 && c != 3 ? 2 - c : c, w = (y * 3 + x) * 4 + from + 1, g = screen[y * 8 + x * 4 + c];
            if (w != g) { printf("%s: pixel %d,%d byte %d: want %d, got %d\n", name, x, y, c, w, g); fails++; }
        }
    }
    if (said != logs || writes != 2 || row_bytes != 12) { printf("%s: %d log lines, %d writes, row %d\n", name, said, writes, (int)row_bytes); fails++; }
    d.out[1].pic = 0; md_out_tex(&d, 1, object);
    if (writes != 2) { printf("%s: an output without a picture was written\n", name); fails++; }
    free(d.bgra);
}
int main(void) {
    want("RGBA8", 0x25, 0, 0); want("RGBA8_SRGB", 0x38, 0, 0); want("RGBX8", 0x6d, 0, 0); want("RGBX8_SRGB", 0x37, 0, 0);
    want("BGRX8", 0x99, 1, 0); want("BGRA8", 0x9a, 1, 0); want("BGRX8_SRGB", 0x9b, 1, 0); want("BGRA8_SRGB", 0x9c, 1, 0);
    want("another format", 0x01, 0, 1);
    return fails != 0;
}
'''


class MovieBgraTexture(unittest.TestCase):
    @unittest.skipUnless(shutil.which('cc'), 'a host C compiler is required')
    def test_channel_order(self):
        src = csrc.read('nxnative/dm/host/hle_movie.c')
        cut = csrc.between(src, 'static int md_fmt_bgr(int f)', 'HLE_FORCE("_ZN5movie7Decoder15GetOutputBufferEiPNS_6BufferE"', 'hle_movie.c')
        with tempfile.TemporaryDirectory(prefix='nx2a-movie-bgra-') as tmp:
            c, exe = Path(tmp) / 'check.c', Path(tmp) / 'check.exe'
            c.write_text(HARNESS.replace('CUT', cut), encoding='utf-8')
            subprocess.run(['cc', '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Wno-unused-parameter', str(c), '-o', str(exe)], check=True)
            r = subprocess.run([str(exe)], capture_output=True, text=True, encoding='utf-8', errors='replace', timeout=60)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


if __name__ == '__main__':
    unittest.main()
