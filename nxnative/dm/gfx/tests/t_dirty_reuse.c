// Regression: a read-only page must never survive into the next registration of the same guest address.
// Two deterministic, white-box stages (no timing dependence):
//   A) a protection that landed around the pool's retirement leaves the page read-only and its retired slot
//      recording PROT; the next pool registers at the same base. add_range must restore writable over the
//      intersection of the old and new page spans before the registration becomes visible.
//   B) a protection is in flight while its pool retires and the slot is reused (id changes). The protect tail must
//      roll the mprotect back and clear only the pages its own span tag covers, so the page is writable again while
//      the new registration keeps its own states.
// The observed device failure (ROTW XIV, Xiaomi): SIGSEGV, si_code=2 (SEGV_ACCERR) at the base of a pool whose
// range was retired (live=0) with state PROT and span=1, after the same base had been reused by six pool
// generations. Invariant under test: state NONE => the page is writable; a reused base starts writable.
#define mprotect t_mprotect
#include "../nvn/nvn_dirty.c"
#undef mprotect
int mprotect(void *, size_t, int);
#include <stdio.h>
#include <stdlib.h>

// Host stubs: the tracker logs through dm.h and registers its fault hooks with the host.
double dm_log_elapsed(void) { return 0; }
void dm_fault_hook_register(int (*fn)(void *addr, int is_write, void *uc)) { (void)fn; }
void dm_guest_write_prep_register(void (*fn)(void *addr, size_t len)) { (void)fn; }

static int g_fail;
#define EXPECT(name, want, got) do { \
    long long want_ = (long long)(want), got_ = (long long)(got); \
    printf("%-66s expected %-4lld → got %-4lld %s\n", name, want_, got_, want_ == got_ ? "✓" : "✗"); \
    if (want_ != got_) g_fail++; } while (0)

static uint8_t *g_p; static size_t g_pg, g_sz;
static _Atomic int g_armed;

// 'w' in the /proc/self/maps permission field of the mapping containing addr (+1 writable, 0 read-only, -1 absent)
static int map_writable(void *addr) {
    FILE *f = fopen("/proc/self/maps", "r"); if (!f) return -1;
    char line[512]; unsigned long long a, b; char perms[8]; int r = -1;
    while (fgets(line, sizeof line, f)) if (sscanf(line, "%llx-%llx %7s", &a, &b, perms) == 3 &&
                                          (uintptr_t)addr >= a && (uintptr_t)addr < b) { r = perms[1] == 'w'; break; }
    fclose(f); return r;
}
static int live_slot(uintptr_t mem) {   // the registered slot whose storage starts at mem (exact, as remove_range matches)
    int n = atomic_load(&g_nr);
    for (int i = 0; i < n; i++) { range_t *r = rg(i); if (r->mem == mem && live_at(i)) return i; }
    return -1;
}
static int dead_slot(uintptr_t mem) {
    int n = atomic_load(&g_nr);
    for (int i = 0; i < n; i++) { range_t *r = rg(i); if (r->mem == mem && !live_at(i)) return i; }
    return -1;
}
// Stage B hook: the first read-only mprotect issued by nvn_dirty_protect is preceded by a retirement and a reuse of
// the slot (live -> 0, id changes), exactly what the game thread does around a pool finalize while a texture upload's
// protection is in flight.
int t_mprotect(void *a, size_t n, int prot) {
    if (prot == PROT_READ && atomic_exchange(&g_armed, 0)) {
        int i = live_slot((uintptr_t)g_p);
        if (i >= 0) { range_t *r = rg(i); atomic_store_explicit(&r->live, 0, memory_order_release); r->id += 1000; }
    }
    return mprotect(a, n, prot);
}

