// Engine frame limits kept in game memory (FPSLocker's evaluate_write entries): some engines cap their own frame rate with a value the host can raise. The target is the profile's
// fps_target (DM_FPS_TARGET overrides; 0 = leave the game's own limit), the same key that drives Tears of the Kingdom's frame step (loader.c install_fps_state). Called on every present
// (hle_nvn.c); the game sets the values after boot and may set them again, so each is written whenever it differs. Fixed addresses: each row runs only on the main build it was found in (AGENTS.md).
// A port can also bring rows of its own from a FPSLocker config of its main build (DM_FPS_LOCKS, "Imported rows" below).
// The rows of a profile are its fps_locks.tsv (dm/games/game.py writes them into game_profile.h as DM_GAME_FPS_LOCKS); the notes on each row are there too
#include "hle.h"
#include "dm_pacing.h"   // the frame-pacing policy
#include <mach/mach.h>
#include <sys/mman.h>

// What a field holds: the frame rate as a float or int32, vsyncs per frame (60 / frame rate) as an int32, or the frame time in milliseconds or seconds as a float. Copies: consecutive copies of the value
// (Unreal keeps one for the game thread, one for the render thread). A row with no pointer (ptr_off 0) has its field at main + field: a constant in main's read-only data, which the loader
// leaves writable (the image's data block on iOS too, loader.c map_image).
// At 60 a frame time gets MS_MARGIN less than the vsync: such a limiter counts from the frame's start, and the work after it (the GPU fence wait, the next frame's start) adds to the
// period, so frames at exactly 16.667 ms came 0.11 ms late each on the Mac (59.6 fps, every 150th frame shown two vsyncs). Slightly shorter, the host's present pacing sets the pace
// (the acquire waits): Luigi's Mansion 3's display interval p99 18.69 → 16.67 ms, 60.0 fps. Not at 30: with present_interval display the presents follow every vsync and hold no
// frame for two, so a shorter time showed some frames for one (30.4 fps); 30 writes the game's own 33.333 ms
// UNITY_STEP is no frame limit but Unity 2019's clock (field: Time.fixedDeltaTime in the TimeManager), at every target, the game's own included: see unity_step
enum { FPS_F32, VSYNCS_I32, MS_F32, SEC_F32, FPS_I32, UNITY_STEP };
#define MS_MARGIN 0.5f
static float ms_want(int fps) { return 1000.0f / (float)fps - (fps == 60 ? MS_MARGIN : 0); }
static const struct { const char *build, *what; uint64_t ptr_off; uint32_t field; uint8_t kind, copies; uint32_t ptr2; uint8_t inst; } k_locks[] = {   // ptr2: a second pointer at that object + ptr2 (an IL2CPP class's static fields), 0 = none; inst 1 (an optional last column): the first field there is a pointer to the object that holds the value (a singleton's instance: PowerWash Simulator's FrameRateLimiter)
#ifdef DM_GAME_FPS_LOCKS
    DM_GAME_FPS_LOCKS   // the profile's fps_locks.tsv (dm/games/game.py)
#else
    { NULL }
#endif
};
#ifdef DM_GAME_FPS_LOCKS
#define NLOCKS DM_GAME_FPS_LOCKS_N
#else
#define NLOCKS 0
#endif

static int rd(uint64_t a, void *out, size_t n) { vm_size_t got = 0; return a >= 0x1000 && vm_read_overwrite(mach_task_self(), (vm_address_t)a, n, (vm_address_t)out, &got) == KERN_SUCCESS && got == n; }
// the same, for the debug reads (peek, memdump): pages mapped but not readable that way, a GPU memory pool shared with the device (Android's zero-copy pools are
// dma-buf mappings, which process_vm_readv refuses: Pokémon Legends: Z-A's culling counters), are copied directly once msync says they are mapped
static int rd_dbg(uint64_t a, void *out, size_t n) {
    if (rd(a, out, n)) return 1;
    uint64_t pg = a & ~0xfffull; if (a < 0x1000 || msync((void *)(uintptr_t)pg, (a + n - pg + 0xfff) & ~0xfffull, MS_ASYNC)) return 0;
    memcpy(out, (const void *)(uintptr_t)a, n); return 1;
}

