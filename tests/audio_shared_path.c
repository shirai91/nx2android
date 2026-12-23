// The Android output path (hle_audio.c over android/compat/audiotoolbox_aaudio.c, both production C) on a model of AAudio's shared MMAP endpoint: every stream open at the
// same time plays through one endpoint, which exists until the last of them is closed. A stuck endpoint takes a few callbacks' worth of data and then no more, as on an
// AYN Odin 3 after a night asleep. AUDIO_UNIT_C is audiotoolbox_aaudio.c without its ELF-only assembly (tests/test_audio_shared_path.py)
#include "hle_audio.c"
#include AUDIO_UNIT_C
#include <assert.h>

OSStatus dm_aaudio_big(OSStatus (*fn)(AudioUnit), AudioUnit u) { return fn(u); }

struct AAudioStreamStruct { AAudioStream_dataCallback cb; void *ud; int bytes, ep; pthread_t th; _Atomic int run, state; };
struct AAudioStreamBuilderStruct { AAudioStream_dataCallback cb; void *ud; int ch; };
static pthread_mutex_t g_ep = PTHREAD_MUTEX_INITIALIZER;
static int g_refs, g_endpoint;              // streams on the current endpoint, and its number (a new one for the first stream after the last was closed)
static _Atomic int g_stuck_endpoint = -1;   // the endpoint that no longer plays
static int refs(void) { pthread_mutex_lock(&g_ep); int n = g_refs; pthread_mutex_unlock(&g_ep); return n; }
static int endpoint(void) { pthread_mutex_lock(&g_ep); int n = g_endpoint; pthread_mutex_unlock(&g_ep); return n; }

static void *stream_thread(void *p) {
    AAudioStream *s = p; static _Thread_local uint8_t buf[240 * 2 * 6];
    for (int room = 4; atomic_load(&s->run); usleep(5000)) {
        if (s->ep == atomic_load(&g_stuck_endpoint) && room-- <= 0) { room = 0; continue; }
        if (s->cb(s, s->ud, buf, 240) == AAUDIO_CALLBACK_RESULT_STOP) { atomic_store(&s->state, AAUDIO_STREAM_STATE_STOPPED); break; }
    }
    return NULL;
}
aaudio_result_t AAudio_createStreamBuilder(AAudioStreamBuilder **b) { *b = calloc(1, sizeof **b); return AAUDIO_OK; }
void AAudioStreamBuilder_setDataCallback(AAudioStreamBuilder *b, AAudioStream_dataCallback cb, void *ud) { b->cb = cb; b->ud = ud; }
aaudio_result_t AAudioStreamBuilder_openStream(AAudioStreamBuilder *b, AAudioStream **out) {
    AAudioStream *s = calloc(1, sizeof *s); s->cb = b->cb; s->ud = b->ud; s->state = AAUDIO_STREAM_STATE_OPEN;
    pthread_mutex_lock(&g_ep); if (!g_refs++) g_endpoint++; s->ep = g_endpoint; pthread_mutex_unlock(&g_ep);
    *out = s; return AAUDIO_OK;
}
aaudio_result_t AAudioStreamBuilder_delete(AAudioStreamBuilder *b) { free(b); return AAUDIO_OK; }
aaudio_result_t AAudioStream_requestStart(AAudioStream *s) {
    atomic_store(&s->run, 1); atomic_store(&s->state, AAUDIO_STREAM_STATE_STARTED);
    return pthread_create(&s->th, NULL, stream_thread, s) ? -1 : AAUDIO_OK;
}
aaudio_result_t AAudioStream_requestStop(AAudioStream *s) {
    if (atomic_exchange(&s->run, 0)) pthread_join(s->th, NULL);
    atomic_store(&s->state, AAUDIO_STREAM_STATE_STOPPED); return AAUDIO_OK;
}
aaudio_result_t AAudioStream_close(AAudioStream *s) {
    if (atomic_exchange(&s->run, 0)) pthread_join(s->th, NULL);
    pthread_mutex_lock(&g_ep); g_refs--; pthread_mutex_unlock(&g_ep); free(s); return AAUDIO_OK;
}
aaudio_stream_state_t AAudioStream_getState(AAudioStream *s) { return atomic_load(&s->state); }
aaudio_result_t AAudioStream_waitForStateChange(AAudioStream *s, aaudio_stream_state_t from, aaudio_stream_state_t *next, int64_t ns) { (void)from; (void)ns; *next = atomic_load(&s->state); return AAUDIO_OK; }
int32_t AAudioStream_getDeviceId(AAudioStream *s) { (void)s; return 2; }
const char *AAudio_convertResultToText(aaudio_result_t r) { (void)r; return ""; }

