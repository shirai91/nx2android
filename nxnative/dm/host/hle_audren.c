// nn::audio AudioRenderer (audren) -- in-process rendering: use the complete renderer the game's SDK ships with, no mixer of our own.
// Newer SDKs link the renderer server side (nn::audio::server: InfoUpdater / CommandGenerator ...) and the CPU version of the DSP command processing (nn::audio::dsp::CommandListProcessor:
// ADPCM / PCM decoding, resampling, mixing, reverb / delay / biquad / limiter / compressor ...) into the application, for the "CPU rendering + manual execution" mode (AudioRendererParameter
// +0x2c renderingDevice = 1 CPU, +0x30 executionMode = 1 manual). In this mode OpenAudioRenderer goes through the in-process DFC manager (CreateAudioRendererManagerByDfc),
// RequestUpdate is parsed in-process, and rendering happens on the CPU of whichever thread calls nn::audio::ExecuteAudioRendererRendering, which then signals the game's renderer event.
// The host does three things:
//   1. Takes over GetAudioRendererWorkBufferSize / OpenAudioRenderer: switches the parameter to CPU + manual and calls the SDK original (the work buffer size follows the modified parameter);
//   2. A render thread (a guest thread started by the host): renders one frame whenever the output hands back a 5 ms buffer, so pacing follows the sound card clock;
//   3. Takes over AudioRendererImpl::ExecuteAudioRendererRendering (reached through the PLT): generates commands and runs CommandListProcessor like the original,
//      then finds the DeviceSink command in the command list (a no-op for the CPU processor) and clamps its input mix buffers (int32 holding 16-bit range) to int16 stereo for AudioOut (hle_audio.c).
// Command list format (SDK 16): header +0x04 command count, +0x08 mix buffer address, +0x10 buffer count, +0x14 samples per frame, +0x18 sample rate, commands from +0x20;
//   each command +0x00 magic 0xcafebabe, +0x04 enabled, +0x05 command ID (DeviceSink = 0x13), +0x06 size; DeviceSink +0x128 upsampler buffer, +0x130 input count, +0x134 input indices (s16).
#include <stdarg.h>
#include "hle.h"
#include <math.h>
#include <stdatomic.h>
#include <time.h>
#include <unistd.h>

void *dm_guest_thread_spawn(void (*fn)(void *), void *arg, int prio, size_t stack_size);
void dm_guest_thread_join(void *tt);
void *dm_pcmout_open(int ch);
void dm_pcmout_close(void *k);
void dm_pcmout_start(void *k);
int dm_pcmout_append(void *k, void *b);
void *dm_pcmout_released(void *k);
void dm_pcmout_wait(void *k, int ms);

// P_SIZE: bytes of the game's AudioRendererParameter copied before the two fields are changed. SDK 16's struct is 0x38 bytes; SDK 8's (Link's Awakening) has one more word,
// its revision at +0x38: copying only 0x38 left the revision uninitialized and the SDK rejected it (CheckValidRevision, Result 0x499). The SDK reads only its own size of the copy
enum { P_DEVICE = 0x2c, P_MODE = 0x30, P_SIZE = 0x40, WORK_PAGE = 0x1000, FRAME_MAX = 1024, NBUF = 4 };
static int g_nmix;   // the renderer's mix buffer count (AudioRendererParameter +8; the largest of the open renderers): DeviceSink's input indices name buffers below it
// A 32-bit game's SDK functions are 32-bit code: each one this file calls has a host function of its 64-bit shape here that calls it through the translation. Objects the SDK fills in
// for the caller (parameter, handle) go over the guest stack
static void *gsym64(const char *n) { void *p = guest_sym(n); if (!p) die("audren: missing SDK symbol %s", n); return p; }
#define A32(p) arm32_addr(p)
#define F32(n) ({ static uint32_t f_; if (!f_) f_ = arm32_addr(gsym64(n)); f_; })
enum { A32_PARAM = 0x40 };
static size_t a32_worksize(const uint8_t *p) { uint32_t m = arm32_stack_push(p, A32_PARAM), r = arm32_call(F32("_ZN2nn5audio30GetAudioRendererWorkBufferSizeERKNS0_22AudioRendererParameterE"), m, 0, 0, 0); arm32_stack_pop(A32_PARAM); return r; }
static Result a32_create_ev(void *ev, int clear, int ip) { return arm32_call(F32("_ZN2nn2os17CreateSystemEventEPNS0_15SystemEventTypeENS0_14EventClearModeEb"), A32(ev), (uint32_t)clear, (uint32_t)ip, 0); }
static void a32_destroy_ev(void *ev) { arm32_call(F32("_ZN2nn2os18DestroySystemEventEPNS0_15SystemEventTypeE"), A32(ev), 0, 0, 0); }
static void a32_signal_ev(void *ev) { arm32_call(F32("_ZN2nn2os17SignalSystemEventEPNS0_15SystemEventTypeE"), A32(ev), 0, 0, 0); }
static void a32_exec(void *h, void *ev) { arm32_call(F32("_ZN2nn5audio29ExecuteAudioRendererRenderingENS0_19AudioRendererHandleE"), A32(h), A32(ev), 0, 0); }
static Result a32_open(void **h, void *ev, const uint8_t *p, void *work, size_t sz) {   // h: the game's two-word handle, in guest memory
    uint32_t m = arm32_stack_push(p, A32_PARAM);
    uint32_t r = ev ? arm32_call6(F32("_ZN2nn5audio17OpenAudioRendererEPNS0_19AudioRendererHandleEPNS_2os11SystemEventERKNS0_22AudioRendererParameterEPvj"), A32(h), A32(ev), m, A32(work), (uint32_t)sz, 0)
                    : arm32_call(F32("_ZN2nn5audio17OpenAudioRendererEPNS0_19AudioRendererHandleERKNS0_22AudioRendererParameterEPvj"), A32(h), m, A32(work), (uint32_t)sz);
    arm32_stack_pop(A32_PARAM); return r;
}
static Result a32_open0(void **h, const uint8_t *p, void *work, size_t sz) { return a32_open(h, NULL, p, work, sz); }
static void a32_close(void *h, void *st) { arm32_call(F32("_ZN2nn5audio18CloseAudioRendererENS0_19AudioRendererHandleE"), A32(h), A32(st), 0, 0); }
static void *a32_upsampler(void *m) { return arm32_ptr(arm32_call(F32("_ZN2nn5audio6server16UpsamplerManager8AllocateEv"), A32(m), 0, 0, 0)); }
static int a32_mode(void *s) { return (int)arm32_call(F32("_ZNK2nn5audio6server17AudioRenderSystem16GetExecutionModeEv"), A32(s), 0, 0, 0); }
static int a32_device(void *s) { return (int)arm32_call(F32("_ZNK2nn5audio6server17AudioRenderSystem18GetRenderingDeviceEv"), A32(s), 0, 0, 0); }
static uint8_t *a32_cbuf(void *s) { return arm32_ptr(arm32_call(F32("_ZNK2nn5audio6server17AudioRenderSystem26GetCommandBufferWorkBufferEv"), A32(s), 0, 0, 0)); }
static size_t a32_cbsz(void *s) { return arm32_call(F32("_ZNK2nn5audio6server17AudioRenderSystem30GetCommandBufferWorkBufferSizeEv"), A32(s), 0, 0, 0); }
static size_t a32_gen(void *s, void *b, size_t n) { return arm32_call(F32("_ZN2nn5audio6server17AudioRenderSystem15GenerateCommandEPvj"), A32(s), A32(b), (uint32_t)n, 0); }
static void a32_lock(void *m) { arm32_call(F32("_ZN2nn2os9LockMutexEPNS0_9MutexTypeE"), A32(m), 0, 0, 0); }
static void a32_unlock(void *m) { arm32_call(F32("_ZN2nn2os11UnlockMutexEPNS0_9MutexTypeE"), A32(m), 0, 0, 0); }
static void a32_tmax(void *p, uint32_t v) { arm32_call(F32("_ZN2nn5audio3dsp20CommandListProcessor17SetProcessTimeMaxEj"), A32(p), v, 0, 0); }
static void a32_setup(void *p, const void *cl, size_t n) { arm32_call(F32("_ZN2nn5audio3dsp20CommandListProcessor5SetupEPKvj"), A32(p), A32(cl), (uint32_t)n, 0); }
static void a32_process(void *p) { arm32_call(F32("_ZN2nn5audio3dsp20CommandListProcessor7ProcessEv"), A32(p), 0, 0, 0); }
static Result a32_update(void *s, void *o, size_t on, void *p, size_t pn, const void *in, size_t inn) {
    uint32_t a[7] = {A32(s), A32(o), (uint32_t)on, A32(p), (uint32_t)pn, A32(in), (uint32_t)inn};
    return arm32_calln(F32("_ZN2nn5audio6server17AudioRenderSystem6UpdateEPvjS3_jPKvj"), a, 7);
}
static const struct { const char *name; void *fn; } a32_fns[] = {   // by the 64-bit name this file asks for
    {"_ZN2nn5audio30GetAudioRendererWorkBufferSizeERKNS0_22AudioRendererParameterE", a32_worksize}, {"_ZN2nn2os17CreateSystemEventEPNS0_15SystemEventTypeENS0_14EventClearModeEb", a32_create_ev},
    {"_ZN2nn2os18DestroySystemEventEPNS0_15SystemEventTypeE", a32_destroy_ev}, {"_ZN2nn2os17SignalSystemEventEPNS0_15SystemEventTypeE", a32_signal_ev},
    {"_ZN2nn5audio29ExecuteAudioRendererRenderingENS0_19AudioRendererHandleE", a32_exec},
    {"_ZN2nn5audio17OpenAudioRendererEPNS0_19AudioRendererHandleEPNS_2os11SystemEventERKNS0_22AudioRendererParameterEPvm", a32_open},
    {"_ZN2nn5audio17OpenAudioRendererEPNS0_19AudioRendererHandleERKNS0_22AudioRendererParameterEPvm", a32_open0}, {"_ZN2nn5audio18CloseAudioRendererENS0_19AudioRendererHandleE", a32_close},
    {"_ZN2nn5audio6server16UpsamplerManager8AllocateEv", a32_upsampler}, {"_ZNK2nn5audio6server17AudioRenderSystem16GetExecutionModeEv", a32_mode},
    {"_ZNK2nn5audio6server17AudioRenderSystem18GetRenderingDeviceEv", a32_device}, {"_ZNK2nn5audio6server17AudioRenderSystem26GetCommandBufferWorkBufferEv", a32_cbuf},
    {"_ZNK2nn5audio6server17AudioRenderSystem30GetCommandBufferWorkBufferSizeEv", a32_cbsz}, {"_ZN2nn5audio6server17AudioRenderSystem15GenerateCommandEPvm", a32_gen},
    {"_ZN2nn2os9LockMutexEPNS0_9MutexTypeE", a32_lock}, {"_ZN2nn2os11UnlockMutexEPNS0_9MutexTypeE", a32_unlock},
    {"_ZN2nn5audio3dsp20CommandListProcessor17SetProcessTimeMaxEj", a32_tmax}, {"_ZN2nn5audio3dsp20CommandListProcessor5SetupEPKvm", a32_setup},
    {"_ZN2nn5audio3dsp20CommandListProcessor7ProcessEv", a32_process}, {"_ZN2nn5audio6server17AudioRenderSystem6UpdateEPvmS3_mPKvm", a32_update},
};
static void *gsym(const char *n) {
    if (g_is_arm32) { for (unsigned i = 0; i < sizeof a32_fns / sizeof *a32_fns; i++) if (!strcmp(a32_fns[i].name, n)) return a32_fns[i].fn; die("audren: %s has no 32-bit form", n); }
    return gsym64(n);
}
// A pointer field of a guest structure
static void *gptr(const void *at) { if (g_is_arm32) { uint32_t v; memcpy(&v, at, 4); return arm32_ptr(v); } void *v; memcpy(&v, at, 8); return v; }
static void gptr_set(void *at, const void *v) { if (g_is_arm32) { uint32_t w = arm32_addr(v); memcpy(at, &w, 4); } else memcpy(at, &v, 8); }
#define GWORD (g_is_arm32 ? 4 : 8)
// Where the SDK's structures keep the fields read here. 32-bit: SDK 6.5.0 (Rune Factory 4 Special), read off ExecuteAudioRendererRendering (sdk+0x1814cc), Update (+0x1808a0),
// CommandListProcessor::Setup / Process (+0x1930d8, +0x193120), GenerateDeviceSinkCommand (+0x183bd4) and SignalSystemEvent (+0xc631c)
#define EV_STATE (g_is_arm32 ? 0x1c : 0x28)     // SystemEventType: its state (1 a local event, 2 inter-process)
#define EV_CLEAR (g_is_arm32 ? 0x0a : 0x12)     // EventType: its clear mode
#define IMPL_SYS (g_is_arm32 ? 0x30 : 0x60)     // AudioRendererImpl: its AudioRenderSystem
#define CL_SAMPLES (g_is_arm32 ? 0x10 : 0x14)   // the command list: samples per frame, sample rate, the first command
#define CL_RATE (g_is_arm32 ? 0x14 : 0x18)
#define CL_FIRST (g_is_arm32 ? 0x18 : 0x20)
#define SINK_SIZE (g_is_arm32 ? 0x130 : 0x148)  // DeviceSink (32-bit: the SDK 6 header, ID 0x10): size, upsample buffer, input count, input indices
#define SINK_UP (g_is_arm32 ? 0x118 : 0x128)
#define SINK_N (g_is_arm32 ? 0x11c : 0x130)
#define SINK_IN (g_is_arm32 ? 0x120 : 0x134)
static void cpu_manual(uint8_t *dst, const uint8_t *src) { memcpy(dst, src, P_SIZE); *(int32_t *)(dst + P_DEVICE) = 1; *(int32_t *)(dst + P_MODE) = 1; }