// Imported rows (DM_FPS_LOCKS: fpslock.tsv in an Android port's data pack, written by porter/fpslocker.py): the memory writes of the community's FPSLocker config of this main
// build (masagrator's FPSLocker-Warehouse, its ALL_FPS entries), whose expressions the porter evaluated for 30 and 60. A row: the value type, main offsets (all but the last name
// a pointer), the values at 30 and at 60 (consecutive copies), and a compare that must hold for the write (type, offsets, operator, value; "-" = always). As FPSLocker does, every
// row is written on every present whatever the field holds (when it differs: no plausibility window, the configs are made for that); a pointer that is 0 or unreadable skips the
// row this time. The rows above win for their builds
enum { T_I8, T_I16, T_I32, T_I64, T_U8, T_U16, T_U32, T_U64, T_F32, T_F64, T_N };
static const char *const k_tname[T_N] = {"int8", "int16", "int32", "int64", "uint8", "uint16", "uint32", "uint64", "float", "double"};
static const uint8_t k_tsize[T_N] = {1, 2, 4, 8, 1, 2, 4, 8, 4, 8};
enum { IMP_MAX = 64, IMP_CHAIN = 8, IMP_COPIES = 16 };
typedef struct { int n; int64_t off[IMP_CHAIN]; } imp_chain;
static struct { char what[32]; uint8_t type, ncopy, ctype, cop; imp_chain a, c; uint64_t v[2][IMP_COPIES], cv; } g_imp[IMP_MAX];   // v[0]: at 30 fps, v[1]: at 60; cop 0 = no compare
static int g_nimp;
static int imp_type(const char *s) { for (int t = 0; t < T_N; t++) if (!strcmp(s, k_tname[t])) return t; return -1; }
static int imp_chain_parse(char *s, imp_chain *c) {   // "0x7a642d8" or "0x1ba1a90,0x80,-0x4"
    c->n = 0;
    for (char *tok; c->n < IMP_CHAIN && (tok = strsep(&s, ",")); ) { char *end; c->off[c->n++] = strtoll(tok, &end, 0); if (end == tok || *end) return 0; }
    return c->n > 0 && !s;
}
static int imp_value(const char *s, int t, uint64_t *bits) {   // one number of type t as its bits, zero-extended
    char *end; *bits = 0;
    if (t == T_F32) { float f = strtof(s, &end); memcpy(bits, &f, 4); }
    else if (t == T_F64) { double d = strtod(s, &end); memcpy(bits, &d, 8); }
    else { uint64_t v = t >= T_U8 ? strtoull(s, &end, 0) : (uint64_t)strtoll(s, &end, 0); *bits = k_tsize[t] == 8 ? v : v & ((1ull << 8 * k_tsize[t]) - 1); }
    return end != s && !*end;
}
static int imp_values(char *s, int t, uint64_t *out) {   // "1,1": the copies; their count, 0 when malformed
    int n = 0;
    for (char *tok; (tok = strsep(&s, ",")); ) { if (n == IMP_COPIES || !imp_value(tok, t, &out[n])) return 0; n++; }
    return n;
}
static void imp_load(const char *build) {
    const char *path = getenv("DM_FPS_LOCKS"); if (!path || !*path) return;
    FILE *f = fopen(path, "r"); if (!f) { LOG("[RED] DM_FPS_LOCKS=%s: cannot open it; the game keeps its frame limit", path); return; }
    char line[1024]; int ln = 0, ok = 0;
    while (fgets(line, sizeof line, f)) {
        ln++; line[strcspn(line, "\r\n")] = 0;
        if (!line[0] || line[0] == '#') continue;
        if (!strncmp(line, "build\t", 6)) { if (!(ok = !strcmp(line + 6, build))) { LOG("[RED] %s: rows for main build %s, the game's is %s; not used", path, line + 6, build); break; } continue; }
        if (!ok) { LOG("[RED] %s:%d: a row before the build line; not used", path, ln); break; }
        if (g_nimp == IMP_MAX) { LOG("[RED] %s: more than %d rows; the rest left out", path, IMP_MAX); break; }
        char *s = line, *fld[6]; int nf = 0;
        while (nf < 6 && (fld[nf] = strsep(&s, "\t"))) nf++;
        typeof(g_imp[0]) *r = &g_imp[g_nimp]; memset(r, 0, sizeof *r);
        int t = nf == 6 && !s ? imp_type(fld[1]) : -1, n30 = 0, n60 = 0;
        if (t >= 0) { r->type = (uint8_t)t; n30 = imp_values(fld[3], t, r->v[0]); n60 = imp_values(fld[4], t, r->v[1]); }
        int good = t >= 0 && imp_chain_parse(fld[2], &r->a) && n30 && n30 == n60;
        if (good && strcmp(fld[5], "-")) {   // "<type> <offsets> <operator> <value>"
            static const char *const ops[] = {"<", "<=", ">", ">=", "==", "!="}; char *c = fld[5], *ct = strsep(&c, " "), *co = strsep(&c, " "), *op = strsep(&c, " "), *cv = c;
            int ctp = ct ? imp_type(ct) : -1; good = ctp >= 0 && co && op && cv && imp_chain_parse(co, &r->c) && imp_value(cv, ctp, &r->cv);
            if (good) { r->ctype = (uint8_t)ctp; for (int k = 0; k < 6; k++) if (!strcmp(op, ops[k])) r->cop = (uint8_t)(k + 1); good = r->cop != 0; }
        }
        if (!good) { LOG("[RED] %s:%d: not a row of type, offsets, values at 30 and 60, compare; left out", path, ln); continue; }
        r->ncopy = (uint8_t)n30; snprintf(r->what, sizeof r->what, "%s", fld[0]); g_nimp++;
    }
    fclose(f);
    if (g_nimp) LOG("main: %d frame limit write(s) from %s (FPSLocker-Warehouse config)", g_nimp, path);
}
static uint64_t imp_addr(uint8_t *base, const imp_chain *c) {   // main + off[0], then through each pointer; 0 = a pointer not there yet
    uint64_t a = (uint64_t)(uintptr_t)base + (uint64_t)c->off[0];
    for (int k = 1; k < c->n; k++) { uint64_t p; if (!rd(a, &p, sizeof p) || !p) return 0; a = p + (uint64_t)c->off[k]; }
    return a;
}
static int imp_holds(uint8_t *base, int i) {
    typeof(g_imp[0]) *r = &g_imp[i]; if (!r->cop) return 1;
    uint64_t a = imp_addr(base, &r->c), bits = 0; int t = r->ctype;
    if (!a || !rd(a, &bits, k_tsize[t])) return 0;
    int cmp;   // the field against the value, by the type's order
    if (t == T_F32 || t == T_F64) { double x, y; if (t == T_F32) { float fx, fy; memcpy(&fx, &bits, 4); memcpy(&fy, &r->cv, 4); x = fx; y = fy; } else { memcpy(&x, &bits, 8); memcpy(&y, &r->cv, 8); } cmp = x < y ? -1 : x > y; }
    else if (t >= T_U8) cmp = bits < r->cv ? -1 : bits > r->cv;
    else { int sh = 64 - 8 * k_tsize[t]; int64_t x = (int64_t)(bits << sh) >> sh, y = (int64_t)(r->cv << sh) >> sh; cmp = x < y ? -1 : x > y; }
    switch (r->cop) { case 1: return cmp < 0; case 2: return cmp <= 0; case 3: return cmp > 0; case 4: return cmp >= 0; case 5: return cmp == 0; default: return cmp != 0; }
}
static void imp_tick(uint8_t *base, int target) {
    static int nlog[IMP_MAX];
    for (int i = 0; i < g_nimp; i++) {
        typeof(g_imp[0]) *r = &g_imp[i]; int sz = k_tsize[r->type];
        if (!imp_holds(base, i)) continue;
        uint64_t a = imp_addr(base, &r->a); if (!a) continue;
        for (int c = 0; c < r->ncopy; c++) {
            uint64_t cur = 0, want = r->v[target == 60][c]; uint8_t *p = (uint8_t *)(uintptr_t)(a + (uint64_t)c * (uint64_t)sz);
            if (!rd((uint64_t)(uintptr_t)p, &cur, (size_t)sz)) break;
            if (cur == want) continue;
            dm_guest_write_prepare(p, (size_t)sz); memcpy(p, &want, (size_t)sz);
            if (nlog[i] < 8) { nlog[i]++; LOG("main: %s (%s at %#llx%s) %#llx → %#llx (%d fps)", r->what, k_tname[r->type], (unsigned long long)(a - (uint64_t)(uintptr_t)base),
                                              r->a.n > 1 ? " through pointers" : "", (unsigned long long)cur, (unsigned long long)want, target); }
        }
    }
}

