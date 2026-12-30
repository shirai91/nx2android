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
enum { FPS_F32, VSYNCS_I32, MS_F32, SEC_F32, FPS_I32 };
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

// Frostbite's simulation rate and frame regulator, found by name (no fixed addresses, so both hold across a game's updates). Frostbite reflects its settings classes: a class
// record (its name, then at +0x40 its field list) and per field a record of 0x20 bytes (name, hash, offset at +0x10, type). SimulationTimeSettings' ForceSimRate (int32) and
// MaxSimFps (float) cap the simulation's ticks a second: 30 in EA SPORTS FC 27, whose frames then cannot go faster than 30 whatever paces them. A static constructor registers the
// class: it stores the record's address into its type info (adrp / add of the record, then str into the type info just made by adrp / add), and the code that reads the settings
// asks the settings registry for the instance with that type info in x1 and a cache word in x2 (adrp / add each, then bl), which keeps the instance's address. The instance holds
// its type info at +8, which checks the cache. Both fields are written each frame they differ (the game may load its settings again), like the frame limits above.
// EA SPORTS FC 27's Switch builds also hold a frame regulator object whose tick waits 1 / [+0x8] s (+0x10 is the rate it reports); under GameRenderSettings.Enable (offset from
// reflection), one function stores {30.0, 30.0} into [+0x8] (fmov vD.2d, #30.0; adrp / ldr xR, [main+ptr]; stur qD, [xR, #8]). Finding that unique site yields the global pointer
// for any build; ambiguous matches fail closed with [RED].
static struct { int n; uint8_t *base; uint64_t ti, cache[8], reg_ptr; int ncache; uint32_t off_rate, off_max; } fb;
static int fb_name_at(uint8_t *base, uint64_t size, uint64_t p, const char *want) {   // p, a relocated pointer, points into the module at the string want
    uint64_t b = (uint64_t)(uintptr_t)base; size_t n = strlen(want);
    return p >= b && p - b + n + 1 <= size && !memcmp((const void *)(uintptr_t)p, want, n + 1);
}
static int64_t fb_adrp_page(uint32_t w, uint64_t pc) {
    int64_t imm = (int64_t)(((w >> 29) & 3) | (((w >> 5) & 0x7FFFF) << 2)); if (imm & (1 << 20)) imm -= 1 << 21;
    return (int64_t)(pc & ~0xfffull) + imm * 4096;
}
static int64_t fb_pair(const uint32_t *t, uint64_t i, int reg) {   // the target of adrp / add into reg at words i, i + 1, or -1 (module offsets: the text sits at offset 0)
    uint32_t w = t[i], x = t[i + 1];
    if ((w & 0x9F000000u) != 0x90000000u || (int)(w & 31) != reg || (x & 0xFFC00000u) != 0x91000000u || (x & 31) != (uint32_t)reg || ((x >> 5) & 31) != (uint32_t)reg) return -1;
    return fb_adrp_page(w, i * 4) + ((x >> 10) & 0xfff);
}
static int fb_data_slot(const module_t *m, int64_t off, uint64_t size) {
    return m->data_off && off > 0 && !(off & 7) && (uint64_t)off >= m->data_off && (uint64_t)off + 8 <= size;
}
// ro_end: where the string constants end; the records are searched up to size
static uint64_t fb_find_rec(uint8_t *base, uint64_t ro_off, uint64_t ro_end, uint64_t size, const char *cls, const char *f0, uint32_t *o0, const char *f1, uint32_t *o1) {
    char pat[64]; size_t n = strlen(cls);
    if (n + 2 > sizeof pat) return 0;
    pat[0] = '\0'; memcpy(pat + 1, cls, n + 1);
    const uint8_t *s = memmem(base + ro_off, (size_t)(ro_end - ro_off), pat, n + 2);
    if (!s) return 0;
    uint64_t b = (uint64_t)(uintptr_t)base, name = (uint64_t)(uintptr_t)(s + 1);
    for (uint64_t o = (ro_off + 7) & ~7ull; o + 0x48 <= size; o += 8) {
        if (*(uint64_t *)(base + o) != name) continue;
        uint64_t fl = *(uint64_t *)(base + o + 0x40); if (fl < b || fl - b + 0x20 > size) continue;
        uint32_t a0 = 0, a1 = 0;
        for (uint64_t f = fl - b; f + 0x20 <= size; f += 0x20) {   // the field list ends where a name stops being one
            uint64_t fn = *(uint64_t *)(base + f); if (fn < b || fn - b >= size) break;
            uint32_t off = *(uint32_t *)(base + f + 0x10);
            if (fb_name_at(base, size, fn, f0)) a0 = off;
            else if (f1 && fb_name_at(base, size, fn, f1)) a1 = off;
        }
        if (a0 && (!f1 || a1)) { *o0 = a0; if (o1) *o1 = a1; return o; }
    }
    return 0;
}
static void fb_find_reg(const uint32_t *t, uint64_t nw, uint64_t mod_size, uint32_t en_off) {
    if (!en_off || en_off >= 0x1000) return;
    uint64_t found_ptr = 0, found_site = 0; int nfound = 0;
    for (uint64_t i = 0; i < nw; i++) {
        uint32_t w = t[i];
        if ((w & 0xFFFFFFE0u) != 0x6F01F7C0u) continue;   // fmov vD.2d, #30.0
        uint32_t vd = w & 31, st_want = 0x3C808000u | vd;   // stur qD, [xR, #8]
        int has_en = 0;
        for (uint64_t k = i >= 12 ? i - 12 : 0; k < i; k++)
            if ((t[k] & 0xFFC00000u) == 0x39400000u && ((t[k] >> 10) & 0xFFFu) == en_off) { has_en = 1; break; }   // ldrb wW, [xS, #en_off]
        if (!has_en) continue;
        for (uint64_t j = i + 1; j < nw && j <= i + 8; j++) {
            if ((t[j] & 0xFFFFFC1Fu) != st_want) continue;
            uint32_t xr = (t[j] >> 5) & 31; if (xr == 31) continue;
            int64_t ptr = -1;
            for (uint64_t k = j; k-- > (j >= 10 ? j - 10 : 0) && ptr < 0; ) {
                if ((t[k] & 0xFFC0001Fu) != (0xF9400000u | xr)) continue;   // ldr xR, [xB, #lo]
                uint32_t xb = (t[k] >> 5) & 31, lo = ((t[k] >> 10) & 0xFFFu) * 8;
                for (uint64_t p = k; p-- > (k >= 10 ? k - 10 : 0); ) {
                    if ((t[p] & 0x9F00001Fu) != (0x90000000u | xb)) continue;   // adrp xB, page
                    ptr = fb_adrp_page(t[p], p * 4) + (int64_t)lo;
                    break;
                }
                break;
            }
            if (ptr <= 0 || (uint64_t)ptr + 8 > mod_size) continue;
            if (!nfound) { found_ptr = (uint64_t)ptr; found_site = i * 4; nfound = 1; }
            else if ((uint64_t)ptr != found_ptr) nfound++;
            break;
        }
    }
    if (nfound == 1) {
        fb.reg_ptr = found_ptr;
        LOG("main: Frostbite frame regulator at [main+%#llx]+0x8 (set at main+%#llx)", (unsigned long long)fb.reg_ptr, (unsigned long long)found_site);
    } else if (nfound > 1) {
        LOG("[RED] main: Frostbite frame regulator: %d globals found; leaving the frame regulator", nfound);
    }
}

