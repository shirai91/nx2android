"""SetThreadActivity (svc 0x32): a thread reported as stopped must be stopped.

IL2CPP's garbage collector pauses every thread, marks objects in place (bit 0 of the class pointer) and resumes them. The harness runs the
real pause code on one thread, acting as the requester and as the target in turn, so the order of events is fixed.
"""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

import csrc

HARNESS = r'''
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

typedef struct thr {
    uint32_t handle; int started, exited, pt;
    _Atomic int pause_req; int paused;
    uint64_t *_Atomic svc_regs; uint64_t svc_pc, svc_x18;
    _Atomic int svc_state, qos_pending;
    int ctx_ok; uint64_t ctx_x[29], ctx_fp, ctx_lr, ctx_sp, ctx_pc; uint32_t ctx_pstate, ctx_fpcr, ctx_fpsr; char ctx_v[512];
    int pcv;
} thr_t;
typedef struct { uint64_t __x[29]; uint32_t __cpsr; char v[512]; } ucontext_t;
typedef struct { int unused; } siginfo_t;
typedef int module_t;
struct __darwin_arm_thread_state64 { uint64_t __x[29]; uint32_t __cpsr; };
#define DM_UC_SS(uc) ((const struct __darwin_arm_thread_state64 *)(uc))
#define DM_UC_V(uc) ((uc)->v)
#define DM_UC_FPCR(uc) 0
#define DM_UC_FPSR(uc) 0
#define __darwin_arm_thread_state64_get_pc(s) 0x1000
#define __darwin_arm_thread_state64_get_lr(s) 0
#define __darwin_arm_thread_state64_get_fp(s) 0
#define __darwin_arm_thread_state64_get_sp(s) 0x2000
#define SIGUSR2 12
#define R_BAD_HANDLE 1
#define R_BAD_STATE 2
#define O_THREAD 1
#define LOG(...) ((void)0)
#undef CLOCK_REALTIME
#define CLOCK_REALTIME 0
#define clock_gettime(c, t) ((t)->tv_sec = 0, (t)->tv_nsec = 0)

static thr_t requester = {.handle = 1, .started = 1}, target = {.handle = 2, .started = 1}, *running;
static int G, g_keythr, g_key18, signals, waits;
static void (*on_wait)(void);
static module_t mod;
#define pthread_getspecific(k) running
#define pthread_mutex_unlock(m) ((void)(m))
#define pthread_cond_broadcast(c) ((void)(c))
#define pthread_cond_timedwait(c, m, d) ((void)(c), (void)(m), (void)(d))
#define pthread_cond_wait(c, m) ((void)(c), (void)(m), waits++, on_wait())
#define pthread_kill(t, s) signal_target()
static void G_lock(void) {}
static uint64_t now_ns(void) { return 0; }
static void *dm_tsd_get(int k) { (void)k; return 0; }
static void qos_apply(thr_t *t) { (void)t; }
static module_t *module_of(const void *p) { (void)p; return &mod; }
static thr_t *cur(void) { return running; }
static thr_t *h_get(uint32_t h, int type) { (void)type; return h == 1 ? &requester : h == 2 ? &target : 0; }
static void signal_target(void) { signals++; target.paused = 1; }   /* the target's signal handler stops it */

@PAUSE@
static int svc(int num, uint64_t *regs) {
    switch (num) {
@SVC@
    }
    return 0;
}
static void activity(int paused) { uint64_t regs[2] = {2, (uint64_t)paused}; running = &requester; svc(0x32, regs); if (regs[0]) printf("error %d\n", (int)regs[0]); }
static void enter(void) { static uint64_t frame[104]; running = &target; thr_svc_enter(frame, 0); }
static void leave(void) { running = &target; thr_svc_leave(); }

/* paused and resumed while it waits in an SVC, back in guest code, paused again */
static void after_svc(void) {
    enter(); activity(1);
    printf("in svc: paused %d signals %d\n", target.paused, signals);
    activity(0); leave(); activity(1);
    printf("in guest code: paused %d signals %d\n", target.paused, signals);
    activity(0);
}
/* stopped in guest code; the second pause comes before the thread has woken from the first */
static void second_pause(void) {
    if (waits == 1) { activity(0); atomic_store(&target.pause_req, 1); }
    else { printf("paused again: paused %d context %d\n", target.paused, target.ctx_ok); activity(0); }
    running = &target;
}
static void back_to_back(void) {
    static ucontext_t uc; on_wait = second_pause; running = &target; atomic_store(&target.pause_req, 1);
    on_pause_sig(SIGUSR2, 0, &uc);
    printf("resumed: paused %d waits %d\n", target.paused, waits);
}
int main(void) { after_svc(); back_to_back(); return 0; }
'''


class ThreadPause(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cc = shutil.which('cc') or shutil.which('clang')
        if not cc:
            raise unittest.SkipTest('no C compiler')
        src = csrc.read('nxnative/dm/host/hle_thread.c')
        pause = ''.join(csrc.function(src, h, 'hle_thread.c') for h in (
            'static void on_pause_sig(', 'void thr_svc_enter(', 'void thr_svc_leave('))
        svc = csrc.between(src, '    case 0x32: {', '    case 0x33: {', 'hle_thread.c')
        with tempfile.TemporaryDirectory() as d:
            c, exe = Path(d) / 'pause.c', Path(d) / 'pause'
            c.write_text(HARNESS.replace('@PAUSE@', pause).replace('@SVC@', svc), encoding='utf-8')
            r = subprocess.run([cc, '-std=gnu11', '-O1', '-w', str(c), '-o', str(exe)], capture_output=True, text=True, encoding='utf-8', timeout=120)
            if r.returncode:
                raise AssertionError(r.stderr)
            cls.out = subprocess.run([str(exe)], capture_output=True, text=True, encoding='utf-8', timeout=30, check=True).stdout.splitlines()

    def test_a_thread_in_an_svc_counts_as_stopped_at_once(self):
        self.assertIn('in svc: paused 1 signals 0', self.out)

    def test_a_thread_that_left_the_svc_is_stopped_by_a_signal(self):
        self.assertIn('in guest code: paused 1 signals 1', self.out)

    def test_a_pause_before_the_thread_woke_from_the_last_one(self):
        self.assertIn('paused again: paused 1 context 1', self.out)
        self.assertIn('resumed: paused 0 waits 2', self.out)


if __name__ == '__main__':
    unittest.main()