// Unity's frame time in whole vsyncs, each with one physics step. Unity takes a frame's deltaTime from the system counter, a few ms more or less from frame to frame on a phone, and runs
// as many fixed steps as fit: a frame then gets 1, 2 or 3 steps of 1/60 s at a steady 30 fps. Shadowverse: Champion's Battle moves its follow camera in FixedUpdate, so the view shook
// while a character walked. Here captureDeltaTime gives the next frame the time of the last one rounded to vsyncs, so the time still follows the real one (over up to 1% per frame,
// maximumDeltaTime after a long frame), and fixedDeltaTime is one vsync, kept half a step from the point where a frame gains or loses one
typedef struct { uint64_t last; double behind; } ustep_t;   // behind: how far the game's time is behind the real one, in seconds
static void ustep_next(ustep_t *u, uint64_t now, double time, double fixed, float step, float max, float *dt, float *want) {
    const double V = 1.0 / 60; double el = u->last && now > u->last ? (double)(now - u->last) * 1e-9 : V; u->last = now;
    double x = (el + u->behind) / V; int n = x < 1.5 ? 1 : x > 1e3 ? 1000 : (int)(x + 0.5), top = max > V ? (int)(max / V + 0.1) : 1;   // (a maximumDeltaTime of 1/30 s is two vsyncs, whatever its last bit)
    if (n > top) n = top;
    double p = u->behind / V * 0.02, q = (time - fixed) / (double)step; if (p > 0.01) p = 0.01; if (p < -0.01) p = -0.01;
    double v = V * (1 + p); u->behind += el - n * v;
    if (u->behind > V || u->behind < -2 * V) u->behind = 0;   // a long frame: Unity drops what is over maximumDeltaTime
    q = q >= 0 && q < 1e6 ? q - (double)(int64_t)q - 0.5 : 0;   // the part of a step left over (more whole steps when the frame's are under way on another thread)
    *dt = (float)(n * v); *want = (float)(v * (1 + 0.02 * q));
}
enum { UT_CAPTURE = 0xD0 - 0x48, UT_TIME = 0x60 - 0x48, UT_FIXED = 0x30 - 0x48, UT_MAX = 0xF8 - 0x48 };   // from fixedDeltaTime, in Unity 2019.2's TimeManager
static void unity_step(uint64_t a) {
    static ustep_t u; static int said; double time, fixed; float step, max, dt, want;
    if (!rd(a, &step, 4) || !rd(a + UT_MAX, &max, 4) || !rd(a + UT_TIME, &time, 8) || !rd(a + UT_FIXED, &fixed, 8) || !(step >= 0.001f && step <= 0.1f)) return;
    ustep_next(&u, guest_ns(), time, fixed, step, max, &dt, &want);
    dm_guest_write_prepare((void *)(uintptr_t)(a + UT_CAPTURE), 4); *(volatile float *)(uintptr_t)(a + UT_CAPTURE) = dt;
    dm_guest_write_prepare((void *)(uintptr_t)a, 4); *(volatile float *)(uintptr_t)a = want;
    if (!said++) LOG("main: Unity's frame time in whole vsyncs, one physics step each (its own step %.6f s)", (double)step);
}

