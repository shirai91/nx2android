"""The texture sweep's release of an idle texture (gfx_vk_tex.c, DM_VK_PKG_RELEASE_OWN): only its pages that no texture still drawn covers, in runs between
the kept intervals; the kept intervals are sorted and merged first."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


def between(text, a, b):
    i = text.index(a); return text[i:text.index(b, i)]


CODE = r'''
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
static uintptr_t g_rel[16][2]; static int g_nrel;
static void nvn_dirty_release(const void *addr, size_t len) { g_rel[g_nrel][0] = (uintptr_t)addr; g_rel[g_nrel][1] = len; g_nrel++; }
@HELPERS@
#define PG 0x4000u
static void rel(int i, uintptr_t a, size_t n) { assert(g_rel[i][0] == a && g_rel[i][1] == n); }
int main(void) {
    // merge: overlapping and touching intervals join, apart ones stay
    pkg_iv k[5] = {{0x30000, 0x38000}, {0x10000, 0x14000}, {0x14000, 0x18000}, {0x34000, 0x3c000}, {0x50000, 0x54000}};
    qsort(k, 5, sizeof *k, pkg_iv_cmp);
    size_t n = pkg_iv_merge(k, 5);
    assert(n == 3 && k[0].lo == 0x10000 && k[0].hi == 0x18000 && k[1].lo == 0x30000 && k[1].hi == 0x3c000 && k[2].lo == 0x50000 && k[2].hi == 0x54000);
    // nothing kept: every page the span touches, rounded out to pages
    g_nrel = 0; assert(pkg_release_outside((const uint8_t *)0x21000, 0x6000, k, 0, PG) == 0x8000); assert(g_nrel == 1); rel(0, 0x20000, 0x8000);
    // a span across every kept interval: the runs around them
    g_nrel = 0; assert(pkg_release_outside((const uint8_t *)0x0c000, 0x4c000, k, n, PG) == 0x4000 + 0x18000 + 0x14000 + 0x4000);
    assert(g_nrel == 4); rel(0, 0x0c000, 0x4000); rel(1, 0x18000, 0x18000); rel(2, 0x3c000, 0x14000); rel(3, 0x54000, 0x4000);
    // a span wholly under a kept interval (another texture over the same storage): nothing
    g_nrel = 0; assert(pkg_release_outside((const uint8_t *)0x31000, 0x2000, k, n, PG) == 0 && g_nrel == 0);
    // a neighbour sharing the first page: the rest only
    g_nrel = 0; assert(pkg_release_outside((const uint8_t *)0x3b000, 0x9000, k, n, PG) == 0x8000); assert(g_nrel == 1); rel(0, 0x3c000, 0x8000);
    // after every kept interval
    g_nrel = 0; assert(pkg_release_outside((const uint8_t *)0x60000, 0x4000, k, n, PG) == 0x4000); rel(0, 0x60000, 0x4000);
    return 0;
}
'''


@unittest.skipUnless(shutil.which('cc'), 'host C compiler required')
class PkgReleaseOwn(unittest.TestCase):
    def test_idle_release_leaves_pages_under_drawn_textures(self):
        src = (ROOT / 'nxnative/dm/android/gfx_vk_tex.c').read_text(encoding='utf-8')
        code = CODE.replace('@HELPERS@', between(src, 'typedef struct { uintptr_t lo, hi; } pkg_iv;', 'void vk_tex_sweep(void)'))
        with tempfile.TemporaryDirectory(prefix='nx2a_pkg_own_') as d:
            c = Path(d) / 'own.c'; c.write_text(code, encoding='utf-8')
            exe = Path(d) / ('own.exe' if shutil.which('cc').lower().endswith('.exe') else 'own')
            subprocess.run(['cc', '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror', '-o', str(exe), str(c)], check=True)
            r = subprocess.run([str(exe)], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


if __name__ == '__main__':
    unittest.main()