static size_t ar_align(size_t n, size_t a) { return (n + a - 1) & ~(a - 1); }
// The renderer service's work-buffer requirement for a parameter, through renderer revision 15: the audren:u server's own formula, recovered from the service's
// sizing code and its revision gates and checked by running that code in isolation (no firmware code runs here; an unknown revision falls back to the SDK's size).
// It is not an emulator's copy: the service's command representation is independent of the client SDK's, and the SDK's local server instead sizes its own CPU
// structures, which is what inflates the requirement when its answer is forwarded. The game sizes its allocation by this, so it has to be the service's number
static size_t ar_service_work_size(const uint8_t *p) {
    uint32_t revision = *(const uint32_t *)(p + 0x34);
    if ((revision & 0xffffff) != 0x564552) revision = *(const uint32_t *)(p + 0x38);
    if ((revision & 0xffffff) != 0x564552 || revision < 0x31564552 || revision > 0x3f564552) return 0;
    unsigned r = (revision >> 24) - 0x30;
    size_t n[11];
    for (int i = 0; i < 11; i++) {
        if (i == 8) { n[i] = p[0x20]; continue; }   // voice-drop is a byte; the following public-struct padding is not initialized
        int32_t v = ((const int32_t *)p)[i];
        if (v < 0 || v > 0x100000) return 0;   // bound arithmetic even if the caller supplied an invalid parameter
        n[i] = (size_t)v;
    }
    size_t mix = n[2], sub = n[3], voices = n[4], sinks = n[5], effects = n[6], perf = n[7], splitters = n[9], dest = n[10], mixes = sub + 1;
    size_t size = ar_align(((sinks + sub) * 0x3c0 + n[1] * 4) * (mix + 6), 64);
    size += ar_align(mix * 4, 64) + sub * 0x400 + mixes * 0x940 + ar_align(mixes * 8, 16);
    size += voices * 0x1d0 + ar_align(voices * (r >= 15 ? 0x238 : 0x220), 16) + ar_align(voices * 8, 16);
    if (r >= 2) {
        size_t graph = mixes * mixes * 4 + mixes * 12 + 2 * ar_align(mixes, 64) / 8 + ar_align(mixes * mixes, 64) / 8;
        size += ar_align(graph, 16);
        size += splitters * 0x20 + ar_align(dest * (r >= 12 ? (r >= 15 ? 0x130 : 8) : 0xe0), 16);
        if (r < 5) size += ar_align(dest * 4, 16);
    }
    size += (effects + voices * 4) * 0x20 + 0x50;
    if (r >= 12 && splitters && dest) size += ar_align(dest * (r >= 14 ? 0xe0 : 0x80), 64);
    size = ar_align(size + (r >= 9 ? effects * 0x80 : 0), 64);
    size += (sinks + sub) * 0x280 + effects * (r >= 9 ? 0x530 : 0x4b0) + sinks * 0x170 + voices * 0x100 + 0x40;
    if (perf) {
        size_t frame = (sub + voices + sinks + effects + 1) * (r >= 5 ? 0x18 : 0x10) + (r >= 5 ? 0x990 : 0x658);
        size += ar_align(frame * (perf + 1), 64) + 0xc0;
    }
    size_t commands = 0x18000;
    if (r >= 5) commands = effects * 0x540 + sub * 0x3f24 + sinks * 0x130 + dest * 0x360
        + voices * (splitters * 0x50 + (r >= 8 ? 0x284 : 0x250)) + (voices + sub + effects + sinks + 0x65) * 0x28 + 0x2c4;
    return ar_align(size + commands + 0x7e, WORK_PAGE);
}
// The game sizes its allocation by the DSP service's budget (Eden #387: RTK14's own pools were only a few hundred bytes from full, and the extra CPU-sized
// allocation this port used to ask for pushed another one out — boot returned -51 and exited). The larger CPU representation the local SDK runs is
// backend storage the host supplies at open (ar_open)
HLE_FORCE("_ZN2nn5audio30GetAudioRendererWorkBufferSizeERKNS0_22AudioRendererParameterE", "renderer work buffer: DSP service budget, with extra local CPU backend storage supplied by the host",
          size_t, h_ar_WorkSize, const uint8_t *param) {
    static size_t (*orig)(const uint8_t *); if (!orig) orig = gsym("_ZN2nn5audio30GetAudioRendererWorkBufferSizeERKNS0_22AudioRendererParameterE");
    uint8_t p[P_SIZE]; cpu_manual(p, param); size_t n = orig(p);
    size_t service = *(int32_t *)(param + P_DEVICE) == 0 ? ar_service_work_size(p) : 0;
    size_t guest_n = service ? service : n;
    { static int once; if (!once++) LOG("audren: work buffer guest %#zx, local CPU/manual renderer %#zx", guest_n, n); }
    return guest_n;
}
// ---------- rendering and output ----------
static void *g_handle[2];                    // AudioRendererHandle (renderer object, client state)
static _Atomic int g_open;
static void *g_render_tt;                    // the render thread (ThreadType from dm_guest_thread_spawn): Close joins it before the SDK tears the renderer down
static int16_t g_frame[FRAME_MAX * 2]; static int g_frame_n;   // the latest frame (stereo int16)
static _Atomic uint64_t g_frames, g_nonsilent;
enum { CQ = 4 }; static int16_t g_cq[CQ][FRAME_MAX * 2]; static int g_cq_n[CQ]; static _Atomic uint32_t g_cq_head, g_cq_tail;   // output queue of catch-up frames
static pthread_mutex_t g_cq_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_cq_cv = PTHREAD_COND_INITIALIZER;   // the render thread signals each frame it takes off the queue (catch-up pacing)
static pthread_mutex_t g_order_mu = PTHREAD_MUTEX_INITIALIZER;   // the render thread's "queued frame or a new render" and the catch-up path's "render and queue" (frame order)
static void cq_popped(void) { pthread_mutex_lock(&g_cq_mu); pthread_cond_broadcast(&g_cq_cv); pthread_mutex_unlock(&g_cq_mu); }

typedef struct { void *ptr; uint64_t cap, size; } gbuf;       // same as the front of hle_audio.c's AudioOutBuffer
// The event ExecuteAudioRendererRendering signals after each render (the SystemEventType the game gave OpenAudioRenderer, kept at the handle's second word; SDK 11 and newer put
// a slot at that word): FM24 Touch's was valid when the renderer opened (state 1) and no longer by the first render, which the host runs in manual mode, so SignalSystemEvent
// (state at +0x28 neither 1 nor 2) aborted (sdk+0x1e1390 → sdk+0x12bc10). On the Switch the service signals the game's event through its kernel handle and the game does not call
// ExecuteAudioRendererRendering. Such an event is replaced with one the host owns (auto-clear), which nothing waits on
static int g_ev_layout;   // 1: the handle's second word is the event itself (SDK 10 and older, with DM_AUDREN_EVENT_DIRECT: Refunct's sdk+0x8adf8 stores it and
                          // ExecuteAudioRendererRendering passes it to SignalSystemEvent); 2: it holds a slot whose first word is the event (SDK 11 and newer, FM24 Touch).
                          // 0: this SDK keeps neither, and the check stays off. 3: SDK 10 and older whose event was a local event at open, made an inter-process one there (below)
