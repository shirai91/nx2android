// Frostbite's simulation rate and frame regulator (hle_fpslock.c fb_find, fb_tick, fb_reg_tick): a main in miniature, no game code. argv[1]: the case
#include <assert.h>
#include "hle_fpslock.c"
module_t g_mod[MAX_MOD]; int g_nmod; static int writes, fps;
double dm_log_elapsed(void) { return 0; }
void dm_guest_write_prepare(void *p, size_t n) { (void)p; assert(n == 4 || n == 8); writes++; }
int dm_pacing_target(const char **src) { *src = "test"; return fps; }
static _Alignas(4096) uint8_t base[0x50000]; static _Alignas(16) uint8_t inst[0x100], reg[0x100];
static uint32_t adrp(uint32_t i, int r, uint64_t target) {
    int64_t imm = ((int64_t)(target & ~0xfffull) - (int64_t)((i * 4ull) & ~0xfffull)) >> 12;
    return 0x90000000u | (uint32_t)(imm & 3) << 29 | (uint32_t)((imm >> 2) & 0x7ffff) << 5 | (uint32_t)r;
}
static void adrp_add(uint32_t i, int r, uint64_t target) {
    uint32_t *t = (uint32_t *)base; t[i] = adrp(i, r, target); t[i + 1] = 0x91000000u | (uint32_t)(target & 0xfff) << 10 | (uint32_t)r << 5 | (uint32_t)r;
}
static uint64_t str(uint64_t *at, const char *s) { uint64_t o = *at; memcpy(base + o, s, strlen(s) + 1); *at += strlen(s) + 1; return (uint64_t)(uintptr_t)(base + o); }
static void put(uint64_t o, uint64_t v) { memcpy(base + o, &v, 8); }
static void regulator(uint32_t at, uint64_t ptr) {
    uint32_t *t = (uint32_t *)base; t[at] = 0x39400000u | 0x1f5u << 10 | 8; t[at + 1] = adrp(at + 1, 9, ptr);   // ldrb w8, [x0, #0x1f5]; adrp x9
    t[at + 2] = 0x6F01F7C1u; t[at + 3] = 0xF9400000u | (uint32_t)((ptr & 0xfff) >> 3) << 10 | 9 << 5 | 9; t[at + 4] = 0x3C808000u | 9 << 5 | 1;   // fmov v1.2d, #30.0; ldr x9; stur q1, [x9, #8]
}
int main(int argc, char **argv) {
    int which = argc > 1 ? atoi(argv[1]) : 0; uint64_t at = 0x2001, ti = 0x40000, cache = 0x41000, b = (uint64_t)(uintptr_t)base; uint32_t *t = (uint32_t *)base;
    module_t *m = &g_mod[0]; g_nmod = 1; strcpy(m->name, "main"); m->base = base; m->size = sizeof base; m->text_end = 0x1000; m->ro_off = 0x2000; m->data_off = 0x40000; m->key_page_off = sizeof base;
    uint64_t other = str(&at, "SimulationTimeSettingsX"), sim = str(&at, "SimulationTimeSettings"), rate = str(&at, "ForceSimRate"), max = str(&at, "MaxSimFps"),
             render = str(&at, "GameRenderSettings"), enable = str(&at, "Enable");
    put(0x3000, other); put(0x3008, sim); put(0x3048, b + 0x3100); put(0x3100, max); put(0x3110, 0x34); put(0x3120, rate); put(0x3130, 0x38);
    put(0x3058, render); put(0x3098, b + 0x3160); put(0x3160, enable); put(0x3170, 0x1f5);
    adrp_add(100, 19, ti); adrp_add(102, 8, 0x3008); t[104] = 0xF9000000u | 19 << 5 | 8;   // the registration: str x8, [x19]
    if (which == 4) { put(ti, b + 0x3008); put(0x40100, b + ti); t[104] = 0; t[220] = adrp(220, 1, 0x40100); t[221] = 0xF9400000u | 20 << 5 | 21; adrp_add(222, 2, cache); t[224] = 0xF9400000u | (0x100 >> 3) << 10 | 1 << 5 | 1; t[225] = 0x94000000u; }
    else { adrp_add(220, 1, ti); adrp_add(222, 2, cache); t[224] = 0x94000000u; }
    regulator(300, 0x42000); if (which == 3) regulator(340, 0x42008);
    *(uint64_t *)(inst + 8) = which == 2 ? 0 : b + ti; put(cache, (uint64_t)(uintptr_t)inst); put(0x42000, (uint64_t)(uintptr_t)reg); put(0x42008, (uint64_t)(uintptr_t)reg);
    float *f = (float *)(inst + 0x34); int32_t *r = (int32_t *)(inst + 0x38); double *d = (double *)(reg + 8); *f = 30; *r = 30; d[0] = d[1] = 30;
    if (which == 5) base[0x2001 + sizeof "SimulationTimeSettingsX"] = 'X';   // not Frostbite
    if (which == 6) { base[0x2001 + sizeof "SimulationTimeSettingsX"] = 'X'; m->key_page_off = 0; }   // a 32-bit main has no key page
    if (which == 7) { base[0x2001 + sizeof "SimulationTimeSettingsX"] = 'X'; memcpy(base + 0x43001, "SimulationTimeSettings", 23); put(0x3008, b + 0x43001); }   // the name in the data only: not searched
    fps = 60; dm_fps_lock_tick();
    if (which == 0 || which == 4) {
        assert(*f == 60 && *r == 60 && d[0] == 60 && d[1] == 60 && writes == 4); dm_fps_lock_tick(); assert(writes == 4);
        *r = 30; d[0] = 30; dm_fps_lock_tick(); assert(*r == 60 && d[0] == 60 && writes == 6);   // the game sets them again
        d[0] = 0; dm_fps_lock_tick(); assert(d[0] == 0);   // not set yet
    } else if (which == 2) assert(*f == 30 && *r == 30 && d[0] == 60);   // the cache word holds something else
    else if (which == 3) assert(*r == 60 && d[0] == 30);                 // two candidates: neither is written
    else if (which == 5 || which == 6 || which == 7) assert(!writes);
    return 0;
}
