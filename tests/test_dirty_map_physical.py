"""MapPhysicalMemory over pages already mapped leaves the dirty-page tracker's write protection in place (hle_svc.c alias_make_writable, with the real nvn_dirty.c)."""
from pathlib import Path
import subprocess
import tempfile
import unittest

import sys; sys.path.insert(0, str(Path(__file__).resolve().parent))
import host_cc   # noqa: E402

HARNESS = r'''
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
typedef struct { uint32_t numer, denom; } mach_timebase_info_data_t;
static void mach_timebase_info(mach_timebase_info_data_t *t) { t->numer = t->denom = 1; }
static uint64_t mach_absolute_time(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
#define LOG(...) do { fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } while (0)
#define die(...) do { LOG(__VA_ARGS__); abort(); } while (0)
static int (*fault_hook)(void *, int, void *);
static void (*write_hook)(void *, size_t);
static void dm_fault_hook_register(int (*fn)(void *, int, void *)) { fault_hook = fn; }
static void dm_guest_write_prep_register(void (*fn)(void *, size_t)) { write_hook = fn; }
static void dm_guest_write_prepare(void *a, size_t n) { if (write_hook) write_hook(a, n); }
DIRTY
static uint8_t *g_alias; static _Atomic uint64_t *g_alias_bits;
ALIAS
static int fails;
#define want(name, w, g) do { long long w_ = (long long)(w), g_ = (long long)(g); if (w_ != g_) { fprintf(stderr, "%s: want %lld, got %lld\n", name, w_, g_); fails++; } } while (0)
static void handle_fault(int sig, siginfo_t *info, void *uc) { (void)sig; if (!fault_hook(info->si_addr, 1, uc)) _exit(99); }   // no range holds the page: it was left inaccessible
static size_t pg;
static void svc_map(size_t off, size_t n) {   // SVC 0x2C: the range rounded out to host pages, then the bitmap
    uintptr_t a = (uintptr_t)g_alias + off, lo = a & ~(uintptr_t)(pg - 1), hi = (a + n + pg - 1) & ~(uintptr_t)(pg - 1);
    want("map: result", 0, alias_make_writable(lo, hi)); alias_pages(off, n, 1);
}
static void svc_unmap(size_t off, size_t n) {   // SVC 0x2D: only whole host pages inside the range
    uintptr_t a = (uintptr_t)g_alias + off, lo = (a + pg - 1) & ~(uintptr_t)(pg - 1), hi = (a + n) & ~(uintptr_t)(pg - 1);
    if (hi > lo) mprotect((void *)lo, hi - lo, PROT_NONE);
    alias_pages(off, n, 0);
}
static int seen(size_t off) {   // a game write there: does the tracker notice it?
    uint64_t s = nvn_dirty_now(); ((volatile uint8_t *)g_alias)[off] = 1; return nvn_dirty_since(g_alias + off, 1, s);
}
int main(void) {
    enum { BLOCK = 2u << 20 };
    pg = (size_t)getpagesize();
    struct sigaction sa; memset(&sa, 0, sizeof sa); sa.sa_sigaction = handle_fault; sa.sa_flags = SA_SIGINFO; sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, NULL); sigaction(SIGBUS, &sa, NULL);
    uint8_t *m = mmap(NULL, 3 * BLOCK, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); if (m == MAP_FAILED) return 2;
    g_alias = (uint8_t *)(((uintptr_t)m + BLOCK - 1) & ~(uintptr_t)(BLOCK - 1)); g_alias_bits = calloc((2 * BLOCK >> 18) + 1, sizeof *g_alias_bits);

    // a pool in the first half of a block, two textures in it protected; the game then asks for the second half and the SDK maps the whole block
    svc_map(0, BLOCK / 2); memset(g_alias, 7, BLOCK / 2);
    nvn_dirty_add_range(g_alias, BLOCK / 2);
    nvn_dirty_protect(g_alias + 0x10000, 0x10000); nvn_dirty_protect(g_alias + 0x80000, 0x80000);
    uint64_t before = nvn_dirty_now();
    svc_map(0, BLOCK);
    want("the textures' pages are not reported as written by the map", 0, nvn_dirty_since(g_alias + 0x10000, 0x10000, before) || nvn_dirty_since(g_alias + 0x80000, 0x80000, before));
    want("a write into the first texture is seen", 1, seen(0x10000));
    want("a write into the end of the second texture is seen", 1, seen(BLOCK / 2 - 1));
    memset(g_alias + BLOCK / 2, 1, BLOCK / 2);   // the new half is writable (exit code 99 otherwise)
    want("the bytes already there are kept", 7, g_alias[0x20000]);

    // mapped again whole: nothing to do. Then holes made by unmapping are writable again, and what lies between them is left alone
    nvn_dirty_protect(g_alias + 0x10000, 0x10000);
    svc_map(0, BLOCK); want("mapped again whole: a write is seen", 1, seen(0x18000));
    nvn_dirty_protect(g_alias + 0x40000, 0x10000);
    svc_unmap(0x30000, 0x10000); svc_unmap(0x50000, 0x10000); svc_unmap(BLOCK - 0x10000, 0x10000);
    svc_map(0x20000, BLOCK - 0x20000);
    g_alias[0x30000] = g_alias[0x3ffff] = g_alias[0x50000] = g_alias[0x5ffff] = g_alias[BLOCK - 0x10000] = g_alias[BLOCK - 1] = 1;
    want("between two holes: a write is seen", 1, seen(0x40000));

    // pages given back and mapped again under a pool still registered: writable, and counted as written (a protected state would hide every later write)
    nvn_dirty_protect(g_alias + 0x60000, 0x10000); before = nvn_dirty_now();
    svc_unmap(0x60000, 0x10000); svc_map(0x60000, 0x10000);
    want("mapped again after an unmap: counted as written", 1, nvn_dirty_since(g_alias + 0x60000, 0x10000, before));
    nvn_dirty_protect(g_alias + 0x60000, 0x10000); want("... and protected again: a write is seen", 1, seen(0x60000));

    // 4 KB pages at the edges of a host page: on a 16 KB-page host a page partly mapped is writable already
    svc_map(BLOCK + 0x1000, 0x1000); svc_map(BLOCK + 0x2000, 0x6000); g_alias[BLOCK + 0x1000] = g_alias[BLOCK + 0x7fff] = 1;
    return fails ? 1 : 0;
}
'''