// Reading the state differs with the layout: the second word itself is the SystemEventType under layout 1, so a slot-style dereference would read the event's own first field and,
// on a replacement, write the host's event over it -- OCTOPATH TRAVELER (SDK 3.5.1) crashed there and stays on the old path (no check). FM24 Touch (SDK 16) and Refunct
// (SDK 6.4.0) both destroy the event after opening the renderer, as the service holds its own handle on the Switch
// The state byte alone does not tell a live event from memory reused since: Dokyusei: Bangin' Summer (SDK 17) passes an event on its stack and destroys it right after the open. By the
// first render the byte was leftover data (0, 32, 72, 120 ...), and in about 1 of 4 starts it was 1 or 2: the SDK then signalled that memory (SIGSEGV or an abort within 1 s of the start).
// So a local event (state 1) must also keep what it had at the open: its state, and the three bytes EventType never changes while it lives (InitializeEvent writes +0x11 initially
// signalled, +0x12 clear mode, +0x13 initialised; FinalizeEvent clears the last: SDK 17 sdk+0x12f810, +0x12f870), and its wait list's two pointers are never NULL
static uint8_t g_ev_st0, g_ev_fix0[3];
static int ev_alive(const uint8_t *ev) {
    uint8_t st = ev[EV_STATE]; if (st != 1 && st != 2) return 0;
    if (g_ev_layout != 2) return 1;
    if (st != g_ev_st0) return 0;
    return st == 2 || (!memcmp(ev + EV_CLEAR - 1, g_ev_fix0, sizeof g_ev_fix0) && gptr(ev) && gptr(ev + GWORD));
}
static void ev_check(void) {
    if (!g_ev_layout || g_ev_layout == 3 || !g_handle[1]) return;   // layout 3: the host owns the binding, nothing to replace
    void *ev = g_ev_layout == 1 ? g_handle[1] : gptr(g_handle[1]);
    if (!ev) return;   // a layout 2 open with a NULL slot stayed untouched before (no event to reconcile)
    uint8_t st = ((const uint8_t *)ev)[EV_STATE]; if (ev_alive(ev)) return;
    static uint64_t own64[32]; static int made; static uint32_t own32; if (g_is_arm32 && !own32) own32 = arm32_alloc_aux(sizeof own64, 16);
    void *own = g_is_arm32 ? arm32_ptr(own32) : own64;
    if (!made) { Result (*cse)(void *, int, int) = gsym("_ZN2nn2os17CreateSystemEventEPNS0_15SystemEventTypeENS0_14EventClearModeEb"); Result rc = cse ? cse(own, 1, 0) : RES_FAIL; made = 1;
                 LOG("audren: the renderer's event %p is no longer an event (state %d): the SDK signals one of the host's instead (%#x)", ev, st, rc); }
    if (g_ev_layout == 1) g_handle[1] = own; else gptr_set(g_handle[1], own);
}
// DM_AUDREN_SECOND=1 (profile): a second renderer the game opens while the first is running is driven too, by the same render thread right after each frame of the first, its
// DeviceSink output mixed into the same block. Crash Team Racing Nitro-Fueled's Bink movies open their own renderer (48 kHz, 32 voices) beside the game's (32 kHz); closing a movie
// stops its voice, requests the memory pool detach, updates, and waits on that renderer's event until the pool is detached (main+0x46f7a0). Undriven, its event never signaled and
// the main thread waited forever after the first logo movie. Off: the second renderer is left undriven, as before
static int g_second = -1;                    // the switch (read once)
static void *g2_handle[2]; static int g2_open;   // the second renderer, under g2_mu (Close takes it before the SDK frees the renderer)
static pthread_mutex_t g2_mu = PTHREAD_MUTEX_INITIALIZER;
static uint8_t *g_sys_main;                  // the first renderer's AudioRenderSystem (its updates keep the catch-up logic; the second's go straight to the SDK)
static __thread int t_which;                 // 1: this exec is the render thread's for the first renderer, 2: for the second
static int16_t g2_frame[FRAME_MAX * 2]; static int g2_frame_n;
static int second_on(void) { if (g_second < 0) { const char *e = getenv("DM_AUDREN_SECOND"); g_second = e && *e == '1'; } return g_second; }
static void render_main(void *arg) {
    (void)arg;
    void (*exec)(void *, void *) = gsym("_ZN2nn5audio29ExecuteAudioRendererRenderingENS0_19AudioRendererHandleE");
    void *out = dm_pcmout_open(2);
    static int16_t data[NBUF][FRAME_MAX * 2]; static gbuf bufs[NBUF]; gbuf *free_list[NBUF]; int nfree = NBUF;
    for (int i = 0; i < NBUF; i++) { bufs[i] = (gbuf){data[i], sizeof data[i], 0}; free_list[i] = &bufs[i]; }
    dm_pcmout_start(out);
    LOG("audren: render thread started (%d buffers in flight, paced by the output)", NBUF);
    while (atomic_load(&g_open)) {
        while (!nfree) {   // wait for the output to hand a block back (silent sink / sound card, one every 5 ms); it signals each release, so the thread sleeps until then (it used to poll every 1 ms)
            gbuf *b = dm_pcmout_released(out);
            if (b) { free_list[nfree++] = b; break; }
            dm_pcmout_wait(out, 10);
            if (!atomic_load(&g_open)) break;
        }
        if (!nfree) break;
        // Queued catch-up output first, else a render of our own: decided and done under g_order_mu, which the catch-up path holds while it renders and queues. Checked without it,
        // the queue looked empty while an update was rendering a catch-up frame; this thread's render then waited for that one, came out a frame later and was played first, the
        // queued frame after it: two 5 ms frames swapped. Animal Crossing: New Horizons' voices clicked at frame boundaries (all 253 jumps in 5 minutes on a 240-sample edge)
        gbuf *b = free_list[--nfree]; int got, popped = 0;
        pthread_mutex_lock(&g_order_mu);
        uint32_t h = atomic_load(&g_cq_head);
        if (h != atomic_load(&g_cq_tail)) {
            got = g_cq_n[h % CQ]; if (got) memcpy(b->ptr, g_cq[h % CQ], (size_t)got * 4);   // (copied before the slot is handed back)
            atomic_store(&g_cq_head, h + 1); popped = 1;
        } else {   // SDK: generate commands → CPU processing (output taken in the host takeover) → signal the game's renderer event
            // Layout 1: the render gets no event and the host signals it after, if it is still an event then. ExecuteAudioRendererRendering renders and then signals its
            // second argument (none when NULL: sdk+0x1545f0 in Moving Out's SDK 9.4.1), and the render can wait on the renderer's update lock while an update waits for
            // queue space (up to 50 ms, h_ars_Update). Moving Out destroys a movie renderer's event before it closes the renderer: skipping a movie with A in handheld
            // destroyed it inside that wait, after ev_check, and SignalSystemEvent aborted (state not 1 or 2; 2 of 2 skips)
            // SDK 10 and older without the layout check take the same path: Pixel Puzzle Makeout League (SDK 10.4.1) destroys its intro movie renderer's event when the movie
            // stops, inside such a render, and SignalSystemEvent aborted (sdk+0x33a2ac from ExecuteAudioRendererRendering+0x3c, every start). The event is the second word there too
            ev_check(); g_frame_n = 0; t_which = 1;
            void *ev1 = g_ev_layout == 1 || (!g_ev_layout && DM_SDK_OLD(dm_sdk_major())) ? g_handle[1] : NULL, *ev2 = ev1 || g_ev_layout == 3 ? NULL : g_handle[1];
            // SDK 10 and older keep the event itself at the handle's second word, and the render signals it. One that is no event (state neither 1 nor 2: Five Nights at
            // Freddy's: Sister Location's, state 0 from the open on, SDK 10.4.1) aborted the first render in SignalSystemEvent (sdk+0x33a2a8): the path above renders without
            // it and leaves it unsignalled, since nothing can wait on it. Read only: OCTOPATH TRAVELER (SDK 3.5.1) crashed when the event check wrote here (ev_check, layout 1)
            if (ev1 && !g_ev_layout) { uint8_t st = ((const uint8_t *)ev1)[EV_STATE];
                if (st != 1 && st != 2) { static int said; if (!said++) LOG("audren: the renderer's event %p is no event (state %d): rendering without it", ev1, st); } }
            exec(g_handle[0], ev2); t_which = 0; got = g_frame_n; if (got) memcpy(b->ptr, g_frame, (size_t)got * 4);
            if (ev1) { uint8_t st = ((const uint8_t *)ev1)[EV_STATE]; static void (*sig)(void *); if (!sig) sig = gsym("_ZN2nn2os17SignalSystemEventEPNS0_15SystemEventTypeE");
                       if ((st == 1 || st == 2) && sig) sig(ev1); }
            if (g_ev_layout == 3) hle_signal_bound_system_event(g_handle[1]);   // by its kernel handle: the game may have moved the struct (layout 3 above)
        }
        pthread_mutex_unlock(&g_order_mu);
        if (g_second > 0) {   // the second renderer (DM_AUDREN_SECOND): one frame per block, mixed in
            pthread_mutex_lock(&g2_mu);
            if (g2_open) {
                g2_frame_n = 0; t_which = 2; exec(g2_handle[0], g2_handle[1]); t_which = 0;
                int n2 = g2_frame_n; int16_t *d = b->ptr;
                if (n2 > 0) {
                    if (!got) { memset(d, 0, (size_t)n2 * 4); got = n2; }
                    int m = n2 < got ? n2 : got;
                    for (int s = 0; s < 2 * m; s++) { int v = d[s] + g2_frame[s]; d[s] = (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v); }
                }
            }
            pthread_mutex_unlock(&g2_mu);
        }
        if (popped) cq_popped();
        int n = got ? got : 240;
        if (!got) memset(b->ptr, 0, (size_t)n * 4);
        b->size = (uint64_t)n * 4;
        // Diagnostic switch DM_AUDREN_DUMP=<file>: every block handed to the output, in play order (stereo int16, 48 kHz), with the frames that rendered nothing (zero-filled here)
        // and the queued catch-up frames counted in the log; judge clicks, gaps and clipping offline (devtools/pcm_glitches.py)
        { static FILE *df; static int on = -1; static uint64_t nb, nzero, nq;
          if (on < 0) { const char *e = getenv("DM_AUDREN_DUMP"); on = e && *e; if (on && !(df = fopen(e, "wb"))) { LOG("[RED] DM_AUDREN_DUMP cannot open %s", e); on = 0; } }
          if (df) { fwrite(b->ptr, 1, (size_t)b->size, df); nb++; nzero += !got; nq += popped;
                    if (nb % 12000 == 0) { fflush(df); LOG("audren dump: %llu blocks, %llu rendered nothing (zero-filled), %llu from the catch-up queue", (unsigned long long)nb, (unsigned long long)nzero, (unsigned long long)nq); } } }
        if (!dm_pcmout_append(out, b)) free_list[nfree++] = b;
    }
    dm_pcmout_close(out);   // the output would otherwise keep its sound card callback or silent sink running and hold one of the AudioOut slots after the renderer closes
    cq_popped();   // an update waiting for queue space (catch-up pacing) sees g_open cleared
}