void dm_fps_lock_tick(void) {
    static int state = -2, rows[NLOCKS], nrow, nlog[NLOCKS], target; static uint8_t *base; static const char *src;
    if (state == -1) return;
    if (state == -2) {
        state = -1;
        for (int i = 0; i < g_nmod; i++) if (!strcmp(g_mod[i].name, "main")) {
            for (int k = 0; k < NLOCKS; k++) if (!strcmp(g_mod[i].build_id, k_locks[k].build)) { rows[nrow++] = k; base = g_mod[i].base; }
            if (nrow && getenv("DM_FPS_LOCKS")) LOG("main: the host's own frame limit rows for this build; %s not used", getenv("DM_FPS_LOCKS"));
            else if (!nrow) { imp_load(g_mod[i].build_id); if (g_nimp) base = g_mod[i].base; }
        }
        if (!nrow && !g_nimp) return;
        int t = dm_pacing_target(&src);   // dm_pacing.c
        if (!t) { const char *c = getenv("DM_FPS_CHOICE"); int n = 0;
                  for (int r = 0; r < nrow; r++) if (k_locks[rows[r]].kind != UNITY_STEP) LOG("main: %s left as the game sets it (%s)", k_locks[rows[r]].what, src);
                  if (g_nimp) LOG("main: %d FPSLocker write(s) left out (%s 0)", g_nimp, src);
                  if (!c || c[0] != '1') {   // with the pause menu's Frame rate row a target can still come (below); without it only the rows that need none stay
                      for (int r = 0; r < nrow; r++) if (k_locks[rows[r]].kind == UNITY_STEP) rows[n++] = rows[r];
                      nrow = n; if (!nrow) return; } }
        target = t; state = 0;
    }
    { const char *s; int t = dm_pacing_target(&s); if (t) { target = t; src = s; } }   // the pause menu's Frame rate changes it while the game runs (DM_FPS_CHOICE)
    if (g_nimp) { if (target) imp_tick(base, target); return; }
    for (int r = 0; r < nrow; r++) {
        int k = rows[r]; uint64_t obj = (uint64_t)(uintptr_t)base;
        if (k_locks[k].ptr_off && (!rd((uint64_t)(uintptr_t)(base + k_locks[k].ptr_off), &obj, sizeof obj) || !obj)) continue;   // not created yet
        if (k_locks[k].ptr2 && (!rd(obj + k_locks[k].ptr2, &obj, sizeof obj) || !obj)) continue;   // the class's static fields not allocated yet
        if (k_locks[k].inst && (!rd(obj, &obj, sizeof obj) || !obj)) continue;   // the singleton not made yet
        if (k_locks[k].kind == UNITY_STEP) { unity_step(obj + k_locks[k].field); continue; }
        if (!target) continue;   // no frame limit chosen yet
        for (int c = 0; c < k_locks[k].copies; c++) {
            uint64_t a = obj + k_locks[k].field + 4 * (uint64_t)c; uint32_t cur, want; char was[16];
            if (!rd(a, &cur, sizeof cur)) break;
            if (k_locks[k].kind != VSYNCS_I32 && k_locks[k].kind != FPS_I32) {
                int ms = k_locks[k].kind == MS_F32 ? 1 : k_locks[k].kind == SEC_F32 ? 1000 : 0; float f, w = ms ? ms_want(target) / (float)ms : (float)target; memcpy(&f, &cur, sizeof f); memcpy(&want, &w, sizeof want);
                if (cur == want || !(ms ? f * (float)ms >= 8 && f * (float)ms <= 100 : f >= 10 && f <= 120)) continue;   // already set, or not set yet (RE Engine: 6000 at boot; Unreal: 0 = no limit until the config sets it)
                snprintf(was, sizeof was, ms ? "%.3f ms" : "%g", ms ? f * (float)ms : f);
            } else {
                int fps = k_locks[k].kind == FPS_I32;
                want = fps ? (uint32_t)target : 60 / (uint32_t)target;
                if (cur == want || cur < (fps ? 10u : 1u) || cur > (fps ? 120u : 4u)) continue;
                snprintf(was, sizeof was, "%u", cur);
            }
            uint32_t *p = (uint32_t *)(uintptr_t)a;
            dm_guest_write_prepare(p, sizeof *p); __atomic_store_n(p, want, __ATOMIC_RELAXED);
            if (nlog[k] < 8) { nlog[k]++; char now[24];
                if (k_locks[k].kind == MS_F32 || k_locks[k].kind == SEC_F32) snprintf(now, sizeof now, "%.3f ms (%d fps)", ms_want(target), target);
                else snprintf(now, sizeof now, "%u%s", k_locks[k].kind == FPS_F32 ? (unsigned)target : want, k_locks[k].kind == FPS_F32 || k_locks[k].kind == FPS_I32 ? " fps" : " vsyncs");
                LOG("main: %s%s %s → %s (%s)", k_locks[k].what, k_locks[k].copies > 1 ? (c ? " (render thread)" : " (game thread)") : "", was, now, src); }
        }
    }
}

