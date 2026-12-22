"""Host C tests for batched GS-split range hazards, effects barriers, and SPIR-V buffer access."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
CC = shutil.which('cc') or shutil.which('clang') or shutil.which('gcc')

HARNESS = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "gfx_vk_gs_batch.h"

static uint32_t spv[1024], nspv;
static void emit(uint32_t op, const uint32_t *a, size_t n) {
    spv[nspv++] = (uint32_t)(n + 1) << 16 | op;
    for (size_t i = 0; i < n; i++) spv[nspv++] = a[i];
}
#define E(op, ...) do { const uint32_t a[] = {__VA_ARGS__}; emit(op, a, sizeof a / sizeof *a); } while (0)
#define Z(op) emit(op, NULL, 0)

// Build a small synthetic SPIR-V module with two BufferBlock SSBOs (bindings 1 and 2)
// and one Uniform UBO (binding 3) to exercise spv_gs_buf_access().
static void build_spv(int kind) {
    uint32_t hdr[] = {0x07230203, 0x10300, 0, 128, 0};
    memcpy(spv, hdr, sizeof hdr); nspv = 5;
    E(17, 1); E(17, 2); E(14, 0, 1); // Shader, Geometry; Logical GLSL450
    E(15, 3, 40, 0x6e69616d, 0);
    E(71, 6, 6, 4);   // ArrayStride 4
    E(71, 7, 3);      // BufferBlock
    E(72, 7, 0, 35, 0);
    E(71, 20, 34, 0); E(71, 20, 33, 1); // var 20 -> binding 1
    E(71, 21, 34, 0); E(71, 21, 33, 2); // var 21 -> binding 2
    E(71, 22, 34, 0); E(71, 22, 33, 3); // var 22 -> binding 3 (UBO)
    E(19, 1);         // void
    E(20, 2);         // bool
    E(21, 3, 32, 0);  // u32
    E(29, 6, 3);      // runtime array u32
    E(30, 7, 6);      // struct { u32[] }
    E(32, 8, 2, 7);   // ptr Uniform struct
    E(32, 9, 2, 3);   // ptr Uniform u32
    E(33, 12, 1);     // fn void()
    E(33, 50, 1, 9);  // fn void(ptr Uniform u32)
    E(43, 3, 13, 0);  // const u32 0
    E(43, 3, 14, 1);  // const u32 1
    E(41, 2, 15);     // const true
    E(59, 8, 20, 2);  // var 20 (binding 1)
    E(59, 8, 21, 2);  // var 21 (binding 2)
    E(59, 8, 22, 2);  // var 22 (binding 3)
    // Entry point
    E(54, 1, 40, 0, 12);
    E(248, 41);
    E(65, 9, 30, 20, 13, 13); // ptr into binding 1
    E(65, 9, 31, 21, 13, 13); // ptr into binding 2
    E(65, 9, 32, 22, 13, 13); // ptr into binding 3
    if (kind == 0) {
        // NieR index-builder pattern: atomic IAdd on binding 1, plain OpStore on binding 2, unused binding 3.
        E(234, 3, 33, 30, 14, 13, 14);
        E(62, 31, 33);
    } else if (kind == 1) {
        // Plain OpLoad on binding 1 + binding 3, OpAtomicLoad on binding 2.
        E(61, 3, 33, 30);
        E(61, 3, 34, 32);
        E(227, 3, 35, 31, 14, 13);
    } else if (kind == 2) {
        // OpAtomicStore on binding 1, OpSelect merging binding 1 & 2 before OpStore -> both WR_PLAIN.
        E(228, 30, 14, 13, 14);
        E(169, 9, 33, 15, 30, 31);
        E(62, 33, 14);
    } else if (kind == 3) {
        // Helper function taking pointer parameter: loads binding 2 through helper.
        E(57, 1, 36, 51, 31);
    } else if (kind == 4) {
        // Unknown/unsupported op (> 366) -> conservative fallback (0, GS_ACC_ALL).
        E(500, 14);
    } else if (kind == 5) {
        // OpCopyMemory from binding 1 to binding 2 -> b1 RD_PLAIN, b2 WR_PLAIN.
        E(63, 31, 30);
    }
    Z(253); Z(56);
    if (kind == 3) {
        E(54, 1, 51, 0, 50);
        E(55, 9, 52);
        E(248, 53);
        E(61, 3, 54, 52);
        Z(253); Z(56);
    }
}

int main(void) {
    // 1. Basic range overlap edge cases
    assert(!gs_ranges_overlap(0, 64, 0, 64));
    assert(!gs_ranges_overlap(0x1000, 0, 0x1000, 64));
    assert(!gs_ranges_overlap(0x1000, 64, 0x1040, 64)); // adjacent, non-overlapping
    assert(!gs_ranges_overlap(0x1040, 64, 0x1000, 64));
    assert(gs_ranges_overlap(0x1000, 64, 0x103f, 64));  // 1-byte overlap
    assert(gs_ranges_overlap(0x103f, 64, 0x1000, 64));
    assert(gs_ranges_overlap(0x1000, 256, 0x1020, 16)); // contained
    assert(gs_ranges_overlap(UINT64_MAX - 15, 16, UINT64_MAX - 7, 8)); // top of address space

    // 2. Write-set deduplication, containment, adjacency and multi-entry bridge coalescing
    gs_wr_set_t w; memset(&w, 0, sizeof w);
    assert(!gs_wr_add(&w, 0, 64));
    assert(!gs_wr_add(&w, 0x1000, 0));
    assert(!gs_wr_add(&w, UINT64_MAX - 10, 20)); // overflow guard
    assert(w.n == 0);

    assert(gs_wr_add(&w, 0x1000, 0x100));
    assert(w.n == 1);
    assert(gs_wr_add(&w, 0x1000, 0x100)); // exact duplicate
    assert(w.n == 1);
    assert(gs_wr_add(&w, 0x1020, 0x40));  // contained subset
    assert(w.n == 1);
    assert(gs_wr_add(&w, 0x2000, 0x100)); // disjoint
    assert(w.n == 2);
    assert(gs_wr_add(&w, 0x1100, 0xf00)); // bridges [0x1000,0x1100) and [0x2000,0x2100)
    assert(w.n == 1);
    assert(w.r[0].addr == 0x1000 && w.r[0].size == 0x1100);

    // 3. Overlap queries against coalesced set
    assert(!gs_wr_overlaps(&w, 0x0f00, 0x100));
    assert(gs_wr_overlaps(&w, 0x0f00, 0x101));
    assert(gs_wr_overlaps(&w, 0x1800, 0x10));
    assert(!gs_wr_overlaps(&w, 0x2100, 0x100));
    assert(!gs_wr_overlaps(&w, 0, 0x1000));
    assert(!gs_wr_overlaps(&w, 0x1000, 0));

    // 4. Capacity limit cleanly refuses once GS_WR_MAX disjoint ranges are filled
    memset(&w, 0, sizeof w);
    for (int i = 0; i < GS_WR_MAX; i++)
        assert(gs_wr_add(&w, 0x10000ull + (uint64_t)i * 0x1000ull, 0x100));
    assert(w.n == GS_WR_MAX);
    assert(!gs_wr_add(&w, 0x90000000ull, 0x100)); // full -> caller must flush
    assert(gs_wr_add(&w, 0x10000ull, 0x100));     // existing range still fits

    // 5. Full 16-case truth table for inter-entry effects hazards (RAW, WAW, WAR, atomic-only, RAR)
    const uint8_t modes[4] = { GS_ACC_RD_PLAIN, GS_ACC_RD_ATOMIC, GS_ACC_WR_PLAIN, GS_ACC_WR_ATOMIC };
    const int expect[4][4] = {
        /* prior RD_PLAIN  */ { 0, 0, 1, 1 },
        /* prior RD_ATOMIC */ { 0, 0, 1, 0 },
        /* prior WR_PLAIN  */ { 1, 1, 1, 1 },
        /* prior WR_ATOMIC */ { 1, 0, 1, 0 },
    };
    gs_fx_state_t fx;
    for (int p = 0; p < 4; p++) {
        for (int c = 0; c < 4; c++) {
            gs_fx_reset(&fx);
            assert(gs_fx_record(&fx, 0x4000, 0x100, modes[p]));
            assert(gs_fx_hazard(&fx, 0x4000, 0x100, modes[c]) == expect[p][c]);
            assert(gs_fx_hazard(&fx, 0x4100, 0x100, modes[c]) == 0); // disjoint never hazards
        }
    }
    // Atomic RMW counter shared across draws + disjoint plain stores -> zero barriers
    gs_fx_reset(&fx);
    assert(gs_fx_record(&fx, 0x1000, 0x10, GS_ACC_RD_ATOMIC | GS_ACC_WR_ATOMIC));
    assert(gs_fx_record(&fx, 0x2000, 0x100, GS_ACC_WR_PLAIN));
    assert(!gs_fx_hazard(&fx, 0x1000, 0x10, GS_ACC_RD_ATOMIC | GS_ACC_WR_ATOMIC));
    assert(!gs_fx_hazard(&fx, 0x2100, 0x100, GS_ACC_WR_PLAIN));
    // Plain load of atomic counter or plain store to same range -> barrier required
    assert(gs_fx_hazard(&fx, 0x1000, 0x10, GS_ACC_RD_PLAIN));
    assert(gs_fx_hazard(&fx, 0x2000, 0x100, GS_ACC_WR_PLAIN));
    assert(gs_fx_hazard(&fx, 0x2000, 0x100, GS_ACC_RD_PLAIN));
    gs_fx_reset(&fx);
    assert(!gs_fx_hazard(&fx, 0x2000, 0x100, GS_ACC_WR_PLAIN));

    // 6. SPIR-V per-binding access classification (spv_gs_buf_access)
    const uint16_t binds[3] = { 1, 2, 3 };
    uint8_t acc[3];

    build_spv(0);
    assert(spv_gs_buf_access(spv, nspv, binds, acc, 3) == 1);
    assert(acc[0] == (GS_ACC_RD_ATOMIC | GS_ACC_WR_ATOMIC));
    assert(acc[1] == GS_ACC_WR_PLAIN);
    assert(acc[2] == 0);

    build_spv(1);
    assert(spv_gs_buf_access(spv, nspv, binds, acc, 3) == 1);
    assert(acc[0] == GS_ACC_RD_PLAIN);
    assert(acc[1] == GS_ACC_RD_ATOMIC);
    assert(acc[2] == GS_ACC_RD_PLAIN);

    build_spv(2);
    assert(spv_gs_buf_access(spv, nspv, binds, acc, 3) == 1);
    assert(acc[0] == (GS_ACC_WR_ATOMIC | GS_ACC_WR_PLAIN));
    assert(acc[1] == GS_ACC_WR_PLAIN);
    assert(acc[2] == 0);

    build_spv(3);
    assert(spv_gs_buf_access(spv, nspv, binds, acc, 3) == 1);
    assert(acc[0] == 0);
    assert(acc[1] == GS_ACC_RD_PLAIN);
    assert(acc[2] == 0);

    build_spv(4);
    assert(spv_gs_buf_access(spv, nspv, binds, acc, 3) == 0);
    assert(acc[0] == GS_ACC_ALL && acc[1] == GS_ACC_ALL && acc[2] == GS_ACC_ALL);

    build_spv(5);
    assert(spv_gs_buf_access(spv, nspv, binds, acc, 3) == 1);
    assert(acc[0] == GS_ACC_RD_PLAIN);
    assert(acc[1] == GS_ACC_WR_PLAIN);
    assert(acc[2] == 0);

    // Invalid SPIR-V falls back conservatively
    uint32_t bad[4] = {0, 0, 0, 0};
    assert(spv_gs_buf_access(bad, 4, binds, acc, 3) == 0);
    assert(acc[0] == GS_ACC_ALL && acc[1] == GS_ACC_ALL && acc[2] == GS_ACC_ALL);

    puts("gs batch helpers: all cases passed");
    return 0;
}
'''


@unittest.skipUnless(CC, 'host C compiler required')
class GeometrySplitBatch(unittest.TestCase):
    def test_range_hazards_and_write_set_coalescing(self):
        with tempfile.TemporaryDirectory(prefix='nx2a_gs_batch_') as tmp:
            src = Path(tmp) / 'harness.c'
            exe = Path(tmp) / 'harness'
            src.write_text(HARNESS, encoding='utf-8')
            build = subprocess.run(
                [CC, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror',
                 '-I', str(ROOT / 'nxnative/dm/android'),
                 str(src), str(ROOT / 'nxnative/dm/android/gfx_vk_gs_split.c'),
                 '-o', str(exe)],
                capture_output=True, text=True,
            )
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
            run = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            self.assertIn('all cases passed', run.stdout)


if __name__ == '__main__':
    unittest.main()