// What the host needs from its other files
enum { N = 3 };
static uint32_t g_key[N]; static void *g_obj[N];
void *objmap_get(const void *k) { for (int i = 0; i < N; i++) if (k == &g_key[i]) return g_obj[i]; return NULL; }
void objmap_put(const void *k, void *o) { for (int i = 0; i < N; i++) if (k == &g_key[i]) g_obj[i] = o; }
void *objmap_del(const void *k) { void *o = objmap_get(k); objmap_put(k, NULL); return o; }
module_t *module_of(const void *a) { (void)a; return NULL; }
void dm_guest_write_prepare(void *a, size_t n) { (void)a; (void)n; }
void dm_host_helper_qos(qos_class_t q) { (void)q; }
int dm_thread_in_background(void) { return 0; }
uint64_t now_ns(void) { return clock_gettime_nsec_np(CLOCK_MONOTONIC); }
double dm_log_elapsed(void) { return 0; }
void hle_bind_system_event(void *e, int autoclear) { (void)e; (void)autoclear; }
int hle_signal_bound_system_event(void *e) { (void)e; return 1; }

static uint64_t calls(int i) { return atomic_load(&((aout *)g_obj[i])->cb_n); }
// every output from `first` on is called back by the device over 300 ms. 8 callbacks, not the 60 of an exact 5 ms sleep: a loaded macOS CI runner sleeps several times longer.
// A stuck endpoint gives 4 at most (stream_thread's room), so 8 still tells the two apart
static int all_play(int first) {
    uint64_t n[N]; for (int i = first; i < N; i++) n[i] = calls(i);
    usleep(300000);
    for (int i = first; i < N; i++) if (calls(i) < n[i] + 8) return 0;
    return 1;
}
static int plays_within(int first, int ms) { for (uint64_t end = now_ns() + (uint64_t)ms * 1000000; now_ns() < end;) if (all_play(first)) return 1; return 0; }

int main(int argc, char **argv) {
    assert(argc == 2); assert(setenv("DM_AUDIO", "1", 1) == 0);
    _Alignas(uint32_t) const uint8_t param[8] = {0};
    for (int i = 0; i < N; i++) { assert(h_au_OpenDef0(&g_key[i], param) == RES_OK); assert(h_au_Start(&g_key[i]) == RES_OK); }
    assert(all_play(0) && refs() == N && endpoint() == 1);
    if (!strcmp(argv[1], "stuck")) {
        atomic_store(&g_stuck_endpoint, 1);
        assert(plays_within(0, 15000));
        assert(endpoint() == 2 && refs() == N);
    } else if (!strcmp(argv[1], "stuck_beside_stopped")) {   // an output the game has stopped keeps its stream for a while: it must not keep the stuck endpoint
        h_au_Stop(&g_key[0]);
        atomic_store(&g_stuck_endpoint, 1);
        assert(plays_within(1, 15000));
        assert(endpoint() == 2);
    } else if (!strcmp(argv[1], "one_stalls")) {   // one output alone stalls: the others keep their streams and never stop playing
        aout *a = g_obj[0]; AAudioStream *s = a->au->st, *s1 = ((aout *)g_obj[1])->au->st;
        atomic_store(&s->run, 0); pthread_join(s->th, NULL);
        assert(plays_within(0, 15000));
        assert(endpoint() == 1 && ((aout *)g_obj[1])->au->st == s1);
    } else if (!strcmp(argv[1], "long_pause")) {   // in the background past HOLD_MAX_S the endpoint is given back, and the return opens a new one
        dm_audio_suspend(1);
        usleep(300000); assert(refs() == N);   // a short pause keeps the streams
        for (int i = 0; i < 150 && refs(); i++) usleep(100000);   // the hold time is counted in silence played, 200 callbacks: longer than 1 s where the sleeps are
        assert(refs() == 0);
        dm_audio_suspend(0);
        assert(all_play(0) && endpoint() == 2 && refs() == N);
    } else assert(0);
    for (int i = 0; i < N; i++) h_au_Close(&g_key[i]);
    assert(refs() == 0);
    return 0;
}