// With the registration in a constructor, the lookup loads x1 through a relocated pointer and still passes the cache in x2. Check the initialized type info
// against the reflection record and require the readers to agree on the same type and cache. fb_tick also checks the cached instance before writing.
static void fb_find_indirect_cache(const module_t *m, uint64_t size, uint64_t rec) {
    const uint32_t *t = (const uint32_t *)m->base;
    uint64_t base = (uintptr_t)m->base, ti = 0, cache = 0;
    for (uint64_t i = 5; i + 1 < m->text_end / 4; i++) {
        if ((t[i] & 0xffc003ffu) != 0xf9400021u || (t[i + 1] & 0xfc000000u) != 0x94000000u) continue;   // ldr x1, [x1, #lo]; bl
        uint64_t k = i;
        if ((t[k - 1] & 0xfffffc1fu) == 0xf9400000u) k--;   // optional ldr x0, [xR]
        int64_t c = fb_pair(t, k - 2, 2);
        if (!fb_data_slot(m, c, size) || (t[k - 4] & 0x9f00001fu) != 0x90000001u ||
            (t[k - 3] & 0xffc00000u) != 0xf9400000u || (t[k - 3] & 31) == 1) continue;   // adrp x1; ldr xR; adrp/add x2
        int64_t slot = fb_adrp_page(t[k - 4], (k - 4) * 4) + ((t[i] >> 10) & 0xfff) * 8;
        if (!fb_data_slot(m, slot, size)) continue;
        uint64_t key = *(const uint64_t *)(m->base + slot) - base;
        if (key >= size || !fb_data_slot(m, key, size) || *(const uint64_t *)(m->base + key) != base + rec) continue;
        if (ti && (ti != key || cache != (uint64_t)c)) return;
        ti = key;
        cache = (uint64_t)c;
    }
    if (ti) { fb.ti = ti; fb.cache[0] = cache; fb.ncache = 1; }
}

