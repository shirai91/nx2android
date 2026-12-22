// Pure range-hazard helpers for batching separated geometry-shader effects draws
// (gfx_vk_exec_xfb.inc). Kept Vulkan-free so host C tests compile it directly.
#pragma once
#include <stdint.h>
#include <string.h>

enum { GS_BATCH_MAX = 1024, GS_WR_MAX = 256 };
enum {
    GS_ACC_RD_PLAIN    = 1u << 0, // plain OpLoad (or OpCopyMemory source)
    GS_ACC_WR_PLAIN    = 1u << 1, // plain OpStore (or OpCopyMemory destination)
    GS_ACC_RD_ATOMIC   = 1u << 2, // OpAtomicLoad or RMW atomic
    GS_ACC_WR_ATOMIC   = 1u << 3, // OpAtomicStore or RMW atomic
    GS_ACC_WR_MASK     = GS_ACC_WR_PLAIN | GS_ACC_WR_ATOMIC,
    GS_ACC_PLAIN_MASK  = GS_ACC_RD_PLAIN | GS_ACC_WR_PLAIN,
    GS_ACC_ATOMIC_MASK = GS_ACC_RD_ATOMIC | GS_ACC_WR_ATOMIC,
    GS_ACC_ALL         = GS_ACC_RD_PLAIN | GS_ACC_WR_PLAIN | GS_ACC_RD_ATOMIC | GS_ACC_WR_ATOMIC,
};
typedef struct { uint64_t addr, size; } gs_range_t;
typedef struct { gs_range_t r[GS_WR_MAX]; int n; } gs_wr_set_t;
typedef struct {
    gs_wr_set_t wr;  // all writes (plain or atomic) since the last effects barrier
    gs_wr_set_t pwr; // plain writes since the last effects barrier
    gs_wr_set_t prd; // plain reads since the last effects barrier
    gs_wr_set_t ard; // atomic reads since the last effects barrier
} gs_fx_state_t;

// Classify SPIR-V buffer memory accesses (GS_ACC_*) per binding number.
// Returns 1 on exact classification, 0 on conservative fallback (out_acc filled with GS_ACC_ALL).
int spv_gs_buf_access(const uint32_t *w, uint32_t nw, const uint16_t *bindings, uint8_t *out_acc, int nbind);

static inline int gs_ranges_overlap(uint64_t a, uint64_t n, uint64_t b, uint64_t m) {
    return a && b && n && m && (a >= b ? a - b < m : b - a < n);
}

static inline int gs_wr_overlaps(const gs_wr_set_t *w, uint64_t a, uint64_t n) {
    if (!a || !n) return 0;
    for (int i = 0; i < w->n; i++)
        if (gs_ranges_overlap(w->r[i].addr, w->r[i].size, a, n)) return 1;
    return 0;
}

// Add [a, a + n) to the deduplicated/coalesced write set.
// Returns 1 on success, 0 if invalid or full (caller flushes the batch first).
static inline int gs_wr_add(gs_wr_set_t *w, uint64_t a, uint64_t n) {
    if (!a || !n || n > UINT64_MAX - a) return 0;
    uint64_t end = a + n;
    for (int i = 0; i < w->n; i++) {
        uint64_t ra = w->r[i].addr, re = ra + w->r[i].size;
        if (ra <= a && end <= re) return 1;
        if (a <= re && ra <= end) {
            uint64_t lo = a < ra ? a : ra, hi = end > re ? end : re;
            w->r[i].addr = lo; w->r[i].size = hi - lo;
            // Coalesce any later entries now overlapping or adjacent to [lo, hi).
            for (int j = i + 1; j < w->n; ) {
                uint64_t ja = w->r[j].addr, je = ja + w->r[j].size;
                if (lo <= je && ja <= hi) {
                    if (ja < lo) lo = ja;
                    if (je > hi) hi = je;
                    w->r[i].addr = lo; w->r[i].size = hi - lo;
                    w->r[j] = w->r[--w->n];
                } else j++;
            }
            return 1;
        }
    }
    if (w->n >= GS_WR_MAX) return 0;
    w->r[w->n++] = (gs_range_t){a, n};
    return 1;
}

static inline void gs_fx_reset(gs_fx_state_t *fx) {
    fx->wr.n = fx->pwr.n = fx->prd.n = fx->ard.n = 0;
}

// Returns 1 if accessing [a, a + n) with access mode `acc` requires a barrier
// after earlier entries in the current attachment-less 1x1 effects pass:
//  - RAW: plain read overlapping any prior write, or atomic read overlapping a prior plain write;
//  - WAW: plain write overlapping any prior write, or atomic write overlapping a prior plain write;
//  - WAR: any write overlapping a prior plain read, or plain write overlapping a prior atomic read.
// Atomic-only overlaps and disjoint plain accesses need no barrier.
static inline int gs_fx_hazard(const gs_fx_state_t *fx, uint64_t a, uint64_t n, uint8_t acc) {
    if (!a || !n || !acc) return 0;
    if ((acc & GS_ACC_PLAIN_MASK) && gs_wr_overlaps(&fx->wr, a, n)) return 1;
    if ((acc & GS_ACC_WR_PLAIN) && gs_wr_overlaps(&fx->ard, a, n)) return 1;
    if ((acc & GS_ACC_ATOMIC_MASK) && gs_wr_overlaps(&fx->pwr, a, n)) return 1;
    if ((acc & GS_ACC_WR_MASK) && gs_wr_overlaps(&fx->prd, a, n)) return 1;
    return 0;
}

// Record [a, a + n) with access mode `acc` into the current 1x1 effects pass state.
// Returns 1 on success, 0 if any tracking set is full (caller inserts a barrier and resets).
static inline int gs_fx_record(gs_fx_state_t *fx, uint64_t a, uint64_t n, uint8_t acc) {
    if (!a || !n || !acc) return 1;
    if ((acc & GS_ACC_WR_MASK) && !gs_wr_add(&fx->wr, a, n)) return 0;
    if ((acc & GS_ACC_WR_PLAIN) && !gs_wr_add(&fx->pwr, a, n)) return 0;
    if ((acc & GS_ACC_RD_PLAIN) && !gs_wr_add(&fx->prd, a, n)) return 0;
    if ((acc & GS_ACC_RD_ATOMIC) && !gs_wr_add(&fx->ard, a, n)) return 0;
    return 1;
}
