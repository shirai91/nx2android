"""SetThreadActivity / GetThreadContext3 (hle_thread.c), which IL2CPP's garbage collector stops the world with: a thread resumed before the SVC it was stopped in returns must be stopped
anew by the next pause. The real code of the two SVCs and of the SVC entry and exit runs here on one host thread; the pause signal is a stand-in that stops the thread at once."""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile
import unittest

SRC = Path(__file__).resolve().parents[1] / 'nxnative/dm/host/hle_thread.c'

HARNESS = r"""
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
typedef struct { int handle, started, exited; pthread_t pt; _Atomic int qos_pending, pause_req, svc_state; int paused; uint64_t *_Atomic svc_regs; uint64_t svc_pc, svc_x18; int ctx_ok; uint64_t ctx_sp; pthread_cond_t pcv; } thr_t;
typedef struct { uint64_t sp; } hz_ctx_t;
enum { O_THREAD = 1, R_BAD_HANDLE = 0xE401, R_BAD_STATE = 0xFA01 };
static pthread_mutex_t G = PTHREAD_MUTEX_INITIALIZER;
static thr_t me = {.handle = 1, .started = 1}, w = {.handle = 2, .started = 1};
static int signals;
#define G_lock() pthread_mutex_lock(&G)
#define LOG(...) ((void)0)
static thr_t *cur(void) { return &me; }
static thr_t *h_get(uint32_t h, int type) { (void)type; return h == 2 ? &w : NULL; }
static uint64_t now_ns(void) { return 0; }
static void *key_value(void) { return NULL; }
static void qos_apply(thr_t *t) { (void)t; }
// on_pause_sig: the thread runs guest code, so it stops and its registers are saved
static void stop_by_signal(void) { signals++; if (!atomic_load(&w.svc_regs)) { w.ctx_ok = 1; w.ctx_sp = 0x5000; w.paused = 1; } }
static void ctx_fill(const thr_t *t, hz_ctx_t *o) { o->sp = atomic_load(&t->svc_regs) ? 0x4000 : t->ctx_ok ? t->ctx_sp : 0; }
@ENTER@
@LEAVE@
static int svc(int num, uint64_t *regs) {
    switch (num) {
@ACTIVITY@
@CONTEXT@
    }
    return 0;
}
static uint64_t activity(int act) { uint64_t r[2] = {2, (uint64_t)act}; svc(0x32, r); return r[0]; }
static uint64_t context(uint64_t *sp) { hz_ctx_t c = {0}; uint64_t r[2] = {(uint64_t)(uintptr_t)&c, 2}; svc(0x33, r); *sp = c.sp; return r[0]; }
#define CHECK(c) do { if (!(c)) { printf("line %d: %s\n", __LINE__, #c); return 1; } } while (0)
int main(void) {
    uint64_t frame[2] = {0}, sp;
    pthread_cond_init(&w.pcv, NULL);
    thr_svc_enter(frame, 0x1000);                                         // the thread sleeps in an SVC
    CHECK(activity(1) == 0 && !signals && context(&sp) == 0 && sp == 0x4000);   // stopped where it is, its context the gate frame
    CHECK(activity(0) == 0 && context(&sp) == R_BAD_STATE);
    thr_svc_leave();                                                      // and only then returns to guest code
    CHECK(activity(1) == 0 && signals == 1 && context(&sp) == 0 && sp == 0x5000);   // the next pause stops it there
    activity(0); CHECK(w.paused == 1);                                    // the stopped thread itself clears this when it wakes (on_pause_sig)
    puts("ok"); return 0;
}
"""


def function(src, head):
    i = src.index(head); return src[i:src.index('\n}\n', i) + 3]


def case(src, num, following):
    i = src.index(f'    case {num}: {{'); return src[i:src.index(f'    case {following}:', i)]


@unittest.skipUnless(shutil.which('cc'), 'a host C compiler is required')
class ThreadPause(unittest.TestCase):
    def test_pause_after_a_resume_inside_an_svc_stops_the_thread_again(self):
        src = SRC.read_text(encoding='utf-8').replace('\r\n', '\n')
        enter = function(src, 'void thr_svc_enter(')
        parts = {'ENTER': enter, 'LEAVE': function(src, 'void thr_svc_leave('), 'ACTIVITY': case(src, '0x32', '0x33'), 'CONTEXT': case(src, '0x33', '0x25')}
        code = HARNESS
        for k, v in parts.items():
            v = v.replace('pthread_getspecific(g_keythr)', '&w').replace('dm_tsd_get(g_key18)', 'key_value()').replace('pthread_kill(t->pt, SIGUSR2)', 'stop_by_signal()')
            code = code.replace(f'@{k}@', v)
        self.assertIsNone(re.search(r'@[A-Z]+@', code))
        with tempfile.TemporaryDirectory(prefix='nx2a-thread-pause-') as tmp:
            c = Path(tmp) / 'harness.c'; c.write_text(code, encoding='utf-8')
            exe = c.with_suffix('.exe' if os.name == 'nt' else '')
            r = subprocess.run(['cc', '-std=gnu11', '-O1', '-Wall', '-Wno-address', str(c), '-lpthread', '-o', str(exe)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


if __name__ == '__main__':
    unittest.main()
