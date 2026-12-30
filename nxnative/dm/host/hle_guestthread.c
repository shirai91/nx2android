// Host-initiated guest threads (host background work that calls the game's own allocator / locks, such as the movie player's, needs a complete SDK thread context).
// Approach: on a guest thread (e.g. before guest_main enters nnMain) call the SDK's nn::os::CreateThread / StartThread directly, with a host function as the entry --
// the thread is created by the SDK, so ThreadType, thread handle and TLS slots are all in place, and the game's malloc / nn::os locks work as usual (the lock tag word holds this thread's guest handle).
// Constraints: must be called on a guest thread (SDK thread creation goes through the SVC gate); not exposed to the game.
// Self-test DM_GUEST_SPAWN_TEST=1: before guest_main enters nnMain, start one thread that does "SDK malloc/free + lock an nn::os mutex and check that the owner is itself", and report the result after WaitThread finishes.
#include "hle.h"
#include <stdatomic.h>
#include <unistd.h>
typedef int (*create_fn)(void *tt, void (*fn)(void *), void *arg, void *stack, size_t size, int prio);
typedef void (*tt_fn)(void *tt);
static void *need(const char *n) { void *p = guest_sym(n); if (!p) die("host guest thread: missing symbol %s", n); return p; }
// an entry shim: first register the thread as host-created (hle_thread.c dm_yield_to_core_peers does not wait for them), then run fn
typedef struct { void (*fn)(void *); void *arg; } spawn_arg;
void dm_thread_mark_host(void);
// A 32-bit game: the ThreadType, the stack and the entry must be guest addresses. The SDK creates the thread as for any other (handle, TLS and allocator are in place); its entry is the host
// trampoline "__dm_spawn" (hle_arm32.c), which gets the number of the spawn here and runs it on the new thread
typedef struct { uint32_t tt32, stack32; size_t stack_size; spawn_arg a; uint64_t joined_ns; } gthr32_t;
static gthr32_t g_t32[64]; static int g_nt32; static pthread_mutex_t g_t32_mu = PTHREAD_MUTEX_INITIALIZER;
void dm_spawn32_run(uint32_t i) { spawn_arg a = g_t32[i].a; dm_thread_mark_host(); a.fn(a.arg); }
static uint32_t need32(const char *n) { return arm32_addr(need(n)); }
static void *spawn32(void (*fn)(void *), void *arg, int prio, size_t stack_size) {
    stack_size = (stack_size + 0xfff) & ~(size_t)0xfff;
    pthread_mutex_lock(&g_t32_mu); uint64_t now = now_ns(); int i = 0;
    while (i < g_nt32 && !(g_t32[i].stack_size == stack_size && g_t32[i].joined_ns && now - g_t32[i].joined_ns > 100000000ull)) i++;   // (a joined thread's, as gthr_t's reuse below)
    if (i == 64) die("host guest thread: more than 64");
    if (i == g_nt32) { g_t32[i].tt32 = arm32_alloc_aux(0x200, 16); g_t32[i].stack32 = arm32_alloc_aux(stack_size, 0x1000); g_t32[i].stack_size = stack_size; g_nt32++; }
    gthr32_t *g = &g_t32[i]; g->joined_ns = 0; g->a = (spawn_arg){fn, arg};
    pthread_mutex_unlock(&g_t32_mu);
    memset(arm32_ptr(g->tt32), 0, 0x200);
    uint32_t rc = arm32_call6(need32("_ZN2nn2os12CreateThreadEPNS0_10ThreadTypeEPFvPvES3_S3_ji"), g->tt32, arm32_hle_register("__dm_spawn"), (uint32_t)i, g->stack32, (uint32_t)stack_size, (uint32_t)prio);
    if (rc) die("host guest thread: CreateThread failed %#x", rc);
    arm32_call(need32("_ZN2nn2os11StartThreadEPNS0_10ThreadTypeE"), g->tt32, 0, 0, 0);
    return g;
}
static void join32(gthr32_t *g) {
    arm32_call(need32("_ZN2nn2os10WaitThreadEPNS0_10ThreadTypeE"), g->tt32, 0, 0, 0); arm32_call(need32("_ZN2nn2os13DestroyThreadEPNS0_10ThreadTypeE"), g->tt32, 0, 0, 0);
    pthread_mutex_lock(&g_t32_mu); g->joined_ns = now_ns(); pthread_mutex_unlock(&g_t32_mu);
}
static void spawn_tramp(void *p) { spawn_arg a = *(spawn_arg *)p; free(p); dm_thread_mark_host(); a.fn(a.arg); }
// What one spawn makes: the ThreadType first (its address is the handle the caller keeps), then its stack. A joined thread's go to a free list for the next spawn of that stack size
// rather than to free(): the thread exits on that stack (hle_thread.c thread_exit, pthread_exit after WaitThread can return), and reuse only happens at a later spawn. Freed never,
// every OpenAudioRenderer after a CloseAudioRenderer (hle_audren.c: the render thread) left a ThreadType and a 64 KB stack behind
typedef struct { uint8_t tt[0x200]; void *stack; size_t stack_size; uint64_t joined_ns; } gthr_t;   // tt: nn::os::ThreadType (0x1c0 bytes, with headroom); joined_ns: when its thread was joined
enum { GTHR_REUSE_NS = 100 * 1000000 };   // WaitThread returns when the thread marks itself exited, still on its stack (hle_thread.c thread_exit: pthread_exit and the key destructors run there): a stack is
                                          // taken again only this long after the join. (A game frees its own threads' stacks right after WaitThread, with the same window: not this file's)