// Both OpenAudioRenderer forms: CPU rendering + manual execution, then the host's render thread. With the event the game waits on it, which each render signals; without it the
// game paces its updates itself (Balatro: LÖVE's OpenAL Soft) and still needs the renderer to run every 5 ms: the form without an event used to start no render thread, so only the
// game's updates rendered (catch-up frames, which nothing played) and the game was silent.
// SDK 17.5.3's event form opens the renderer by calling the form without one through the PLT (sdk+0x1e489c, ROMANCE OF THE THREE KINGDOMS 8 REMAKE), which the loader binds to the
// hook below since that form has one (Balatro): the inner call started the render thread before the event form had created its event, and the outer call then logged a second
// renderer. The inner call (t_in_open) goes straight to the SDK with the host's copy of the parameter, as it did before the form without an event was hooked
static __thread int t_in_open;
static Result ar_open(void **out, void *ev, const uint8_t *param, void *work, size_t sz) {   // out: the game's handle, two pointers
    static Result (*orig_ev)(void **, void *, const uint8_t *, void *, size_t), (*orig)(void **, const uint8_t *, void *, size_t);
    if (!orig_ev) orig_ev = gsym("_ZN2nn5audio17OpenAudioRendererEPNS0_19AudioRendererHandleEPNS_2os11SystemEventERKNS0_22AudioRendererParameterEPvm");
    if (!orig) orig = gsym("_ZN2nn5audio17OpenAudioRendererEPNS0_19AudioRendererHandleERKNS0_22AudioRendererParameterEPvm");
    if (t_in_open) return orig(out, param, work, sz);
    uint8_t p[P_SIZE]; cpu_manual(p, param); if (*(int32_t *)(param + 8) > g_nmix) g_nmix = *(int32_t *)(param + 8);
    LOG("audren: OpenAudioRenderer%s rate %d samples per frame %d mix buffers %d submixes %d voices %d sinks %d effects %d splitters %d (original device %d mode %d → CPU / manual) work buffer %p+%#zx",
        ev ? "" : " (no event)", *(int32_t *)param, *(int32_t *)(param + 4), *(int32_t *)(param + 8), *(int32_t *)(param + 0xc), *(int32_t *)(param + 0x10), *(int32_t *)(param + 0x14),
        *(int32_t *)(param + 0x18), *(int32_t *)(param + 0x24), *(int32_t *)(param + P_DEVICE), *(int32_t *)(param + P_MODE), work, sz);
    // The application's buffer follows the DSP service contract; the local server's larger CPU command representation is a backend cost. Keep a full-size caller buffer
    // when it fits the backend, otherwise supply the backend storage here. The nested no-event open receives this same buffer and starts no second thread.
    void *owned = NULL;
    if (*(int32_t *)(param + P_DEVICE) == 0 && work && !((uintptr_t)work & (WORK_PAGE - 1)) && sz >= WORK_PAGE && !(sz & (WORK_PAGE - 1))) {
        size_t (*size)(const uint8_t *) = gsym("_ZN2nn5audio30GetAudioRendererWorkBufferSizeERKNS0_22AudioRendererParameterE");
        size_t need = size(p);
        size_t service = ar_service_work_size(p), guest_need = service ? service : need;
        // Smaller than what the service would ask: the host supplies the difference below, so the game's buffer is simply not used
        if (sz < guest_need) LOG("[RED] audren: the game's work buffer %#zx is below the service requirement %#zx: the host backs the renderer itself", sz, guest_need);
        if (need > sz) {
            if (g_is_arm32) {   // it must lie in the guest window, whose auxiliary pool is not freed: one block, kept for the next open
                static uint32_t own32; static size_t own_n; if (need > own_n) { own32 = arm32_alloc_aux(need, WORK_PAGE); own_n = need; }
                work = arm32_ptr(own32); memset(work, 0, need); sz = need; LOG("audren: host backs local renderer work buffer %p+%#zx", work, sz);
            } else {
            if (posix_memalign(&owned, WORK_PAGE, need)) { LOG("[RED] audren: cannot allocate local renderer work buffer %#zx", need); return RES_FAIL; }
            memset(owned, 0, need); work = owned; sz = need;
            LOG("audren: host backs local renderer work buffer %p+%#zx", work, sz); }
        }
    }
    t_in_open = 1; Result r = ev ? orig_ev(out, ev, p, work, sz) : orig(out, p, work, sz); t_in_open = 0;
    if (r) { free(owned); LOG("[RED] audren: SDK OpenAudioRenderer failed %#x", r); return r; }
    void *handle[2] = {gptr(out), gptr((uint8_t *)out + GWORD)};
    if (owned) objmap_put(handle[0], owned);   // Close releases it only after the render thread and the SDK have finished with it
    if (atomic_load(&g_open)) {
        if (second_on()) {
            pthread_mutex_lock(&g2_mu);
            int busy = g2_open; if (!busy) { g2_handle[0] = handle[0]; g2_handle[1] = handle[1]; g2_open = 1; }
            pthread_mutex_unlock(&g2_mu);
            if (!busy) { LOG("audren: a second renderer, driven by the render thread and mixed in (DM_AUDREN_SECOND)"); return r; }
        }
        LOG("[RED] audren: a second renderer (the host drives only one)"); return r;
    }
    g_handle[0] = handle[0]; g_handle[1] = handle[1];
    { static int direct = -1; if (direct < 0) { const char *e = getenv("DM_AUDREN_EVENT_DIRECT"); direct = e && atoi(e) != 0; }
      void *ev0 = handle[1]; uint8_t st = 0; g_ev_layout = 0;   // every open decides anew (a close and reopen must not keep an earlier layout)
      if (ev0 && direct && ev0 == ev) { st = ((const uint8_t *)ev0)[EV_STATE]; g_ev_layout = (st == 1 || st == 2) ? 1 : 0; }
      // SDK 10 and older in the host's manual mode make the renderer's event a local nn::os event (state 1), whose first words point at the struct itself. Piczle Lines DX
      // (Unreal Engine 4, SDK 9) moves the struct after the open: the old memory held another object by the first render (state 108), the render left the moved event
      // unsignalled and the audio thread waited forever (3 frames shown; another run aborted on a SignalEvent with a garbage handle). On the Switch the service signals the
      // event through a kernel handle, which a move keeps: the event is made an inter-process one here, on the opening thread, and the render thread signals it by its handle
      else if (ev0 && ev0 == ev && DM_SDK_OLD(dm_sdk_major()) && ((const uint8_t *)ev0)[EV_STATE] == 1 && !(getenv("DM_AUDREN_EVENT_KEEP") && atoi(getenv("DM_AUDREN_EVENT_KEEP")))) {
          int clear = ((const uint8_t *)ev0)[EV_CLEAR];   // the local event's clear mode (EventType +0x12), kept
          static void (*destroy)(void *); if (!destroy) destroy = gsym("_ZN2nn2os18DestroySystemEventEPNS0_15SystemEventTypeE");
          if (destroy) { destroy(ev0); hle_rebind_system_event(ev0, clear); st = ((const uint8_t *)ev0)[EV_STATE]; g_ev_layout = st == 2 ? 3 : 0; } }
      else if (ev0 && !DM_SDK_OLD(dm_sdk_major())) { void *ev1 = gptr(ev0); st = ev1 ? ((const uint8_t *)ev1)[EV_STATE] : 0; g_ev_layout = (st == 1 || st == 2) && ev1 == ev ? 2 : 0;
          if (g_ev_layout == 2) { g_ev_st0 = st; memcpy(g_ev_fix0, (const uint8_t *)ev1 + EV_CLEAR - 1, sizeof g_ev_fix0); } }
      LOG("audren: renderer event %p state %d at open (the renderer's event check %s%s)", ev0, st, g_ev_layout ? "on, " : "off", g_ev_layout == 1 ? "the second word is the event" : g_ev_layout == 2 ? "a slot" : g_ev_layout == 3 ? "made inter-process, signalled by its handle" : ""); }
    atomic_store(&g_open, 1);
    g_render_tt = dm_guest_thread_spawn(render_main, NULL, 9, 0x10000);
    return r;
}
HLE_FORCE("_ZN2nn5audio17OpenAudioRendererEPNS0_19AudioRendererHandleEPNS_2os11SystemEventERKNS0_22AudioRendererParameterEPvm", "open the renderer (with event): CPU rendering + manual execution, the host starts a render thread",
          Result, h_ar_Open, void **handle, void *ev, const uint8_t *param, void *work, size_t sz) { return ar_open(handle, ev, param, work, sz); }
HLE_FORCE("_ZN2nn5audio17OpenAudioRendererEPNS0_19AudioRendererHandleERKNS0_22AudioRendererParameterEPvm", "open the renderer (no event): CPU rendering + manual execution, the host starts a render thread",
          Result, h_ar_Open0, void **handle, const uint8_t *param, void *work, size_t sz) { return ar_open(handle, NULL, param, work, sz); }
