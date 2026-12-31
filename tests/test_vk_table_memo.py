"""The texture table memo (gfx_vk_exec_descriptors.inc, DM_VK_TABLE_SETMEMO): a table found again in a submission takes its descriptors from the
memo with no lookup, and a texture or sampler registered again in between (g_tex_gen, g_samp_gen: gfx_vk_tex.c) makes the next draw look every entry
up again. Off (the default), every entry is read by ubo_word and looked up, as before the memo.
"""
from pathlib import Path
import os
import subprocess
import sys
import tempfile
import unittest

import host_cc

sys.path.insert(0, str(Path(__file__).resolve().parent))
import csrc  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]


@unittest.skipUnless(host_cc.posix(), 'a POSIX host C compiler is required')
class TableMemo(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        source = csrc.unit(ROOT / 'nxnative/dm/android/gfx_vk_exec.c')
        header = csrc.read('nxnative/dm/android/gfx_vk.h')
        stage = source[csrc._find(source, 'static VkDescriptorSet stage_set(', 0, 'gfx_vk_exec.c'):]
        declarations = next(line for line in stage.splitlines() if line.strip().startswith('VkWriteDescriptorSet w[96];'))
        memo = csrc.between(source, 'enum { TM_SLOTS', '// Static descriptor content only', 'gfx_vk_exec.c')
        case = csrc.between(stage, '        case RK_TEX: case RK_TEX_UBO: case RK_TEX_C2A: {', '        case RK_TEXD: case RK_SAMPD: {', 'stage_set')
        code = r'''
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define VKLOG(...) ((void)0)
''' + csrc.between(header, 'enum { RK_SUPPORT', '_Static_assert(sizeof(dmsv_bind)', 'gfx_vk.h') + r'''
static struct { uint64_t tex[6][256], img[6][32], samp[6][128], tex_sseq[6][256], samp_sseq[6][128]; } S;
static uint64_t g_tex_sseq, g_num_um, g_num_im, g_set_epoch = 1, g_tex_gen = 1, g_samp_gen = 1, g_x_logfs, g_tvc_hit;
static int g_tblmemo, g_tracing, g_fb_redirect, g_var_now, g_coll_st = -1, g_x_listpasses, g_order_keep, g_x_setverify, g_x_arrayover, g_samp_snap = 1;
static int g_pool_tex_base, g_pool_samp_base; static long long g_td_off = -1, g_watch_off = -1;
static void die(const char *m) { fprintf(stderr, "%s\n", m); abort(); }
static int fb_copy_on(void) { return 0; }
#define array_over_check(st, s, b) ((void)0)
uint64_t mtl_samp_seq(void) { return 0; }
static uint64_t mem_handle(uint64_t h) { return h; }
static uint64_t vk_tex_slot_handle(const uint64_t *t, const uint64_t *i, unsigned n) { (void)t; (void)i; (void)n; abort(); }
static uint64_t c2_handle(int st, int o) { (void)st; (void)o; abort(); }
static uint32_t ubo_tex_raw(int st, const dmsv_bind *b) { (void)st; (void)b; abort(); }
''' + csrc.function(source, 'static inline uint64_t fnv(', 'gfx_vk_exec.c') + r'''// The game's table: the texture handle of each entry (gfx_vk_exec_descriptors.inc ubo_table, one read; ubo_word, a word at a time)
enum { N = 8, TBL_MAX = 1024, MEMO_TBL = 16 };
static uint32_t table[N]; static int lookups, word_reads;
static int ubo_table(int st, const dmsv_bind *b, int cnt, uint32_t *w) { (void)st; (void)b; assert(cnt == N); memcpy(w, table, sizeof table); return 1; }
static uint32_t ubo_word(int st, int reg, int off) { (void)st; (void)reg; assert(reg == 3 && off >= 0x40 && (off - 0x40) % 8 == 0 && (off - 0x40) / 8 < N); word_reads++; return table[(off - 0x40) / 8]; }
// A lookup: its view names the handle and the texture generation, its sampler the sampler generation
static int tex_desc_for(int st, const dmsv_bind *b, uint64_t h, VkDescriptorImageInfo *d, int storage) {
    (void)st; (void)b; (void)storage; lookups++;
    *d = (VkDescriptorImageInfo){(VkSampler)(uintptr_t)(0x100 + g_samp_gen), (VkImageView)(uintptr_t)(h << 16 | g_tex_gen), VK_IMAGE_LAYOUT_GENERAL};
    return 0;
}
''' + memo + r'''
static uint64_t stamp;   // the table's memo stamp in the last collection (0: none)
static const VkDescriptorImageInfo *collect(void) {
    dmsv_bind bind = {.kind = RK_TEX_UBO, .desc = RD_SAMPLED, .count = N, .reg = 3, .samp = RS_NONE, .off = 0x40};
''' + declarations + r'''
    (void)bi; (void)bv; (void)nbv;
    static int shader; const void *s = &shader; int st = 1, dynslots = 0; (void)dynslots;
    int nmt = 0; uint8_t mti[MEMO_TBL]; uint64_t mts[MEMO_TBL]; (void)mti; (void)mts;
    lookups = word_reads = 0;
    for (int i = 0; i < 1 && nw < 96; i++) {
        const dmsv_bind *b = &bind;
        VkWriteDescriptorSet *wr = &w[nw]; memset(wr, 0, sizeof *wr); wst[nw] = 0; wr->descriptorCount = 1;
        switch (b->kind) {
''' + case + r'''
        default: abort(); }
    }
    assert(nw == 1 && w[0].descriptorCount == N && w[0].descriptorType == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER);
    stamp = wst[0];
    static VkDescriptorImageInfo out[N]; memcpy(out, w[0].pImageInfo, sizeof out); return out;
}
static void expect(const VkDescriptorImageInfo *d) {   // every entry as a lookup now gives it
    for (int k = 0; k < N; k++) {
        assert(d[k].imageView == (VkImageView)(uintptr_t)((uint64_t)table[k] << 16 | g_tex_gen));
        assert(d[k].sampler == (VkSampler)(uintptr_t)(0x100 + g_samp_gen));
    }
}
int main(int argc, char **argv) {
    assert(argc == 2); int mode = atoi(argv[1]);
    uint32_t init[N] = {5, 5, 7, 7, 7, 9, 9, 9}; memcpy(table, init, sizeof table);   // three runs of one handle (Hogwarts Legacy's filler entries)
    if (mode == 0) {   // off: each entry read and looked up, nothing kept
        g_tblmemo = 0;
        for (int r = 0; r < 2; r++) { expect(collect()); assert(lookups == N && word_reads == N && !stamp); }
        assert(!g_tm_hit && !g_tm_miss);
        return 0;
    }
    g_tblmemo = 1;
    expect(collect()); assert(lookups == 3 && !word_reads && stamp && g_tm_miss == 1 && !g_tm_hit);   // the first: filled (a repeat takes the entry before)
    uint64_t first = stamp;
    expect(collect()); assert(!lookups && stamp == first && g_tm_hit == 1 && g_tm_miss == 1);   // the same table again: a hit, no lookup
    if (mode == 1) {   // a texture ID registered again (gfx_vk_tex.c: g_tex_gen++): looked up again, with the new view
        g_tex_gen++;
        expect(collect()); assert(lookups == 3 && stamp && stamp != first && g_tm_miss == 2);
        uint64_t second = stamp;
        expect(collect()); assert(!lookups && stamp == second && g_tm_hit == 2);
    } else if (mode == 2) {   // a sampler ID registered with other parameters (g_samp_gen): looked up again, with the new sampler
        __atomic_fetch_add(&g_samp_gen, 1, __ATOMIC_RELEASE);
        expect(collect()); assert(lookups == 3 && stamp != first && g_tm_miss == 2);
    } else if (mode == 3) {   // another word in the table, then another submission: each a miss
        table[4] = 11;
        expect(collect()); assert(lookups == 4 && stamp != first && g_tm_miss == 2);
        g_set_epoch++;
        expect(collect()); assert(lookups == 4 && g_tm_miss == 3 && g_tm_used == tm_bytes(N));   // (the arena starts again)
        table[4] = 7; expect(collect()); assert(lookups == 3 && g_tm_miss == 4);   // the first submission's entry is not found
    }
    return 0;
}
'''
        cls.tmp = tempfile.TemporaryDirectory(prefix='nx2a_table_memo_')
        cls.addClassCleanup(cls.tmp.cleanup)
        src = Path(cls.tmp.name) / 'test.c'
        cls.exe = Path(cls.tmp.name) / 'test'
        src.write_text(code, encoding='utf-8')
        flags = ['-fsanitize=address,undefined', '-fno-omit-frame-pointer'] if os.getenv('NX2A_TEST_SANITIZE') else []
        r = subprocess.run(['cc', '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Wno-unused-variable', *flags,
                            '-I', str(ROOT / 'nxnative/dm/third_party/vulkan-headers/include'), str(src), '-o', str(cls.exe)],
                           capture_output=True, text=True)
        if r.returncode: raise AssertionError(r.stderr[-4000:])

    def run_case(self, case):
        r = subprocess.run([str(self.exe), str(case)], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)

    def test_off_reads_and_looks_up_every_entry(self):
        self.run_case(0)

    def test_hit_then_miss_after_a_texture_registered_again(self):
        self.run_case(1)

    def test_miss_after_a_sampler_registered_again(self):
        self.run_case(2)

    def test_miss_on_another_word_or_submission(self):
        self.run_case(3)


if __name__ == '__main__':
    unittest.main()