static void fb_find(void) {
    module_t *m = NULL; for (int i = 0; i < g_nmod; i++) if (!strcmp(g_mod[i].name, "main")) m = &g_mod[i];
    if (!m || !m->text_end || !m->ro_off || m->ro_off >= m->size || m->key_page_off <= m->ro_off) return;   // no key page: a 32-bit main (GRANDIA), and the code searched for here is AArch64
    static const char cls[] = "SimulationTimeSettings";
    uint8_t *base = m->base, *ro = base + m->ro_off; uint64_t size = m->key_page_off;
    // The class name is a string constant: only the read-only data is searched, since every 64-bit main comes here and some have more than 1 GB of bss (010038E016264000)
    uint64_t ro_end = m->data_off > m->ro_off && m->data_off < size ? m->data_off : size;
    if (!memmem(ro, (size_t)(ro_end - m->ro_off), "\0SimulationTimeSettings\0", sizeof cls + 1)) return;   // not Frostbite
    uint64_t rec = fb_find_rec(base, m->ro_off, ro_end, size, cls, "ForceSimRate", &fb.off_rate, "MaxSimFps", &fb.off_max);
    if (!rec) { LOG("[RED] main: Frostbite's %s found, but not its ForceSimRate and MaxSimFps fields; leaving the simulation rate", cls); return; }
    const uint32_t *t = (const uint32_t *)base; uint64_t nw = m->text_end / 4;
    for (uint64_t i = 0; i + 3 < nw && !fb.ti; i++) {   // the registration: adrp / add xR = record, str xR, [xT] with xT = the type info from an adrp / add just before
        int r = (int)(t[i] & 31); if (fb_pair(t, i, r) != (int64_t)rec) continue;
        uint32_t st = t[i + 2]; if ((st & 0xFFFFFC00u) != 0xF9000000u || (int)(st & 31) != r) continue;   // str xR, [xT] (no offset)
        int xt = (int)((st >> 5) & 31);
        for (uint64_t k = i >= 6 ? i - 6 : 0; k < i; k++) { int64_t ti = fb_pair(t, k, xt); if (ti > 0) fb.ti = (uint64_t)ti; }
    }
    for (uint64_t i = 8; fb.ti && i + 12 < nw && fb.ncache < 8; i++) {   // the readers: adrp / add x1 = type info, adrp / add x2 = cache word, near each other before a bl
        if (fb_pair(t, i, 1) != (int64_t)fb.ti) continue;
        for (uint64_t k = i - 8; k < i + 10; k++) {
            int64_t c = fb_pair(t, k, 2); if (c <= 0 || (uint64_t)c + 8 > m->size) continue;
            int known = 0; for (int j = 0; j < fb.ncache; j++) known |= fb.cache[j] == (uint64_t)c;
            if (!known) fb.cache[fb.ncache++] = (uint64_t)c;
            break;
        }
    }
    if (!fb.ncache) fb_find_indirect_cache(m, size, rec);
    if (!fb.ncache) { LOG("[RED] main: Frostbite's %s: no settings lookup found; leaving the simulation rate", cls); return; }
    fb.base = base; fb.n = 1;
    LOG("main: Frostbite %s at main+%#llx (ForceSimRate +%#x, MaxSimFps +%#x), type info main+%#llx, %d instance caches", cls, (unsigned long long)rec, fb.off_rate, fb.off_max,
        (unsigned long long)fb.ti, fb.ncache);
    uint32_t en_off = 0;
    if (fb_find_rec(base, m->ro_off, ro_end, size, "GameRenderSettings", "Enable", &en_off, NULL, NULL))
        fb_find_reg(t, nw, m->size, en_off);
}