HLE_FORCE("_ZN2nn5audio18CloseAudioRendererENS0_19AudioRendererHandleE", "close the renderer: stop the host render thread first, then hand over to the SDK", void, h_ar_Close, void *obj, void *state) {
    static void (*orig)(void *, void *); if (!orig) orig = gsym("_ZN2nn5audio18CloseAudioRendererENS0_19AudioRendererHandleE");
    // Join the render thread first (it checks g_open every round and at most every 10 ms while waiting for the output): it may be inside exec(), which uses the renderer the SDK is about to free.
    // A fixed 20 ms sleep used to stand in for this, and a renderer reopened inside that window ran a second thread over the first one's static buffers
    if (obj == g_handle[0] && g_render_tt) { atomic_store(&g_open, 0); dm_guest_thread_join(g_render_tt); g_render_tt = NULL; }
    if (obj == g_handle[0]) g_sys_main = NULL;   // a renderer opened after this one is the first again: its AudioRenderSystem takes g_sys_main on its first update
    if (g_second > 0) { pthread_mutex_lock(&g2_mu); if (g2_open && obj == g2_handle[0]) { g2_open = 0; LOG("audren: second renderer closed"); } pthread_mutex_unlock(&g2_mu); }
    void *owned = objmap_del(obj);
    orig(obj, state);
    free(owned);   // the host-backed CPU work buffer (ar_open), after the render thread has joined and the SDK is done
}