static gthr_t *g_gfree[8]; static int g_ngfree; static pthread_mutex_t g_gmu = PTHREAD_MUTEX_INITIALIZER;
void *dm_guest_thread_spawn(void (*fn)(void *), void *arg, int prio, size_t stack_size) {
    if (g_is_arm32) return spawn32(fn, arg, prio, stack_size);
    spawn_arg *sa = malloc(sizeof *sa); if (!sa) die("host guest thread: allocation failed"); sa->fn = fn; sa->arg = arg; fn = spawn_tramp; arg = sa;
    stack_size = (stack_size + 0xfff) & ~(size_t)0xfff;
    gthr_t *g = NULL;
    uint64_t now = now_ns();
    pthread_mutex_lock(&g_gmu); for (int i = 0; i < g_ngfree && !g; i++) if (g_gfree[i]->stack_size == stack_size && now - g_gfree[i]->joined_ns > GTHR_REUSE_NS) { g = g_gfree[i]; g_gfree[i] = g_gfree[--g_ngfree]; } pthread_mutex_unlock(&g_gmu);
    if (g) memset(g->tt, 0, sizeof g->tt);
    else {
        g = calloc(1, sizeof *g);
        if (g) { g->stack = aligned_alloc(0x1000, stack_size); g->stack_size = stack_size; }   // the SDK requires the stack to be 4 KiB aligned and its size a multiple of 4 KiB
        if (!g || !g->stack) die("host guest thread: allocation failed");
    }
    void *tt = g->tt;
    int rc = ((create_fn)need("_ZN2nn2os12CreateThreadEPNS0_10ThreadTypeEPFvPvES3_S3_mi"))(tt, fn, arg, g->stack, stack_size, prio);
    if (rc) die("host guest thread: CreateThread failed %#x", rc);
    ((tt_fn)need("_ZN2nn2os11StartThreadEPNS0_10ThreadTypeE"))(tt);
    return tt;
}
void dm_guest_thread_join(void *tt) {
    if (g_is_arm32) { join32(tt); return; }
    ((tt_fn)need("_ZN2nn2os10WaitThreadEPNS0_10ThreadTypeE"))(tt); ((tt_fn)need("_ZN2nn2os13DestroyThreadEPNS0_10ThreadTypeE"))(tt);
    gthr_t *g = (gthr_t *)tt; int kept = 0; g->joined_ns = now_ns();
    pthread_mutex_lock(&g_gmu); if (g_ngfree < (int)(sizeof g_gfree / sizeof *g_gfree)) { g_gfree[g_ngfree++] = g; kept = 1; } pthread_mutex_unlock(&g_gmu);
    if (!kept) { free(g->stack); free(g); }   // (the list is full: more joined threads than ever spawned at once; the stack goes as a game's would after its WaitThread)
}

static struct { int malloc_ok, lock_owned, handle; } g_st;
static void selftest_body(void *arg) {
    (void)arg;
    void *(*gmalloc)(size_t) = need("malloc"); void (*gfree)(void *) = need("free");
    void *p = gmalloc(4096); if (p) { memset(p, 0x5a, 4096); gfree(p); g_st.malloc_ok = 1; }
    uint8_t mtx[0x40] __attribute__((aligned(16))) = {0};           // nn::os::MutexType (0x20 bytes, with headroom)
    ((void (*)(void *, int, int))need("_ZN2nn2os15InitializeMutexEPNS0_9MutexTypeEbi"))(mtx, 0, 0);
    ((void (*)(void *))need("_ZN2nn2os9LockMutexEPNS0_9MutexTypeE"))(mtx);
    g_st.lock_owned = ((int (*)(const void *))need("_ZN2nn2os28IsMutexLockedByCurrentThreadEPKNS0_9MutexTypeE"))(mtx) & 1;
    ((void (*)(void *))need("_ZN2nn2os11UnlockMutexEPNS0_9MutexTypeE"))(mtx);
    uint32_t thr_cur_handle(void); g_st.handle = (int)thr_cur_handle();
}
static void park_body(void *arg) { (void)arg; for (;;) sleep(3600); }   // resident (=2): simulates the pre-decode thread staying alive for the whole run, occupying the handle
void dm_guest_spawn_selftest(void) {
    const char *e = getenv("DM_GUEST_SPAWN_TEST"); if (!e || g_is_arm32) return;
    if (atoi(e) == 2) { dm_guest_thread_spawn(park_body, NULL, 16, 16 << 10); LOG("host guest thread self-check: start a resident thread (later game thread handles shift up by one)"); }
    void *tt = dm_guest_thread_spawn(selftest_body, NULL, 16, 64 << 10);
    dm_guest_thread_join(tt);
    uint32_t thr_cur_handle(void); int mine = (int)thr_cur_handle();
    int ok = g_st.malloc_ok && g_st.lock_owned && g_st.handle && g_st.handle != mine;
    LOG("%shost guest thread self-check: SDK malloc/free %s; mutex owner is this thread %s; thread handle %#x (main thread %#x)", ok ? "" : "[RED] ",
        g_st.malloc_ok ? "ok" : "broken", g_st.lock_owned ? "yes" : "no", g_st.handle, mine);
}
