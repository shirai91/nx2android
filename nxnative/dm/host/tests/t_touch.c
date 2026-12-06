// Touchscreen unit test: dm_touch_set -> touch_fill, and the TouchScreenState<16> written out (0x290 bytes) matches the hand-computed expectation byte for byte.
// Expected values are hand-written by layout (sample number / touch count / per point delta_time attribute finger_id x y diameter rotation angle), not computed by calling the implementation under test.
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <pthread.h>
typedef struct { uint32_t id; float x, y; } dm_touch;
void dm_touch_set(const dm_touch *t, int n);
int dm_opmode(void) { return 0; }   // hle_oe.c: handheld (hle_touch.c DM_TOUCH_DOCKED applies docked only)
int touch_fill(void *out, uint64_t now_ns);
static uint64_t g_clock;
uint64_t now_ns(void) { return g_clock; }   // hle.h: the host clock, here the time of the latest read (the same clock the reads are given)

static int fails, cases;
static int tf(void *out, uint64_t now) { g_clock = now; return touch_fill(out, now); }
typedef struct { int64_t dt; uint32_t attr; int32_t fid, x, y; } want_pt;
static void expect(const char *what, uint64_t now, int64_t samp, int n, const want_pt *w) {
    uint8_t got[0x290], exp[0x290]; memset(exp, 0, sizeof exp);
    int r = tf(got, now);
    int32_t cnt = n; memcpy(exp, &samp, 8); memcpy(exp + 8, &cnt, 4);
    for (int i = 0; i < n; i++) {
        uint8_t *s = exp + 0x10 + 0x28 * i; int32_t d = 30;
        memcpy(s, &w[i].dt, 8); memcpy(s + 8, &w[i].attr, 4); memcpy(s + 0xc, &w[i].fid, 4);
        memcpy(s + 0x10, &w[i].x, 4); memcpy(s + 0x14, &w[i].y, 4); memcpy(s + 0x18, &d, 4); memcpy(s + 0x1c, &d, 4);
    }
    cases++;
    int ok = r == n && !memcmp(got, exp, sizeof exp);
    if (!ok) { fails++; int k = 0; while (k < 0x290 && got[k] == exp[k]) k++; printf("✗ %s: returned %d (expected %d), first differing byte +%#x (got %02x expected %02x)\n", what, r, n, k, k < 0x290 ? got[k] : 0, k < 0x290 ? exp[k] : 0); }
    else printf("✓ %s\n", what);
}
// a second reader thread that stays alive between reads (its own thread id, as the game's poller / Unity thread): other_read makes it read once
static struct { uint64_t now; int want_n; uint32_t want_attr; int ok, go, quit; } g_o;
static pthread_mutex_t g_om = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_oc = PTHREAD_COND_INITIALIZER;
static void *other_thread(void *a) {
    (void)a; pthread_mutex_lock(&g_om);
    for (;;) {
        while (!g_o.go && !g_o.quit) pthread_cond_wait(&g_oc, &g_om);
        if (g_o.quit) break;
        uint8_t got[0x290]; tf(got, g_o.now); int32_t n; uint32_t attr; memcpy(&n, got + 8, 4); memcpy(&attr, got + 0x10 + 8, 4);
        g_o.ok = n == g_o.want_n && (n == 0 || attr == g_o.want_attr); g_o.go = 0; pthread_cond_broadcast(&g_oc);
    }
    pthread_mutex_unlock(&g_om); return NULL;
}
static pthread_t g_ot; static int g_ot_up;
// one read from the second thread: n touch points, the first with attribute `attr`
static void other_read(uint64_t now, int n, uint32_t attr) {
    if (!g_ot_up) { pthread_create(&g_ot, NULL, other_thread, NULL); g_ot_up = 1; }
    pthread_mutex_lock(&g_om); g_o.now = now; g_o.want_n = n; g_o.want_attr = attr; g_o.go = 1; pthread_cond_broadcast(&g_oc);
    while (g_o.go) pthread_cond_wait(&g_oc, &g_om);
    pthread_mutex_unlock(&g_om);
    cases++; if (g_o.ok) printf("✓ other thread read: %d point(s), attribute %u\n", n, attr); else { fails++; printf("✗ other thread read: expected %d point(s), attribute %u\n", n, attr); }
}
int main(void) {
    const uint64_t T0 = 1000000000ull;
    // 1 Down: id 2 at (0.5, 0.25) -> Start, x = 0.5*1280 = 640, y = 0.25*720 = 180, delta_time = 0 on the first read
    dm_touch a = {2, 0.5f, 0.25f}; dm_touch_set(&a, 1);
    expect("press reports Start (640, 180)", T0, 1, 1, (want_pt[]){{0, 1, 2, 640, 180}});
    // 2 Move to (0.75, 0.5) -> attribute 0, x = 960, y = 360, delta_time = 16,666,667 ns
    a.x = 0.75f; a.y = 0.5f; dm_touch_set(&a, 1);
    expect("move attribute 0 (960, 360), delta_time is the interval between two reads", T0 + 16666667, 2, 1, (want_pt[]){{16666667, 0, 2, 960, 360}});
    // 3 Lifted -> End reported at the last position, and the next read has 0 touch points
    dm_touch_set(NULL, 0);
    expect("lift reports End (960, 360)", T0 + 33333334, 3, 1, (want_pt[]){{16666667, 2, 2, 960, 360}});
    expect("0 touch points after End", T0 + 50000001, 4, 0, NULL);
    // 4 Down and up between two reads (id 0 at (0.1, 0.1)) -> Start (128, 72) this time, End next time, empty the time after
    dm_touch b = {0, 0.1f, 0.1f}; dm_touch_set(&b, 1); dm_touch_set(NULL, 0);
    expect("short-press latch: Start first (128, 72)", T0 + 66666668, 5, 1, (want_pt[]){{16666667, 1, 0, 128, 72}});
    expect("short-press latch: then End", T0 + 83333335, 6, 1, (want_pt[]){{16666667, 2, 0, 128, 72}});
    expect("empty after the short-press latch", T0 + 100000002, 7, 0, NULL);
    // 5 Clamping: (0.9999, 1.5) -> x = min(1279, ⌊0.9999*1280⌋ = 1279), y = min(719, 1080) = 719; (-0.2, -1) -> 0, 0
    dm_touch c[2] = {{3, 0.9999f, 1.5f}, {4, -0.2f, -1.0f}}; dm_touch_set(c, 2);
    expect("coordinates clamped to [0,1279]×[0,719]", T0 + 116666669, 8, 2, (want_pt[]){{16666667, 1, 3, 1279, 719}, {16666667, 1, 4, 0, 0}});
    dm_touch_set(NULL, 0); tf((uint8_t[0x290]){0}, T0 + 133333336);                  // sample 9: two End
    expect("empty after both Ends", T0 + 150000003, 10, 0, NULL);
    // 6 Two fingers id 5 and 1 (pushed with 5 first) -> ascending by id: 1 comes first
    dm_touch d[2] = {{5, 0.25f, 0.5f}, {1, 0.5f, 0.75f}}; dm_touch_set(d, 2);
    expect("multiple fingers in ascending id order (1:(640,540) 5:(320,360))", T0 + 166666670, 11, 2, (want_pt[]){{16666667, 1, 1, 640, 540}, {16666667, 1, 5, 320, 360}});
    dm_touch_set(NULL, 0); tf((uint8_t[0x290]){0}, T0 + 183333337);                 // sample 12: two End
    tf((uint8_t[0x290]){0}, T0 + 200000004);                                         // sample 13: empty
    // 7 Same id pressed again before End is reported: id 3 down (Start) -> lifted -> immediately down again at (0.5, 0.5) -> this read reports End (old position), the next reports a new Start
    dm_touch e = {3, 0.25f, 0.25f}; dm_touch_set(&e, 1);
    expect("before the re-press: Start (320, 180)", T0 + 216666671, 14, 1, (want_pt[]){{16666667, 1, 3, 320, 180}});
    dm_touch_set(NULL, 0); e.x = 0.5f; e.y = 0.5f; dm_touch_set(&e, 1);
    expect("re-press: the old End first (320, 180)", T0 + 233333338, 15, 1, (want_pt[]){{16666667, 2, 3, 320, 180}});
    expect("re-press: then the new Start (640, 360)", T0 + 250000005, 16, 1, (want_pt[]){{16666667, 1, 3, 640, 360}});
    dm_touch_set(NULL, 0); tf((uint8_t[0x290]){0}, T0 + 266666672);                 // sample 17: End of id 3
    tf((uint8_t[0x290]){0}, T0 + 283333339);                                         // sample 18: empty
    // 8 Two threads read the screen (Ninja Village: a poller and the thread that feeds Unity's mouse): each is told Start and End once, whichever reads first
    dm_touch f = {6, 0.5f, 0.5f}; dm_touch_set(&f, 1);
    expect("two readers: this thread gets Start", T0 + 300000006, 19, 1, (want_pt[]){{16666667, 1, 6, 640, 360}});
    other_read(T0 + 316666673, 1, 1);                                                        // sample 20
    dm_touch_set(NULL, 0);
    expect("two readers: this thread then gets End", T0 + 333333340, 21, 1, (want_pt[]){{16666667, 2, 6, 640, 360}});
    other_read(T0 + 350000007, 1, 2);                                                        // sample 22
    expect("two readers: empty once both have had End", T0 + 366666674, 23, 0, NULL);
    dm_touch g1 = {7, 0.5f, 0.5f}; dm_touch_set(&g1, 1);
    other_read(T0 + 383333341, 1, 1);                                                        // sample 24: the other thread reads first this time
    expect("two readers: the other thread took its Start, this one still gets its own", T0 + 400000008, 25, 1, (want_pt[]){{16666667, 1, 7, 640, 360}});
    pthread_mutex_lock(&g_om); g_o.quit = 1; pthread_cond_broadcast(&g_oc); pthread_mutex_unlock(&g_om); if (g_ot_up) pthread_join(g_ot, NULL);
    printf("== %d checks, %d failed ==\n", cases, fails);
    return fails != 0;
}