// DeviceSink input mix buffers → int16 stereo. The command ID is 0x13 in SDK 16; SDK 20 inserted a command before it, making it 0x14 (written at sdk+0x233f44); SDK 8 (Link's Awakening)
//   has four fewer commands before it, making it 0x10. The layout is the same in all three: 0x148 bytes, +0x20 device name ("MainAudioOut"), +0x128 upsample buffer, +0x130 input count,
//   +0x134 input indices. render_once sets the ID by layout; when the first full command list has no command with that ID, its one 0x148-byte command with 1 to 6 inputs is the sink
//   (without this, Link's Awakening rendered every frame and played silence: the music and sound effects never reached the output, only the movies' own AudioOut did)
// SDK 6 (Fire Emblem: Three Houses, CommandListProcessor::Process at sdk+0xaaa00) lays out the command header differently: +0x04 size (s16), +0x06 command ID (s16), +0x10 enabled (u8),
//   where SDK 8–20 have +0x04 enabled (u8), +0x05 ID (u8), +0x06 size (s16); DeviceSink is ID 16 there (its case in Process is a no-op). Walked with the newer header, the first command's ID
//   was taken as its size, the second "command" had no magic and the game was silent. The first full command list decides the layout: the one whose walk finds the magic on every command
// SDK 21 (Rhythm Heaven Groove, CommandListProcessor::Process at sdk+0x24fd50) has no magic: +0x00 enabled (bit 0), +0x01 command ID (u8), +0x02 size (s16), +0x04 estimated time, +0x08 node ID,
//   and every command body sits 8 bytes earlier. DeviceSink is still ID 0x14 but 0x140 bytes (written at sdk+0x23a7b0): +0x18 device name, +0x120 upsample buffer, +0x128 input count, +0x12c input
//   indices. Walked as SDK 20, the first command's enabled / ID / size bytes read as a magic of 0x181901 and the game was silent. With no magic, that walk must stay inside the generated list
// SDK 4.4.0 (Mario Kart 8 Deluxe, GenerateDeviceSinkCommand at sdk+0x19e690) has the SDK 6 header, and its DeviceSink is ID 0xf and 0x130 bytes: +0x14 device name, +0x118 upsample buffer,
//   +0x120 input count, +0x124 input indices as bytes (s8). No 0x148-byte command, so the first full command list's one 0x130-byte command with 1 to 6 inputs is the sink (g_sink4 1)
// SDK 5.5 (BlazBlue Centralfiction, GenerateDeviceSinkCommand at sdk+0x233e60) has the SDK 6 header too; its DeviceSink is ID 0xf and 0x138 bytes: the SDK 4.4 fields, but the input
//   indices are s16 at +0x124 (g_sink4 2). Its first command lists hold only ClearMixBuffer commands (ID 0x14, 0x14 bytes), which walk in the SDK 6 and the SDK 8–20 header alike
//   (the ID at +6 read as the size is the size): the SDK 8–20 layout was taken from them and every later list was malformed at its third command, no sound. A list that more than
//   one layout walks decides nothing; the first that only one walks decides
static int g_sink_id = 0x13, g_hdr6, g_hdr21, g_sink4;
static int cmd_size(const uint8_t *q) { return g_hdr21 ? *(const int16_t *)(q + 2) : g_hdr6 ? *(const int16_t *)(q + 4) : *(const int16_t *)(q + 6); }
static int cmd_id(const uint8_t *q) { return g_hdr21 ? q[1] : g_hdr6 ? *(const int16_t *)(q + 6) : q[5]; }
static int cmd_on(const uint8_t *q) { return g_hdr21 ? q[0] & 1 : g_hdr6 ? q[0x10] : q[4]; }
static int cmd_ok(const uint8_t *q, const uint8_t *end) { int n = cmd_size(q); return g_hdr21 ? n >= 0x10 && q + n <= end : *(const uint32_t *)q == 0xcafebabeu && n > 0; }
static int sink_body(void) { return g_hdr21 ? -8 : 0; }   // where DeviceSink's fields sit relative to SDK 8–20
static int cmd_walks(const uint8_t *cl, uint32_t ncmd, const uint8_t *end) {
    const uint8_t *q = cl + CL_FIRST;
    for (uint32_t i = 0; i < ncmd; i++) { if (!cmd_ok(q, end)) return 0; q += cmd_size(q); }
    return 1;
}
// A renderer at 32 kHz (DRAGON QUEST VII Reimagined: 160 samples per 5 ms frame) has its DeviceSink upsampled to the output's 48 kHz by the SDK's upsampler, which AudioRenderSystem::
//   SetUpRenderResourceSet allocates only for the DSP (SDK 19: sdk+0x21eb6c, sample rate 0x7d00 and rendering device +0x48 == 0). With the host's CPU rendering there is no
//   UpsamplerManager, and the sink's command generation (GenerateSinkCommands, sdk+0x225a80) called Allocate on null and crashed in its mutex. The takeover below answers "no upsampler"
//   for a null manager (the generator then skips the upsample command, sdk+0x225b40), and the host upsamples the stereo downmix 3:2 itself: a windowed sinc (Blackman, 16 taps, cutoff 0.9 of
//   the input's Nyquist) in three phases, evaluated 8 input samples late so every tap is known, with the last 15 samples kept across frames
HLE_FORCE("_ZN2nn5audio6server16UpsamplerManager8AllocateEv", "upsampler for a DeviceSink below 48 kHz: none with CPU rendering (no manager), the host resamples its output",
          void *, h_up_Allocate, void *mgr) {
    static void *(*orig)(void *); if (!orig) orig = gsym("_ZN2nn5audio6server16UpsamplerManager8AllocateEv");
    return mgr ? orig(mgr) : NULL;
}
enum { RS_T = 16 };
static uint32_t up_3_2(const int32_t *in, uint32_t n, int32_t *out) {
    static float h[3][RS_T]; static int32_t buf[2 * (RS_T - 1 + FRAME_MAX)]; static uint32_t pos;   // pos: the next output's position in thirds of an input sample, from the frame start
    if (!h[0][RS_T / 2 - 1]) {
        for (int p = 0; p < 3; p++) {
            double sum = 0, w[RS_T];
            for (int k = 0; k < RS_T; k++) {
                double x = p / 3.0 + RS_T / 2 - 1 - k, fc = 0.9, s = x == 0 ? fc : sin(M_PI * fc * x) / (M_PI * x);
                double t = (x + RS_T / 2) / RS_T, win = 0.42 - 0.5 * cos(2 * M_PI * t) + 0.08 * cos(4 * M_PI * t);
                w[k] = s * win; sum += w[k];
            }
            for (int k = 0; k < RS_T; k++) h[p][k] = (float)(w[k] / sum);
        }
    }
    memcpy(buf + 2 * (RS_T - 1), in, (size_t)n * 8);   // the frame after the last RS_T - 1 samples of the one before (copied first: out may be in)
    uint32_t m = 0;
    for (; pos < 3 * n; pos += 2, m++) {
        const int32_t *x = buf + 2 * (pos / 3); const float *c = h[pos % 3]; float l = 0, r = 0;
        for (int k = 0; k < RS_T; k++) { l += c[k] * (float)x[2 * k]; r += c[k] * (float)x[2 * k + 1]; }
        out[2 * m] = (int32_t)lrintf(l); out[2 * m + 1] = (int32_t)lrintf(r);
    }
    pos -= 3 * n;
    memmove(buf, buf + 2 * n, (RS_T - 1) * 8);
    return m;
}
static int capture(const uint8_t *cl, size_t len, int16_t *dst) {
    uint32_t ncmd = *(const uint32_t *)(cl + 4), samples = *(const uint32_t *)(cl + CL_SAMPLES), rate = *(const uint32_t *)(cl + CL_RATE);
    const int32_t *mix = gptr(cl + 8); const uint8_t *cend = cl + len;
    static int logged, hist_logged, layout_done;
    if (!layout_done && ncmd) {   // the header layout, from the first command list that one layout alone walks (SDK 21's first lists have 4 commands or fewer, which the old layout would report as malformed)
        int w8 = cmd_walks(cl, ncmd, cend); g_hdr6 = 1; int w6 = cmd_walks(cl, ncmd, cend); g_hdr6 = 0; g_hdr21 = 1; int w21 = cmd_walks(cl, ncmd, cend); g_hdr21 = 0;
        if (w8 + w6 + w21 != 1) { if (!w8 && !w6 && !w21) layout_done = 1; }   // none walks: the SDK 8–20 layout as before; several: wait for a list that tells them apart
        else if ((layout_done = 1, w6)) { g_hdr6 = 1; g_sink_id = 0x10; LOG("audren: command headers in the SDK 6 layout (+4 size, +6 command ID, +0x10 enabled), DeviceSink is ID 0x10"); }
        else if (w21) { g_hdr21 = 1; LOG("audren: command headers in the SDK 21 layout (no magic: +0 enabled, +1 command ID, +2 size), DeviceSink 0x140 bytes"); }
    }
    if (!hist_logged && layout_done && ncmd > 4) {   // first full command list (once the layout is known): command ID histogram and the sink ID check
        hist_logged = 1;
        int hist[64] = {0}, idsz[64] = {0}, csz = -1, ncsz = 0, cand = -1, ncand = 0, cand4 = -1, ncand4 = 0, cand5 = -1, ncand5 = 0, sink_sz = SINK_SIZE + sink_body(); const uint8_t *q = cl + CL_FIRST; char line[512]; size_t o = 0;
        for (uint32_t i = 0; i < ncmd && cmd_ok(q, cend); i++) {
            int sz = cmd_size(q); hist[cmd_id(q) & 63]++; if (!idsz[cmd_id(q) & 63]) idsz[cmd_id(q) & 63] = sz;
            if (sz == sink_sz) { csz = cmd_id(q); ncsz++; }
            if (sz == sink_sz && *(const uint32_t *)(q + SINK_N + sink_body()) - 1 < 6) { cand = cmd_id(q); ncand++; }
            if (g_hdr6 && sz == 0x130 && *(const uint32_t *)(q + 0x120) - 1 < 6) { cand4 = cmd_id(q); ncand4++; }
            if (g_hdr6 && sz == 0x138 && *(const uint32_t *)(q + 0x120) - 1 < 6) { cand5 = cmd_id(q); ncand5++; }
            q += sz;
        }
        for (int k = 0; k < 64; k++) if (hist[k]) o += snprintf(line + o, sizeof line - o, " %d×%d (%#x)", k, hist[k], idsz[k]);
        LOG("audren: first-frame commands %u, by command ID (count, first one's size): %s", ncmd, line);
        // SDK 8 (Piczle Cross Adventure, 3 effects): DeviceSink is ID 0x10 and the list has another command with ID 0x13, which was read as the sink; its other fields were read as
        // the input count and indices, and the render thread read past the mix buffers and crashed (SIGSEGV in capture, 2026-12-09). A command of the expected ID that is not DeviceSink's size is not the sink: the one command of that size is
        if (hist[g_sink_id & 63] && idsz[g_sink_id & 63] != sink_sz && ncsz == 1) { LOG("audren: command ID %#x is %#x bytes, not DeviceSink's %#x; the only %#x-byte command is ID %#x, taking it as DeviceSink", g_sink_id, idsz[g_sink_id & 63], sink_sz, sink_sz, csz); g_sink_id = csz; }
        else if (!hist[g_sink_id & 63] && ncand == 1) { LOG("audren: no command with ID %#x in the command list; the only %#x-byte command is ID %#x, taking it as DeviceSink", g_sink_id, sink_sz, cand); g_sink_id = cand; }
        else if (!hist[g_sink_id & 63] && !ncand && ncand4 == 1) { LOG("audren: no command with ID %#x in the command list; the only 0x130-byte command is ID %#x, taking it as the SDK 4 DeviceSink", g_sink_id, cand4); g_sink_id = cand4; g_sink4 = 1; }
        else if (!hist[g_sink_id & 63] && !ncand && !ncand4 && ncand5 == 1) { LOG("audren: no command with ID %#x in the command list; the only 0x138-byte command is ID %#x, taking it as the SDK 5 DeviceSink", g_sink_id, cand5); g_sink_id = cand5; g_sink4 = 2; }
        else if (!hist[g_sink_id & 63]) LOG("[RED] audren: no DeviceSink (ID %#x) in the command list, %d commands of %#x bytes: the game will have no sound", g_sink_id, ncand, sink_sz);
    }
    const uint8_t *c = cl + CL_FIRST;
    for (uint32_t i = 0; i < ncmd; i++) {
        int size = cmd_size(c);
        if (!cmd_ok(c, cend)) { if (!logged++) LOG("[RED] audren: command %u in the command list is malformed (first word %#x size %d)", i, *(const uint32_t *)c, size); return 0; }
        if (cmd_id(c) == g_sink_id && cmd_on(c)) {
            const uint8_t *b = c + sink_body();
            uint32_t nin = *(const uint32_t *)(b + (g_sink4 ? 0x120 : SINK_N)); int16_t in[6];
            for (uint32_t j = 0; j < 6; j++) in[j] = g_sink4 == 1 ? ((const int8_t *)(b + 0x124))[j] : g_sink4 ? ((const int16_t *)(b + 0x124))[j] : ((const int16_t *)(b + SINK_IN))[j];
            const int32_t *up = gptr(b + (g_sink4 ? 0x118 : SINK_UP));
            if (!logged++) LOG("audren: DeviceSink inputs %u (%d %d …) rate %u samples per frame %u mix buffer %p upsample buffer %p%s", nin, nin ? in[0] : -1, nin > 1 ? in[1] : -1, rate, samples, (void *)mix, (void *)up,
                               rate == 32000 ? " (32 kHz: resampled to 48 kHz on the host)" : "");
            if (!nin || samples > (rate == 48000 ? FRAME_MAX : FRAME_MAX * 2 / 3 - 1)) return 0;
            for (uint32_t j = 0; j < nin && j < 6; j++) if (in[j] < 0 || (g_nmix && in[j] >= g_nmix)) {   // not a mix buffer: the command is not DeviceSink after all (a layout not known here); silence, not a read past the buffers
                static int bad; if (!bad++) LOG("[RED] audren: DeviceSink (ID %#x) input %u names mix buffer %d of %d: not the sink's layout, no sound", g_sink_id, j, in[j], g_nmix);
                return 0; }
            if (rate != 48000 && rate != 32000) { static int once; if (!once++) LOG("[RED] audren: renderer sample rate %u (the SDK takes 32000 or 48000): no sound", rate); return 0; }
            // Input buffers: the mix buffers the DeviceSink inputs name, at the renderer's rate (with CPU rendering the SDK makes no upsampler, below)
            const int32_t *ch[6]; uint32_t k = nin > 6 ? 6 : nin;
            for (uint32_t j = 0; j < k; j++) ch[j] = mix + (size_t)in[j] * samples;
            // Channel order front-left front-right center LFE back-left back-right; 6 → 2 with the system default downmix coefficients (front 1.0, center 0.707, LFE 0.251, back 0.707, Q15)
            enum { CF = 32768, CC = 23167, CL = 8224, CB = 23167 };
            static int32_t st[FRAME_MAX * 2];   // the stereo downmix before clamping (capture runs under g_render_mu)
            for (uint32_t s = 0; s < samples; s++) {
                int32_t l, r;
                if (k >= 6) { int64_t c = (int64_t)ch[2][s] * CC + (int64_t)ch[3][s] * CL;
                              l = (int32_t)(((int64_t)ch[0][s] * CF + c + (int64_t)ch[4][s] * CB) >> 15); r = (int32_t)(((int64_t)ch[1][s] * CF + c + (int64_t)ch[5][s] * CB) >> 15); }
                else { l = ch[0][s]; r = k > 1 ? ch[1][s] : l; }
                st[2 * s] = l; st[2 * s + 1] = r;
            }
            if (t_which == 2 && rate != 48000) return 0;   // the resampler keeps the first renderer's history: a second renderer below 48 kHz is rendered, not played
            uint32_t nout = rate == 48000 ? samples : up_3_2(st, samples, st);
            uint64_t loud = 0;
            for (uint32_t s = 0; s < 2 * nout; s++) {
                int32_t v = st[s]; v = v > 32767 ? 32767 : v < -32768 ? -32768 : v;
                dst[s] = (int16_t)v; loud |= (uint64_t)v;
            }
            atomic_fetch_add(&g_frames, 1); if (loud) atomic_fetch_add(&g_nonsilent, 1);
            uint64_t f = atomic_load(&g_frames); if (f == 200 || f % 12000 == 0) LOG("audren: rendered %llu frames, %llu of them not silent", (unsigned long long)f, (unsigned long long)atomic_load(&g_nonsilent));
            return (int)nout;
        }
        c += size;
    }
    return 0;
}
// The host's own part of a render on the thread's big host stack (hle_bigstack.c; no switch on a host thread): a catch-up frame renders on the game's sound thread, which only expects the update's
// copying and can have a small stack. Muv-Luv Remastered's (fz::sound::PcmChannel) ran past its bottom in the LOG of render_once: SIGSEGV in fprintf after 31 s, only when that line was due
uint64_t dm_bigstack_call(uint64_t (*fn)(void *), void *arg);
typedef struct { const uint8_t *cl; size_t n; int16_t *dst; } capture_arg;
static uint64_t capture_fn(void *p) { capture_arg *a = p; return (uint64_t)(int64_t)capture(a->cl, a->n, a->dst); }
static int capture_big(const uint8_t *cl, size_t n, int16_t *dst) { capture_arg a = {cl, n, dst}; return (int)(int64_t)dm_bigstack_call(capture_fn, &a); }
typedef struct { const char *fmt; va_list ap; } log_arg;
static uint64_t log_fn(void *p) { log_arg *a = p; char t[512]; vsnprintf(t, sizeof t, a->fmt, a->ap); LOG("%s", t); return 0; }
__attribute__((format(printf, 1, 2))) static void LOG_BIG(const char *fmt, ...) { log_arg a; a.fmt = fmt; va_start(a.ap, fmt); dm_bigstack_call(log_fn, &a); va_end(a.ap); }