static void fb_tick(int target, const char *src) {
    static int nlog; uint64_t ti = (uint64_t)(uintptr_t)(fb.base + fb.ti);
    for (int j = 0; j < fb.ncache; j++) {
        uint64_t inst = 0, tinfo = 0; int32_t rate; float max;
        if (!rd((uint64_t)(uintptr_t)(fb.base + fb.cache[j]), &inst, sizeof inst)) continue;
        if (!inst || !rd(inst + 8, &tinfo, sizeof tinfo) || tinfo != ti) continue;   // not made yet, or another word
        if (!rd(inst + fb.off_rate, &rate, sizeof rate) || !rd(inst + fb.off_max, &max, sizeof max)) continue;
        if (rate != target) { int32_t *p = (int32_t *)(uintptr_t)(inst + fb.off_rate); dm_guest_write_prepare(p, sizeof *p); __atomic_store_n(p, target, __ATOMIC_RELAXED); }
        if (max != (float)target) { float w = (float)target, *p = (float *)(uintptr_t)(inst + fb.off_max); dm_guest_write_prepare(p, sizeof *p); __atomic_store_n((uint32_t *)p, *(uint32_t *)&w, __ATOMIC_RELAXED); }
        if ((rate != target || max != (float)target) && nlog < 8) { nlog++; LOG("main: Frostbite simulation rate ForceSimRate %d, MaxSimFps %g → %d (%s)", rate, max, target, src); }
        return;
    }
}
// The regulator: the rate it waits for and the rate it reports, two doubles
static void fb_reg_tick(int target, const char *src) {
    static int nlog; uint64_t obj = 0;
    if (!rd((uint64_t)(uintptr_t)(fb.base + fb.reg_ptr), &obj, sizeof obj) || !obj) return;   // not made yet
    for (int c = 0; c < 2; c++) {
        uint64_t a = obj + 8 + 8 * (uint64_t)c, bits; double cur, want = target;
        if (!rd(a, &cur, sizeof cur)) return;
        if (cur == want || !(cur >= 10 && cur <= 120)) continue;   // already set, or not set yet
        double *p = (double *)(uintptr_t)a; memcpy(&bits, &want, sizeof bits);
        dm_guest_write_prepare(p, sizeof *p); __atomic_store_n((uint64_t *)p, bits, __ATOMIC_RELAXED);
        if (nlog < 8) { nlog++; LOG("main: Frostbite frame regulator (%s) %g → %d fps (%s)", c ? "reported rate" : "target", cur, target, src); }
    }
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
        fb_find(); if (!nrow && !g_nimp && !fb.n) return;
        int t = dm_pacing_target(&src);   // dm_pacing.c
        if (!t) { for (int r = 0; r < nrow; r++) LOG("main: %s left as the game sets it (%s)", k_locks[rows[r]].what, src);
                  if (g_nimp) LOG("main: %d FPSLocker write(s) left out (%s 0)", g_nimp, src);
                  if (fb.n) LOG("main: Frostbite simulation rate left as the game sets it (%s)", src);
                  const char *c = getenv("DM_FPS_CHOICE"); if (!c || c[0] != '1') return; }   // with the pause menu's Frame rate row a target can still come (below)
        target = t; state = 0;
    }
    { const char *s; int t = dm_pacing_target(&s); if (t) { target = t; src = s; } }   // the pause menu's Frame rate changes it while the game runs (DM_FPS_CHOICE)
    if (!target) return;
    if (fb.n) { fb_tick(target, src); if (fb.reg_ptr) fb_reg_tick(target, src); }
    if (g_nimp) { imp_tick(base, target); return; }
    for (int r = 0; r < nrow; r++) {
        int k = rows[r]; uint64_t obj = (uint64_t)(uintptr_t)base;
        if (k_locks[k].ptr_off && (!rd((uint64_t)(uintptr_t)(base + k_locks[k].ptr_off), &obj, sizeof obj) || !obj)) continue;   // not created yet
        if (k_locks[k].ptr2 && (!rd(obj + k_locks[k].ptr2, &obj, sizeof obj) || !obj)) continue;   // the class's static fields not allocated yet
        if (k_locks[k].inst && (!rd(obj, &obj, sizeof obj) || !obj)) continue;   // the singleton not made yet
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