// The Mac's DM_CTL "cvarf <main offset> <value>" (hle_hid.c), for trying an Unreal console variable while the game runs: the TAutoConsoleVariable at main+offset holds at +0x10
// the pointer to its value, the game thread's copy then the render thread's; both are set to the float
void dm_ctl_cvar_f32(uint64_t off, float v) {
    for (int i = 0; i < g_nmod; i++) if (!strcmp(g_mod[i].name, "main")) {
        uint64_t obj; if (!rd((uint64_t)(uintptr_t)(g_mod[i].base + off + 0x10), &obj, sizeof obj) || !obj) { LOG("DM_CTL: cvarf main+%#llx: no value pointer yet", (unsigned long long)off); return; }
        for (int c = 0; c < 2; c++) { float *p = (float *)(uintptr_t)(obj + 4 * (uint64_t)c); dm_guest_write_prepare(p, sizeof *p); *p = v; }
        LOG("DM_CTL: cvarf main+%#llx = %g (both copies at %#llx)", (unsigned long long)off, v, (unsigned long long)obj);
    }
}
// "peek <guest address> <count>": count floats (and their bits) from guest memory, read safely, to the log
void dm_ctl_peek(uint64_t a, int n) {
    for (int i = 0; i < n && i < 64; i += 4) {
        uint32_t w[4] = {0}; int k = n - i < 4 ? n - i : 4;
        if (!rd_dbg(a + 4 * (uint64_t)i, w, 4 * (size_t)k)) { LOG("DM_CTL: peek %#llx: not readable", (unsigned long long)(a + 4 * (uint64_t)i)); return; }
        float f[4]; memcpy(f, w, sizeof f);
        LOG("DM_CTL: peek %#llx: %g %g %g %g (%08x %08x %08x %08x)", (unsigned long long)(a + 4 * (uint64_t)i), f[0], f[1], f[2], f[3], w[0], w[1], w[2], w[3]);
    }
}
// "pokei <guest address> <value>": one 32-bit int written to guest memory (an engine's switch tried while the game runs, its address found from its registration)
void dm_ctl_poke_i32(uint64_t a, int32_t v) {
    uint32_t was; if (!rd_dbg(a, &was, 4)) { LOG("DM_CTL: pokei %#llx: not readable", (unsigned long long)a); return; }
    int32_t *p = (int32_t *)(uintptr_t)a; dm_guest_write_prepare(p, sizeof *p); *p = v;
    LOG("DM_CTL: pokei %#llx: %d → %d", (unsigned long long)a, (int32_t)was, v);
}
// "memdump <guest address> <bytes> <path>": guest memory to a file, read safely (stops at the first unreadable page)
void dm_ctl_memdump(uint64_t a, uint64_t n, const char *path) {
    FILE *f = fopen(path, "wb"); if (!f) { LOG("[RED] DM_CTL: memdump: cannot open %s", path); return; }
    static uint8_t buf[1 << 16]; uint64_t done = 0;
    while (done < n) { size_t k = n - done < sizeof buf ? (size_t)(n - done) : sizeof buf; if (!rd_dbg(a + done, buf, k)) break; fwrite(buf, 1, k, f); done += k; }
    fclose(f); LOG("DM_CTL: memdump %#llx: %llu of %llu bytes → %s", (unsigned long long)a, (unsigned long long)done, (unsigned long long)n, path);
}
// "cvari <main offset> <value>": the same for an int console variable
void dm_ctl_cvar_i32(uint64_t off, int32_t v) {
    for (int i = 0; i < g_nmod; i++) if (!strcmp(g_mod[i].name, "main")) {
        uint64_t obj; if (!rd((uint64_t)(uintptr_t)(g_mod[i].base + off + 0x10), &obj, sizeof obj) || !obj) { LOG("DM_CTL: cvari main+%#llx: no value pointer yet", (unsigned long long)off); return; }
        for (int c = 0; c < 2; c++) { int32_t *p = (int32_t *)(uintptr_t)(obj + 4 * (uint64_t)c); dm_guest_write_prepare(p, sizeof *p); *p = v; }
        LOG("DM_CTL: cvari main+%#llx = %d (both copies at %#llx)", (unsigned long long)off, v, (unsigned long long)obj);
    }
}
