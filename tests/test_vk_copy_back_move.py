"""gfx_vk_core.c copy_back: a dropped pool's pages go back to anonymous memory with their contents, whether they are moved in place (large) or copied (small, or the move fails)."""
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import csrc   # noqa: E402

CORE = Path(__file__).resolve().parents[1] / 'nxnative/dm/android/gfx_vk_core.c'
HARNESS = r'''
#define _GNU_SOURCE
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
static uint64_t gone_lo, gone_hi;   // pages the game has unmapped: reading them faults
int64_t dm_alias_unmapped(uint64_t a, size_t n) { return a < gone_hi && a + n > gone_lo; }
static int fail_temp, fail_move, moves;
static void *test_mmap(void *a, size_t n, int prot, int flags, int fd, off_t off) { if (fail_temp && !(flags & MAP_FIXED)) { errno = ENOMEM; return MAP_FAILED; } return mmap(a, n, prot, flags, fd, off); }
static void *test_mremap(void *a, size_t n, size_t m, int flags, void *to) {
    if (fail_move) { munmap(to, m); errno = ENOMEM; return MAP_FAILED; }   // the kernel may have unmapped the target before it fails
    moves++; return mremap(a, n, m, flags, to);
}
#define mmap test_mmap
#define mremap test_mremap
COPY_GUEST
COPY_BACK
#undef mmap
#undef mremap
static int bad;
static void check(size_t n, int hole, int temp, int move, int want_moves) {
    size_t pg = (size_t)getpagesize(), g = n + 2 * pg; FILE *f = tmpfile(); int fd = fileno(f);
    if (ftruncate(fd, (off_t)g)) exit(2);
    uint8_t *all = mmap(NULL, g, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0), *mem = all + pg; if (all == MAP_FAILED) exit(2);
    for (size_t i = 0; i < g; i++) all[i] = (uint8_t)(i * 7 + i / 4096 + 1);
    gone_lo = gone_hi = 0; if (hole) { gone_lo = (uintptr_t)mem + 2 * pg; gone_hi = gone_lo + pg; mprotect(mem + 2 * pg, pg, PROT_NONE); }
    fail_temp = temp; fail_move = move; moves = 0; copy_back(mem, n); fail_temp = fail_move = 0;
    int e = moves != want_moves;
    for (size_t i = 0; i < g; i++) {
        int inside = i >= pg && i < pg + n, lost = inside && (temp || (hole && i - pg >= 2 * pg && i - pg < 3 * pg));
        e |= all[i] != (lost ? 0 : (uint8_t)(i * 7 + i / 4096 + 1));
    }
    memset(mem, 0xee, n);   // writable, and no longer the file's pages
    uint8_t c; for (size_t i = pg; i < pg + n && !hole; i += pg) e |= pread(fd, &c, 1, (off_t)i) != 1 || c != (uint8_t)(i * 7 + i / 4096 + 1);
    if (e) { printf("%zu bytes, hole %d, no temporary %d, move fails %d: wrong (%d moves)\n", n, hole, temp, move, moves); bad = 1; }
    munmap(all, g); fclose(f);
}
int main(void) {
    size_t big = COPY_BACK_MOVE;
    for (int hole = 0; hole < 2; hole++) {
        check(big / 4, hole, 0, 0, 0); check(big, hole, 0, 0, 1); check(5 * big, hole, 0, 0, 1);
        check(5 * big, hole, 0, 1, 0);   // the move fails: copied from the temporary
    }
    check(5 * big, 0, 1, 0, 0);   // no memory for the temporary: zeros, still mapped and writable
    return bad;
}
'''


class CopyBackMove(unittest.TestCase):
    @unittest.skipUnless(sys.platform == 'linux', 'mremap is Linux only')
    def test_contents(self):
        with tempfile.TemporaryDirectory(prefix='nx2a-copy-back-') as tmp:
            c, exe = Path(tmp) / 'check.c', Path(tmp) / 'check'
            c.write_text(harness(), encoding='utf-8')
            subprocess.run(['cc', '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror', str(c), '-o', str(exe)], check=True)
            r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


def harness():
    core = CORE.read_text(encoding='utf-8')
    back = core[core.index('enum { COPY_BACK_MOVE'):core.index('static void copy_back(')] + csrc.function(core, 'static void copy_back(uint8_t *mem, uint64_t size) {')
    return HARNESS.replace('COPY_GUEST\n', csrc.function(core, 'static void copy_guest(uint8_t *dst, const uint8_t *src, uint64_t n) {') + '\n').replace('COPY_BACK\n', back + '\n')


if __name__ == '__main__':
    unittest.main()
