// svc QueryMemory outside the guest: free_gap reports whole gaps, as Horizon does
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
typedef struct { uint8_t *base; uint64_t size, patch_len; int64_t patch_off; } module_t;
static module_t g_mod[3]; static int g_nmod;
static struct { uint64_t base, size; } g_map[2]; static int g_nmap;
static uint8_t *g_as; enum { RESERVE = 0x10000000 };
/* FREE_GAP */
int main(void) {
    g_as = (uint8_t *)0x7000000000ull; g_nmod = 2;
    g_mod[0] = (module_t){(uint8_t *)0x7800010000ull, 0x100000, 0x8000, -0x10000};   // its patch area 0x7800000000..0x7800008000, a hole up to the base
    g_mod[1] = (module_t){(uint8_t *)0x7900000000ull, 0x200000, 0, 0x100000};
    uint64_t slo = 0x7d00000000ull, shi = 0x7d00100000ull, b, n;
    assert(free_gap(0x1000, slo, shi, &b, &n) == 0 && b == 0 && n == 0x7000000000ull);
    assert(free_gap(0x7010000000ull, slo, shi, &b, &n) == 0 && b == 0x7010000000ull && b + n == 0x7800000000ull);   // right after the guest's space, up to the patch area
    assert(free_gap(0x7800009000ull, slo, shi, &b, &n) == 0 && b == 0x7800008000ull && b + n == 0x7800010000ull);
    assert(free_gap(0x7850000000ull, slo, shi, &b, &n) == 0 && b == 0x7800110000ull && b + n == 0x7900000000ull);
    assert(free_gap(0x7c00000000ull, slo, shi, &b, &n) == 0 && b == 0x7900200000ull && b + n == slo);
    assert(free_gap(shi, slo, shi, &b, &n) == 0 && b == shi && b + n == 1ull << 48);
    assert(free_gap(1ull << 48, slo, shi, &b, &n) == 0x10 && b == 1ull << 48 && b + n == 0);
    // a walk from 0 to the end meets every region once and stops
    int steps = 0; for (uint64_t a = 0;; steps++) { assert(steps < 20);
        if (a == 0x7000000000ull) { a += RESERVE; continue; } if (a == 0x7800000000ull) { a += 0x8000; continue; } if (a == 0x7800010000ull) { a += 0x100000; continue; }
        if (a == 0x7900000000ull) { a += 0x200000; continue; } if (a == slo) { a = shi; continue; }
        uint64_t st = free_gap(a, slo, shi, &b, &n); assert(b == a); a = b + n; if (st == 0x10) break; }
    puts("ok"); return 0;
}