// Render one frame (generate commands + CPU processing); dst = output (stereo int16, *nout samples). The two callers (render thread, catch-up) are serialized by a host lock: they share one command buffer
static pthread_mutex_t g_render_mu = PTHREAD_MUTEX_INITIALIZER;
static _Atomic uint64_t g_updates, g_renders, g_catchups;
// SDK 20's AudioRenderSystem (The Legend of Zelda: Breath of the Wild 1.9.0) has another layout: the member functions for mode / device / command buffer are inlined (sdk+0x22a70c ExecuteAudioRendererRendering:
//   +0x48 rendering device and +0x4c execution mode, both must be 1; +0xf8 / +0x100 command buffer start / length), GenerateCommand takes a Span<std::byte> and returns a Span (x0 start, x1 length: the generated command list),
//   and the mutex UpdateImpl holds is at +0x2d0 (+0x1f0 in SDK 16). The layout is recognized by the presence of the Span version of GenerateCommand
typedef struct { uint8_t *p; size_t n; } span_t;
// The update lock before SDK 19 is the one AudioRenderSystem::Update takes at its start, read off the SDK's own code: nn::os::LockMutex(MutexType*) at +0x1f8 in SDK 3.5.1 (OCTOPATH TRAVELER), +0x1d0 in SDK 4.4.0 (Mario Kart 8 Deluxe)
//   and at +0x1d8 in SDK 6.4–8.2, SdkMutexType::Lock at +0x1d8 in SDK 10.4–11.4, +0x1f0 in 13.3–16.2, +0x1f8 in 17.5 (the sdk builds of 24 games on hand; 19 and 20 inline it).
//   The SDK 16 layout (SdkMutexType at +0x1f0) taken for all of them wrote a lock word into another field and excluded nothing. The prologue copies `this`, adds the offset into a register
//   and moves it to x0 before the first bl, a PLT stub whose GOT slot the loader bound to one of the two functions; anything else keeps the SDK 16 layout
static void *plt_target(const uint32_t *pc) {   // adrp x16, page; ldr x17, [x16, #off]; …; br x17 → the function the GOT slot holds; else the address itself
    uint32_t a = pc[0], l = pc[1];
    if ((a & 0x9f00001fu) != 0x90000010u || (l & 0xffc003ffu) != 0xf9400211u) return (void *)pc;
    int64_t imm = (int64_t)((uint64_t)((((a >> 5) & 0x7ffff) << 2) | ((a >> 29) & 3)) << 43) >> 31;   // immhi:immlo, sign-extended, × 4 KB
    uint64_t page = ((uint64_t)pc & ~0xfffull) + (uint64_t)imm;
    return *(void **)(page + ((l >> 10) & 0xfff) * 8);
}
static int update_lock(size_t *off, int *os_mutex) {
    if (g_is_arm32) { *off = 0x124; *os_mutex = 1; return 1; }   // SDK 6.5.0: LockMutex(this + 0x124) (sdk+0x1808b8)
    const uint32_t *f = guest_sym("_ZN2nn5audio6server17AudioRenderSystem6UpdateEPvmS3_mPKvm");
    void *lock_mutex = guest_sym("_ZN2nn2os9LockMutexEPNS0_9MutexTypeE"), *sdk_lock = guest_sym("_ZN2nn2os12SdkMutexType4LockEv");
    if (!f) return 0;
    uint32_t self = 1u << 0; int64_t add[32]; for (int r = 0; r < 32; r++) add[r] = -1;
    int64_t x0 = -1;
    for (int i = 0; i < 24; i++) {
        uint32_t w = f[i]; int rd = w & 31, rn = (w >> 5) & 31, rm = (w >> 16) & 31;
        if ((w & 0xffe0ffe0u) == 0xaa0003e0u) {   // mov xd, xm
            if (self >> rm & 1) self |= 1u << rd;
            if (rd == 0) x0 = add[rm];
            else add[rd] = add[rm];
        } else if ((w & 0xffc00000u) == 0x91000000u && rn != 31 && (self >> rn & 1)) {   // add xd, x<this>, #imm12
            add[rd] = (w >> 10) & 0xfff; if (rd == 0) x0 = add[rd];
        } else if ((w & 0xfc000000u) == 0x94000000u) {   // the first bl
            void *t = plt_target(f + i + (int32_t)(w << 6) / 64);
            if (x0 < 0 || !t || (t != lock_mutex && t != sdk_lock)) return 0;
            *off = (size_t)x0; *os_mutex = t == lock_mutex; return 1;
        }
    }
    return 0;
}
static Result render_once(uint8_t *sys, int16_t *dst, int *nout) {
    static int (*mode)(void *), (*device)(void *); static uint8_t *(*cbuf)(void *); static size_t (*cbsz)(void *), (*gen)(void *, void *, size_t);
    static span_t (*gen20)(void *, void *, size_t); static size_t mu_off;
    static void (*tmax)(void *, uint32_t), (*setup)(void *, const void *, size_t), (*process)(void *), (*lock)(void *), (*unlock)(void *);
    if (!process) {
        gen20 = guest_sym("_ZN2nn5audio6server17AudioRenderSystem15GenerateCommandENS_4SpanISt4byteEE");
        if (!gen20) {
            mode = gsym("_ZNK2nn5audio6server17AudioRenderSystem16GetExecutionModeEv"); device = gsym("_ZNK2nn5audio6server17AudioRenderSystem18GetRenderingDeviceEv");
            cbuf = gsym("_ZNK2nn5audio6server17AudioRenderSystem26GetCommandBufferWorkBufferEv"); cbsz = gsym("_ZNK2nn5audio6server17AudioRenderSystem30GetCommandBufferWorkBufferSizeEv");
            gen = gsym("_ZN2nn5audio6server17AudioRenderSystem15GenerateCommandEPvm");
        }
        mu_off = gen20 ? 0x2d0 : 0x1f0; g_sink_id = gen20 ? 0x14 : 0x13;
        int os_mutex = 0;
        // SdkMutexType is looked up only when the SDK uses it: SDK 3.5.1 has none (OCTOPATH TRAVELER: LockMutex at +0x1f8)
        if (!gen20 && update_lock(&mu_off, &os_mutex) && os_mutex) { lock = gsym("_ZN2nn2os9LockMutexEPNS0_9MutexTypeE"); unlock = gsym("_ZN2nn2os11UnlockMutexEPNS0_9MutexTypeE"); }
        else { lock = gsym("_ZN2nn2os12SdkMutexType4LockEv"); unlock = gsym("_ZN2nn2os12SdkMutexType6UnlockEv"); }
        LOG_BIG("audren: AudioRenderSystem in the SDK %s layout (update lock %s at +%#zx)", gen20 ? "20" : "16", os_mutex ? "nn::os::MutexType" : "SdkMutexType", mu_off);
        tmax = gsym("_ZN2nn5audio3dsp20CommandListProcessor17SetProcessTimeMaxEj"); setup = gsym("_ZN2nn5audio3dsp20CommandListProcessor5SetupEPKvm");
        process = gsym("_ZN2nn5audio3dsp20CommandListProcessor7ProcessEv");
    }
    int md = gen20 ? *(int32_t *)(sys + 0x4c) : mode(sys), dv = gen20 ? *(int32_t *)(sys + 0x48) : device(sys);
    if (md != 1 || dv != 1) return 0x40299;   // same as the original: manual rendering needs CPU + manual mode
    pthread_mutex_lock(&g_render_mu);
    uint64_t t0 = now_ns();
    // Command generation must exclude the game thread's RequestUpdate (AudioRenderSystem::Update, which holds the mutex at mu_off): the original system thread (SendCommandToDsp) generates under the same lock. Processing (the CPU DSP) stays outside the lock, as in the original.
    uint8_t *cl; size_t n;
    lock(sys + mu_off);
    if (gen20) { span_t sp = gen20(sys, *(uint8_t **)(sys + 0xf8), *(size_t *)(sys + 0x100)); cl = sp.p; n = sp.n; }
    else { cl = cbuf(sys); n = gen(sys, cl, cbsz(sys)); }
    unlock(sys + mu_off);
    atomic_fetch_add(&g_renders, 1);
    static uint32_t proc32; if (g_is_arm32 && !proc32) proc32 = arm32_alloc_aux(0x80, 16);   // (under g_render_mu)
    uint64_t proc64[16] __attribute__((aligned(16))); void *proc = g_is_arm32 ? arm32_ptr(proc32) : (void *)proc64; memset(proc, 0, 0x80);   // CommandListProcessor (0x58 bytes; 0x60 in SDK 21, whose Process reads +0x58)
    tmax(proc, 0xffffffffu); setup(proc, cl, n); process(proc);
    if (dst) *nout = capture_big(cl, n, dst);
    // render time per frame (budget: 5 ms per frame): mean / max every 2000 frames
    static uint64_t sum, mx, cnt; uint64_t d = now_ns() - t0; sum += d; if (d > mx) mx = d;
    if (++cnt == 2000) { LOG_BIG("audren: render time mean %.2f ms / max %.2f ms (5 ms budget per frame, last 2000 frames); catch-up renders so far %llu", sum / 2000 / 1e6, mx / 1e6, (unsigned long long)atomic_load(&g_catchups)); sum = mx = cnt = 0; }
    pthread_mutex_unlock(&g_render_mu);
    return RES_OK;
}
// The render thread's exec of the second renderer (DM_AUDREN_SECOND) renders into its own frame; its first renderer's exec records that renderer's AudioRenderSystem
static Result h_ars_ExecAny(uint8_t *sys) {
    if (t_which == 2) return render_once(sys, g2_frame, &g2_frame_n);
    if (t_which == 1 && !g_sys_main) g_sys_main = sys;
    return render_once(sys, g_frame, &g_frame_n);
}
HLE_FORCE("_ZN2nn5audio6server24AudioRendererManagerImpl17AudioRendererImpl29ExecuteAudioRendererRenderingEv", "render one frame manually: SDK generates commands + CPU processing, the host takes the DeviceSink output",
          Result, h_ar_ImplExec, uint8_t *impl) { return h_ars_ExecAny(impl + IMPL_SYS); }   // the AudioRenderSystem sits at +0x60 inside AudioRendererImpl
// SDK 20 (The Legend of Zelda: Breath of the Wild 1.9.0): the public ExecuteAudioRendererRendering (sdk+0x221e90) calls the AudioRendererImpl version through the vtable (sdk+0x22ca88, just x0 += 0x60 and a jump through the PLT to here),
// so the takeover above is never reached. The original generates commands here without the update lock; with the render thread on the original and the game thread's RequestUpdate rendering catch-up frames ("nothing rendered since the last update"),
// both sides wrote the same command buffer at once and CommandListProcessor::Process sometimes read a half-written command list and crashed (once at 60 s and once at 134 s in the shrine). Taken over here, so rendering goes through the host's locked render as well
HLE_FORCE("_ZN2nn5audio6server17AudioRenderSystem29ExecuteAudioRendererRenderingEv", "render one frame manually (SDK 20, reached through the PLT): same as above, through the host's locked rendering",
          Result, h_ars_Exec, uint8_t *sys) { return h_ars_ExecAny(sys); }