int main(void) {
    g_pg = (size_t)getpagesize();
    g_p = mmap(NULL, 8 * g_pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (g_p == MAP_FAILED) { perror("mmap"); return 2; }
    printf("t_dirty_reuse: page=%zu bytes, base=%p\n", g_pg, (void *)g_p);

    // ---------------- Stage A: stale PROT survives retirement; the next pool reuses the base ----------------
    for (int gen = 0; gen < 12; gen++) {
        size_t npg = 1 + (size_t)(gen % 3);   // 1..3 pages: single- and multi-page spans, same base every generation
        size_t sz = npg * g_pg;
        char nm[96];

        nvn_dirty_add_range(g_p, sz);                 // pool A
        nvn_dirty_protect(g_p, sz);                   // texture upload: pages read-only, states PROT
        snprintf(nm, sizeof nm, "gen %d: protect makes the page read-only", gen);
        EXPECT(nm, 0, map_writable(g_p));

        nvn_dirty_remove_range(g_p);                  // pool A retired (prep_write unprotects, live=0)
        mprotect(g_p, sz, PROT_READ);                 // the late protection's mprotect lands after prep_write...
        int i = dead_slot((uintptr_t)g_p);            // ...and its metadata write went into the retired slot
        if (i >= 0) { range_t *r = rg(i); size_t np = (r->end - r->base) >> g_shift;
            for (size_t k = 0; k < np && k < r->cap; k++) atomic_store(&r->state[k], PG_PROT); }
        snprintf(nm, sizeof nm, "gen %d: staged late protection leaves the base read-only", gen);
        EXPECT(nm, 0, map_writable(g_p));

        nvn_dirty_add_range(g_p, sz);                 // pool B at the same base: must restore writable
        snprintf(nm, sizeof nm, "gen %d: re-registration restores writable", gen);
        EXPECT(nm, 1, map_writable(g_p));
        if (map_writable(g_p) == 1) {
            ((volatile uint8_t *)g_p)[0] = 0x5a; ((volatile uint8_t *)g_p)[sz - 1] = 0xa5;
            snprintf(nm, sizeof nm, "gen %d: direct write at the base reads back", gen);
            EXPECT(nm, 0x5a, ((volatile uint8_t *)g_p)[0]);
            snprintf(nm, sizeof nm, "gen %d: direct write at the end reads back", gen);
            EXPECT(nm, 0xa5, ((volatile uint8_t *)g_p)[sz - 1]);
        }
        nvn_dirty_remove_range(g_p);

        // A registration over pages that are already writable must stay writable without needing a restore.
        nvn_dirty_add_range(g_p, sz);
        snprintf(nm, sizeof nm, "gen %d: already-writable pages stay writable", gen);
        EXPECT(nm, 1, map_writable(g_p));
        nvn_dirty_remove_range(g_p);
    }

    // ---------------- Stage B: protection in flight while the slot is retired and reused ----------------
    g_sz = 3 * g_pg;
    nvn_dirty_add_range(g_p, g_sz);
    int i0 = live_slot((uintptr_t)g_p);
    EXPECT("B: slot is live before the in-flight protection", 1, i0 >= 0);
    uint64_t id0 = i0 >= 0 ? rg(i0)->id : 0;
    atomic_store(&g_armed, 1);
    nvn_dirty_protect(g_p, g_sz);                     // t_mprotect retires/reuses the slot mid-flight
    EXPECT("B: page is writable after the stale protection is rolled back", 1, map_writable(g_p));
    if (map_writable(g_p) == 1) {
        ((volatile uint8_t *)g_p)[0] = 0xc3;
        EXPECT("B: direct write after the rollback reads back", 0xc3, ((volatile uint8_t *)g_p)[0]);
    }
    int i1 = dead_slot((uintptr_t)g_p);
    EXPECT("B: the reused slot is not live under its old registration", 1, i1 >= 0);
    if (i1 >= 0) {
        EXPECT("B: slot id changed (reuse was staged)", 1, rg(i1)->id != id0);
        EXPECT("B: rolled-back page state is NONE, not PROT", PG_NONE, (int)atomic_load(&rg(i1)->state[0]));
    }

    printf("t_dirty_reuse: %s\n", g_fail ? "FAILED" : "all passed");
    return g_fail != 0;
}
