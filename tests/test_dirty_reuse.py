"""A retired pool's read-only pages must never survive into the next registration of the same address.

Stages (deterministic, no timing dependence apart from one bounded wait):
  1) a protection is in flight while its pool retires: the retirement is staged from a second thread and the
     hook waits for it (bounded, 5 s > BUSY_WAIT_MS) BEFORE the read-only mprotect lands. With the slot
     mutex held from find_span through the last mprotect (nvn_dirty_protect), the retirement blocks until the
     protection releases, so the page is writable again after the join; without the lock the retirement
     completes first and the protection leaves the page read-only with no live range (SEGV_ACCERR on the
     device, ROTK XIV 0100ED7012DB2000) — the staged write below then faults and the test fails.
  2) generations of register/protect/retire/re-register over the same base: a protected page is read-only
     (a write faults), and after re-registration the base starts writable (write succeeds).
Writability is checked with a write and a SIGSEGV/SIGBUS handler (sigsetjmp), not /proc/self/maps, so the harness
runs on macOS as well as Linux (the old C rule could not).
"""
from pathlib import Path
import subprocess
import tempfile
import unittest

import sys; sys.path.insert(0, str(Path(__file__).resolve().parent))
import host_cc   # noqa: E402


class DirtyReuse(unittest.TestCase):
    @unittest.skipUnless(host_cc.posix(), 'a POSIX host C compiler is required (<sys/mman.h>, pthread, sigsetjmp)')
    def test_retired_pool_keeps_no_read_only_pages(self):
        dm = Path(__file__).resolve().parents[1] / 'nxnative/dm'
        dirty = (dm / 'gfx/nvn/nvn_dirty.c').read_text(encoding='utf-8')
        dirty = '\n'.join(s for s in dirty.splitlines() if not s.startswith('#include'))
        harness = r'''
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <setjmp.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
typedef struct { uint32_t numer, denom; } mach_timebase_info_data_t;
static void mach_timebase_info(mach_timebase_info_data_t *t) { t->numer = t->denom = 1; }
static uint64_t mach_absolute_time(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + t.tv_nsec; }
#define LOG(...) do { fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } while (0)
#define die(...) do { LOG(__VA_ARGS__); abort(); } while (0)
static void dm_fault_hook_register(int (*fn)(void *, int, void *)) { (void)fn; }
static void dm_guest_write_prep_register(void (*fn)(void *, size_t)) { (void)fn; }
#define want(c, ...) do { if (!(c)) { fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); _exit(97); } } while (0)

static sigjmp_buf g_jb;
static void on_segv(int s) { (void)s; siglongjmp(g_jb, 1); }
static int try_write(void *p) {   // 1 = writable, 0 = the write faulted (a SIGSEGV/SIGBUS handler longjmps here)
    if (sigsetjmp(g_jb, 1) == 0) { *(volatile uint8_t *)p = 0x5a; return 1; }
    return 0;
}

static uint8_t *g_p; static size_t g_hpg;
static atomic_int g_armed, g_retire_done, g_retire_created, g_staged_done;
static pthread_t g_retirer;
void nvn_dirty_remove_range(const void *mem);
static void *retire_thread(void *a) { (void)a; nvn_dirty_remove_range(g_p); atomic_store(&g_retire_done, 1); return NULL; }
// The first read-only mprotect of the in-flight protection is preceded by a retirement of its pool, staged from
// a second thread. Fixed code: the retirement blocks on g_slot_mu (held from find_span to the last mprotect), so
// the bounded wait times out and the retirement runs after protect returns — the page ends writable. Unfixed
// code: the retirement completes (after BUSY_WAIT_MS of busy-waiting on the BUSY pages) BEFORE the mprotect
// lands, and the protection leaves the page read-only with no live range.
static int checked_mprotect(void *a, size_t n, int prot) {
    if (prot == PROT_READ && atomic_exchange(&g_armed, 0)) {
        assert(pthread_create(&g_retirer, NULL, retire_thread, NULL) == 0);
        atomic_store(&g_retire_created, 1);
        for (int i = 0; i < 500 && !atomic_load(&g_retire_done); i++) usleep(10000);   // 5 s > BUSY_WAIT_MS, with slack for a starved retire thread
        atomic_store(&g_staged_done, atomic_load(&g_retire_done));
    }
    return mprotect(a, n, prot);
}
#define mprotect checked_mprotect

DIRTY

int main(void) {
    struct sigaction sa; memset(&sa, 0, sizeof sa); sa.sa_handler = on_segv; sigemptyset(&sa.sa_mask); assert(sigaction(SIGSEGV, &sa, NULL) == 0);
    assert(sigaction(SIGBUS, &sa, NULL) == 0);   // macOS reports protected-page writes as SIGBUS, not SIGSEGV
    g_hpg = (size_t)getpagesize();
    g_p = mmap(NULL, 8 * g_hpg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (g_p == MAP_FAILED) { perror("mmap"); return 2; }
    printf("t_dirty_reuse: page=%zu bytes, base=%p\n", g_hpg, (void *)g_p);

    // 1) the in-flight protection vs a staged retirement of its pool
    atomic_store(&g_armed, 1);
    nvn_dirty_add_range(g_p, g_hpg);
    nvn_dirty_protect(g_p, g_hpg);
    if (atomic_load(&g_retire_created)) pthread_join(g_retirer, NULL);
    printf("RETIRE_BEFORE_MPROTECT=%d\n", (int)atomic_load(&g_staged_done));
    want(try_write(g_p) == 1, "1: the staged write must succeed (the retirement unprotects after the protection releases)");

    // 2) generations: protect makes the base read-only; re-registration starts writable
    for (int gen = 0; gen < 6; gen++) {
        size_t npg = 1 + (size_t)(gen % 3), sz = npg * g_hpg; char nm[96];
        nvn_dirty_add_range(g_p, sz);
        nvn_dirty_protect(g_p, sz);
        snprintf(nm, sizeof nm, "2 gen %d: a protected page is read-only", gen);
        want(try_write(g_p) == 0, "%s", nm);
        nvn_dirty_remove_range(g_p);
        nvn_dirty_add_range(g_p, sz);   // pool B at the same base
        snprintf(nm, sizeof nm, "2 gen %d: the re-registered base starts writable", gen);
        want(try_write(g_p) == 1, "%s", nm);
        nvn_dirty_remove_range(g_p);
    }
    printf("t_dirty_reuse: all passed\n");
    return 0;
}
'''.replace('DIRTY', dirty)
        with tempfile.TemporaryDirectory(prefix='nx2a-dirty-reuse-') as tmp:
            c = Path(tmp) / 't_dirty_reuse.c'
            c.write_text(harness, encoding='utf-8')
            exe = Path(tmp) / 't_dirty_reuse'
            subprocess.run(['cc', '-std=gnu11', '-pthread', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                            '-Wno-unused-parameter', '-Wno-misleading-indentation', str(c), '-o', str(exe)],
                           check=True, timeout=120)
            r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            # fixed code: the staged retirement must have been blocked by the slot mutex, not completed early
            self.assertIn('RETIRE_BEFORE_MPROTECT=0', r.stdout)


if __name__ == '__main__':
    unittest.main()