class DirtyMapPhysical(unittest.TestCase):
    @staticmethod
    def source():
        dm = Path(__file__).resolve().parents[1] / 'nxnative/dm'
        dirty = (dm / 'gfx/nvn/nvn_dirty.c').read_text(encoding='utf-8')
        dirty = '\n'.join(s for s in dirty.splitlines() if not s.startswith('#include'))
        svc = (dm / 'host/hle_svc.c').read_text(encoding='utf-8')

        def function(head):
            start = svc.index(head)
            return svc[start:svc.index('\n}\n', start) + 3]
        alias = ''.join(function(h) for h in ('static int64_t alias_pages(', 'static int64_t alias_unmapped(', 'static int alias_make_writable('))
        return HARNESS.replace('DIRTY', dirty).replace('ALIAS', alias, 1)

    @unittest.skipUnless(host_cc.posix(), 'a POSIX host C compiler is required (<sys/mman.h>, sigaction)')
    def test_map_over_protected_pages(self):
        with tempfile.TemporaryDirectory(prefix='nx2a-dirty-map-') as tmp:
            c, exe = Path(tmp) / 'check.c', Path(tmp) / 'check'
            c.write_text(self.source(), encoding='utf-8')
            subprocess.run(['cc', '-std=gnu11', '-pthread', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Wno-unused-parameter', '-Wno-misleading-indentation',
                            str(c), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=60)

    def test_the_svc_uses_it(self):
        svc = (Path(__file__).resolve().parents[1] / 'nxnative/dm/host/hle_svc.c').read_text(encoding='utf-8')
        self.assertIn('num == 0x2C ? alias_make_writable(mlo, mhi)', svc)


if __name__ == '__main__':
    unittest.main()
