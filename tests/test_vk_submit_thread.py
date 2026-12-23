"""gfx_vk_core.c's submit thread (DM_VK_SUBMIT_THREAD, quirk submit_thread): the replay's submissions reach vkQueueSubmit whole, once each and in the order
they were handed over, also when the FIFO is full; vk_sq_drain returns only once everything handed over before it is in the queue; the thread stays off
without the quirk, with DM_VK_SUBMIT_THREAD=0 and without timeline semaphores. Every other user of the queue in gfx_vk_present.c drains it first."""
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import csrc  # noqa: E402

HARNESS = r'''
#define _GNU_SOURCE
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#ifdef __APPLE__
#define pthread_setname_np(thread, name) pthread_setname_np(name)   // macOS names only the calling thread
#endif
#define MAIN_CBS 8
#define VKLOG(...) ((void)0)
#define die(...) do { fprintf(stderr, __VA_ARGS__); abort(); } while (0)
enum { VQ_SUBMIT_THREAD = 1 };
static struct { VkQueue q; int has_timeline; } V;
static int quirk; static int vk_quirk(int q) { return q == VQ_SUBMIT_THREAD && quirk; }
static pthread_mutex_t g_vk_queue_mu = PTHREAD_MUTEX_INITIALIZER; static VkSemaphore g_timeline = (VkSemaphore)(uintptr_t)0x77;
uint64_t g_ns_submit; void vk_crumbs_report(void) {}
enum { JOBS = 20000 };
static uint64_t seen, last_sig, slow_every; static pthread_t submitter;
static uint32_t ncb_of(uint64_t i) { return 1 + (uint32_t)(i % (1 + MAIN_CBS)); }
static uint64_t sig_of(uint64_t i) { return i % 3 ? i + 1 : 0; }   // 0: a part sent early, which signals nothing
static VkCommandBuffer cb_of(uint64_t i, uint32_t k) { return (VkCommandBuffer)(uintptr_t)(i * 16 + k + 1); }
static VkResult vkQueueSubmit(VkQueue q, uint32_t n, const VkSubmitInfo *si, VkFence fe) {
    assert(q == V.q && n == 1 && fe == VK_NULL_HANDLE && pthread_mutex_trylock(&g_vk_queue_mu)); submitter = pthread_self();
    uint64_t i = seen; assert(si->commandBufferCount == ncb_of(i) && !si->waitSemaphoreCount);
    for (uint32_t k = 0; k < si->commandBufferCount; k++) assert(si->pCommandBuffers[k] == cb_of(i, k));
    uint64_t sig = sig_of(i); assert(si->signalSemaphoreCount == (sig ? 1u : 0u));
    if (sig) { const VkTimelineSemaphoreSubmitInfo *ts = si->pNext; assert(ts && ts->signalSemaphoreValueCount == 1 && *ts->pSignalSemaphoreValues == sig && *si->pSignalSemaphores == g_timeline && sig > last_sig); last_sig = sig; }
    else assert(!si->pNext);
    if (slow_every && i % slow_every == 0) usleep(500);
    __atomic_store_n(&seen, i + 1, __ATOMIC_RELEASE); return VK_SUCCESS;
}
@CODE@
static void push(uint64_t i) {   // from a buffer the caller overwrites at once, as the replay's stack array is
    VkCommandBuffer cbs[1 + MAIN_CBS]; for (uint32_t k = 0; k < ncb_of(i); k++) cbs[k] = cb_of(i, k);
    sq_push(cbs, ncb_of(i), sig_of(i)); memset(cbs, 0xee, sizeof cbs);
}
static _Atomic uint64_t pushed; static _Atomic int stop;
static void *presenter(void *a) { (void)a; while (!stop) { uint64_t p = pushed; vk_sq_drain(); assert(__atomic_load_n(&seen, __ATOMIC_ACQUIRE) >= p); } return NULL; }
int main(int argc, char **argv) {
    int want = atoi(argv[1]); quirk = atoi(argv[2]); V.has_timeline = atoi(argv[3]); (void)argc;
    vk_sq_drain();   // before the first submission: nothing to wait for
    assert(sq_on() == want && sq_on() == want);
    if (!want) { vk_sq_drain(); return 0; }
    pthread_t p; assert(!pthread_create(&p, NULL, presenter, NULL));
    for (uint64_t i = 0; i < JOBS; i++) {
        slow_every = i < JOBS / 2 ? 50 : 0;   // a queue that blocks now and then fills the FIFO
        push(i); pushed = i + 1;
        if (i % 997 == 0) { vk_sq_drain(); assert(__atomic_load_n(&seen, __ATOMIC_ACQUIRE) == i + 1); }
    }
    vk_sq_drain(); assert(__atomic_load_n(&seen, __ATOMIC_ACQUIRE) == JOBS && !pthread_equal(submitter, pthread_self()) && g_ns_submit);
    stop = 1; pthread_join(p, NULL); return 0;
}
'''


class SubmitThread(unittest.TestCase):
    @unittest.skipUnless(sys.platform != 'win32' and shutil.which('cc'), 'host C compiler with pthreads required')
    def test_fifo_order_and_drain(self):
        core = csrc.read('nxnative/dm/android/gfx_vk_core.c')
        code = csrc.between(core, '#define SUBQ ', 'int vk_sub_open(void)', 'gfx_vk_core.c')
        with tempfile.TemporaryDirectory(prefix='nx2a_submit_') as d:
            c, exe = Path(d) / 't.c', Path(d) / 't'
            c.write_text(HARNESS.replace('@CODE@', code), encoding='utf-8')
            r = subprocess.run(['cc', '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-Wno-missing-field-initializers', '-pthread',
                                '-I', str(csrc.REPO / 'nxnative/dm/third_party/vulkan-headers/include'), str(c), '-o', str(exe)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            for env, args in (({}, '1 1 1'), ({'DM_VK_SUBMIT_THREAD': '1'}, '1 0 1'), ({}, '0 0 1'), ({'DM_VK_SUBMIT_THREAD': '0'}, '0 1 1'), ({}, '0 1 0')):
                with self.subTest(env=env, args=args):
                    r = subprocess.run([str(exe), *args.split()], capture_output=True, text=True, env=env, timeout=60)
                    self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_every_other_queue_user_drains_first(self):
        present = csrc.read('nxnative/dm/android/gfx_vk_present.c')
        users = [m.start() for m in re.finditer(r'vkDeviceWaitIdle\(V\.dev\)|vkQueueWaitIdle\(V\.q\)|vkQueueSubmit\(V\.q', present)]
        self.assertGreaterEqual(len(users), 3)
        for at in users:
            self.assertIn('vk_sq_drain();', present[max(0, at - 300):at], present[at:at + 60])


if __name__ == '__main__':
    unittest.main()