// At least one rendered frame between two RequestUpdates. An effect's "needs initialization" is set only by the update in which the game flags it as new (e.g. LightLimiterInfo::Update: isNew → parameter status 0);
// the next update overwrites it with the game's value; if no commands were generated in between, the DSP never receives the initialization and ApplyLightLimiterEffect later reads a null pointer. The real renderer produces a frame every 5 ms on its own
// and the game waits on the renderer event, so normally it is one update per frame; but at start-up the game updates twice in a row (0.04 ms apart), and with real audio output the sound card opens slowly and the first frame comes late, leaving no frame in between.
// Here, when nothing has been rendered since the last update, one catch-up frame is rendered on the current thread first; its output is queued and played by the render thread in place of its next render.
// Catch-up frames keep real time: when the queue is full the update waits for the render thread to play one (at most 50 ms). Square Enix's sound driver (DRAGON QUEST XI S,
// SQEX::Sd::Driver::Core::CoreAudioOut, main+0x442c5c0) refills its voices in a loop: append a wave buffer, RequestUpdate, take the next released buffer, and it waits on the renderer
// event only when none is released. Every update there renders a catch-up frame, which releases the buffer just appended, so the loop never waits: discarding catch-up output when the
// queue was full ran it at 11,000 updates a second on one core, the game's sound about 50 times faster than the output. Waiting keeps the queue full instead: the render thread then
// only plays queued frames, and the driver's own updates render every frame. A queued frame does not signal the renderer event: the SDK signals it in each render, and a game woken by a
// queued frame updated with nothing rendered since, which rendered the next catch-up frame, and so on (Big Brain Academy: Brain vs. Brain, one catch-up per update instead of 37 a run)
// This hook and render_once stay on the caller's stack: they run the SDK's own code (Update, GenerateCommand, Process), and what stops a guest thread (hle_thread.c on_pause_sig) reports its sp
// to the game's garbage collector, which scans the stack from there. Only the host's part goes to the big stack (capture_big, LOG_BIG)
HLE_FORCE("_ZN2nn5audio6server17AudioRenderSystem6UpdateEPvmS3_mPKvm", "renderer update: if nothing was rendered since the last update, render a catch-up frame first (so effects get initialized), then hand over to the SDK",
          Result, h_ars_Update, uint8_t *sys, void *o, size_t on, void *p, size_t pn, const void *in, size_t inn) {
    static Result (*orig)(void *, void *, size_t, void *, size_t, const void *, size_t); if (!orig) orig = gsym("_ZN2nn5audio6server17AudioRenderSystem6UpdateEPvmS3_mPKvm");
    if (g_second > 0 && g_sys_main && sys != g_sys_main) return orig(sys, o, on, p, pn, in, inn);   // the second renderer (DM_AUDREN_SECOND): the render thread renders it every frame
    static uint64_t last_r = ~0ull;
    static _Atomic uint64_t last_u_ns; static _Atomic int ntr;
    const char *tre = getenv("DM_AUDREN_TRACE"); int tr = tre != NULL;   // (live: a DM_CTL env line)
    uint64_t un = now_ns(), gap = un - atomic_exchange(&last_u_ns, un);
    uint64_t u = atomic_fetch_add(&g_updates, 1) + 1, r = atomic_load(&g_renders);
    // DM_AUDREN_CATCHUP_FRAMES=n (profile): catch-up frames only while fewer than n frames have been rendered (the start-up case above), none after. Fire Emblem: Three Houses
    // (KTGL) updates twice per renderer event, 0.05-0.4 ms apart, so every second update rendered a catch-up frame (55 a second): its voices stream from looping buffers
    // that the game refills once per renderer event, which a catch-up frame does not signal, so the extra frames ran the play position past the refill and replayed the
    // buffer's previous 20 ms: 45% of the output blocks were copies of the block 4 frames earlier, heard as a buzz or stutter in music and voices
    static long long cu_max = -2; if (cu_max == -2) { const char *e = getenv("DM_AUDREN_CATCHUP_FRAMES"); cu_max = e && *e ? atoll(e) : -1; if (cu_max >= 0) LOG_BIG("audren: catch-up frames only in the first %lld rendered frames (DM_AUDREN_CATCHUP_FRAMES)", cu_max); }
    if (last_r != ~0ull && r == last_r && (cu_max < 0 || r < (uint64_t)cu_max)) {
        uint64_t c = atomic_fetch_add(&g_catchups, 1) + 1;
        if (c <= 3) LOG_BIG("audren: no frame rendered before update %llu, rendering a catch-up frame first (%llu so far)", (unsigned long long)u, (unsigned long long)c);
        // DM_AUDREN_TRACE: the next 300 catch-ups with the calling thread, the time since the previous update and the frames queued ahead: a late sound thread that then updates
        // twice in a burst (gap above 5 ms, then under 1 ms) is a scheduling problem; updates evenly about 6-7 ms apart are the game's own pace
        if (tr && atomic_fetch_add(&ntr, 1) < 300) LOG_BIG("audren: catch-up at update %llu on thread %#lx, %.2f ms after the previous update, %u frames queued", (unsigned long long)u,
            (unsigned long)pthread_self(), gap / 1e6, atomic_load(&g_cq_tail) - atomic_load(&g_cq_head));
        uint32_t t = atomic_load(&g_cq_tail);
        if (t - atomic_load(&g_cq_head) >= CQ) {   // queue full: wait for the render thread to play one (every 5 ms), so catch-up frames keep real time; at most 50 ms (an output that stopped)
            struct timespec dl; clock_gettime(CLOCK_REALTIME, &dl); dl.tv_nsec += 50000000; if (dl.tv_nsec >= 1000000000) { dl.tv_sec++; dl.tv_nsec -= 1000000000; }
            pthread_mutex_lock(&g_cq_mu);
            while (atomic_load(&g_open) && t - atomic_load(&g_cq_head) >= CQ && !pthread_cond_timedwait(&g_cq_cv, &g_cq_mu, &dl)) {}
            pthread_mutex_unlock(&g_cq_mu);
        }
        pthread_mutex_lock(&g_order_mu);   // render and queue as one step against the render thread's choice (render_main); a frame the render thread finished meanwhile counts
        if (atomic_load(&g_renders) == last_r) {
            if (t - atomic_load(&g_cq_head) < CQ) { render_once(sys, g_cq[t % CQ], &g_cq_n[t % CQ]); atomic_store(&g_cq_tail, t + 1); }
            else render_once(sys, NULL, NULL);   // still full (the output stopped): render anyway, output discarded
        }
        pthread_mutex_unlock(&g_order_mu);
    }
    if (tr && u < 200) LOG_BIG("audren update #%llu t=%.3f ms, %llu frames rendered since the last update", (unsigned long long)u, now_ns() / 1e6, (unsigned long long)(atomic_load(&g_renders) - (last_r == ~0ull ? 0 : last_r)));
    Result res = orig(sys, o, on, p, pn, in, inn);
    last_r = atomic_load(&g_renders);
    return res;
}

// Output device: one built-in speaker, stereo (the audio device service still goes through IPC; the host answers directly)
enum { DEVNAME = 0x100 };
static void out_devname(char *out) { memset(out, 0, DEVNAME); strlcpy(out, "AudioBuiltInSpeakerOutput", DEVNAME); }
HLE_FORCE("_ZN2nn5audio25ListAudioOutputDeviceNameEPNS0_15AudioDeviceNameEi", "output device list: 1 built-in speaker", int, h_ad_List, char *names, int n) { if (n <= 0 || !names) return 0; out_devname(names); return 1; }
HLE_FORCE("_ZN2nn5audio30GetActiveAudioOutputDeviceNameEPNS0_15AudioDeviceNameE", "active output device: built-in speaker", void, h_ad_Active, char *name) { out_devname(name); }
// The SDK 12 names (Engage): the same service, the same answers
HLE_FORCE("_ZN2nn5audio19ListAudioDeviceNameEPNS0_15AudioDeviceNameEi", "output device list (SDK 12 name): 1 built-in speaker", int, h_ad_List12, char *names, int n) { return h_ad_List(names, n); }
HLE_FORCE("_ZN2nn5audio24GetActiveAudioDeviceNameEPNS0_15AudioDeviceNameE", "active output device (SDK 12 name): built-in speaker", void, h_ad_Active12, char *name) { out_devname(name); }
HLE_FORCE("_ZN2nn5audio41GetActiveAudioDeviceChannelCountForOutputEv", "output channel count: 2", int, h_ad_Channels, void) { return 2; }
// Device volume: kept and read back (DRAGON QUEST VII Reimagined reads it at boot, main+0xee8edc), not applied: the host's output has the system's own volume
static _Atomic float g_dev_vol = 1.0f;
HLE_FORCE("_ZN2nn5audio26SetAudioDeviceOutputVolumeEPKNS0_15AudioDeviceNameEf", "device volume; kept for the getter, not applied by the host", void, h_ad_SetVol, const char *name, float v) {
    static int n; if (atomic_exchange(&g_dev_vol, v) != v && n < 16) { n++; LOG("audren: the game sets the device volume of %s to %.3f (not applied)", name ? name : "?", v); } }
HLE_FORCE("_ZN2nn5audio26GetAudioDeviceOutputVolumeEPKNS0_15AudioDeviceNameE", "device volume: what the game last set (1.0 at start)", float, h_ad_GetVol, const char *name) { (void)name; return atomic_load(&g_dev_vol); }
HLE_FORCE("_ZN2nn5audio39AcquireAudioDeviceNotificationForOutputEPNS_2os11SystemEventE", "output device change notification: bound, never signaled", void, h_ad_Notify, void *ev) { hle_bind_system_event(ev, 0); }
// SDK 7 names of the two above (Super Mario Odyssey): the device-switch event and the active channel count
HLE_FORCE("_ZN2nn5audio36AcquireAudioDeviceSwitchNotificationEPNS_2os11SystemEventE", "output device switch notification (SDK 7 name): bound, never signaled", void, h_ad_Notify7, void *ev) { hle_bind_system_event(ev, 0); }
HLE_FORCE("_ZN2nn5audio21GetActiveChannelCountEv", "output channel count (SDK 7 name): 2", int, h_ad_Channels7, void) { return 2; }
