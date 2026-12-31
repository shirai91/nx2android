"""Descriptor collection rejects a full image array before writing past it."""
from pathlib import Path
import os
import re
import subprocess
import tempfile
import unittest

import host_cc
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import csrc  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]


def between(text, start, end):
    at = text.index(start)
    return text[at:text.index(end, at)]


@unittest.skipUnless(host_cc.posix(), 'a POSIX host C compiler is required')
class DescriptorCapacity(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        source = csrc.unit((ROOT / 'nxnative/dm/android/gfx_vk_exec.c'))
        header = (ROOT / 'nxnative/dm/android/gfx_vk.h').read_text(encoding='utf-8')
        stage = source[source.index('static VkDescriptorSet stage_set('):]
        ubo_sampler_merge = csrc.function(source, 'static int ubo_sampler_merge(')
        ubo_tex_raw = csrc.function(source, 'static uint32_t ubo_tex_raw(')
        declarations = next(line for line in stage.splitlines()
                            if line.strip().startswith('VkWriteDescriptorSet w[96];'))
        capacity = re.search(r'VkDescriptorImageInfo ii\[([^\]]+)\]', declarations).group(1)   # stage_set's image capacity
        cases = between(stage, '        case RK_TEX: case RK_TEX_UBO:',
                        '        case RK_TBUF: case RK_TBUF_UBO:')
        fallback = between(stage, '        default: {   // unknown:',
                           '        wr->pBufferInfo = &bi[nw];')
        # The fallback slice includes the switch's closing brace.
        code = r'''
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <assert.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nxnative/dm/gfx/nvn/nvn_obj.h"
#define VKLOG(...) ((void)0)
''' + between(header, 'enum { RK_SUPPORT', '_Static_assert(sizeof(dmsv_bind)') + r'''
static struct { uint64_t tex[6][256], img[6][32], samp[6][32], tex_sseq[6][256]; } S;
static uint64_t g_tex_sseq, g_num_um, g_num_im;
// GCC: the harness keeps the address of stage_set's scratch array to check the writes into it, and reads it only while that call runs
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic ignored "-Wdangling-pointer"
#endif
static VkDescriptorImageInfo *images;
static uint32_t image_capacity, prefix;
static int expect_reject, rejected;
static jmp_buf rejected_jump;
#define CAP (''' + capacity + r''')   // entries in stage_set's ii
static void untouched_tail(void) {
    const unsigned char *p = (const unsigned char *)(images + prefix);
    for (size_t i = 0; i < (image_capacity - prefix) * sizeof *images; i++) assert(p[i] == 0xa5);
}
static VkBufferView *views; static uint32_t view_capacity, vprefix; static int view_mode;
static void untouched_view_tail(void) {
    const unsigned char *p = (const unsigned char *)(views + vprefix);
    for (size_t i = 0; i < (view_capacity - vprefix) * sizeof *views; i++) assert(p[i] == 0xa5);
}
static void die(const char *fmt, ...) {
    assert(expect_reject && strstr(fmt, "capacity"));
    if (view_mode) untouched_view_tail(); else untouched_tail();  // A refused binding must not partially fill the remaining entries.
    rejected = 1; longjmp(rejected_jump, 1);
}
static uint64_t vk_tex_slot_handle(const uint64_t *t, const uint64_t *i, unsigned n) {
    (void)t; (void)i; (void)n; return 11;
}
static uint32_t ubo_word(int st, int r, int o) { (void)st; (void)r; (void)o; return 11; }
static int g_x_arrayover;   // DM_VK_ARRAY_OVER: off here, array_over_check is never reached
#define array_over_check(st, s, b) ((void)0)
// The texture table path (gfx_vk_exec_descriptors.inc): ubo_table reads no table in one piece here, so the table memo is never reached and tables read word by word
enum { TBL_MAX = 1024, MEMO_TBL = 16, TM_SLOTS = 1 };
static int ubo_table(int st, const dmsv_bind *b, int cnt, uint32_t *w) { (void)st; (void)b; (void)cnt; (void)w; return 0; }
static int g_tblmemo, g_tracing, g_fb_redirect, g_var_now, g_coll_st = -1, g_x_listpasses, g_order_keep, g_x_setverify;
static uint64_t g_x_logfs, g_tvc_hit, g_tm_hit, g_tm_bad, g_set_epoch = 1, g_tm_epoch, g_tex_gen, g_samp_gen; static long long g_td_off = -1, g_watch_off = -1; static uint32_t g_tm_used;
static int fb_copy_on(void) { return 0; }
typedef struct { uint64_t stamp; int nums; } tm_ent;
static tm_ent g_tm[TM_SLOTS]; static uint16_t g_tm_last[1];
static void tm_samp(int st, const dmsv_bind *b, int *sid, uint64_t *seq) { (void)st; (void)b; *sid = 0; *seq = 0; abort(); }
static unsigned tm_li(const void *s, int bi, int st) { (void)s; (void)bi; (void)st; abort(); }
static uint64_t fnv(uint64_t h, const void *p, size_t n) { (void)h; (void)p; (void)n; abort(); }
static tm_ent *tm_match(tm_ent *e, const void *s, int bi, int st, int cnt, const uint32_t *tw, uint64_t tg, uint64_t sg, int sid, uint64_t sseq) {
    (void)e; (void)s; (void)bi; (void)st; (void)cnt; (void)tw; (void)tg; (void)sg; (void)sid; (void)sseq; abort(); }
static tm_ent *tm_find(uint64_t h, const void *s, int bi, int st, int cnt, const uint32_t *tw, uint64_t tg, uint64_t sg, int sid, uint64_t sseq) {
    (void)h; (void)s; (void)bi; (void)st; (void)cnt; (void)tw; (void)tg; (void)sg; (void)sid; (void)sseq; abort(); }
static const VkDescriptorImageInfo *tm_ii(const tm_ent *e) { (void)e; abort(); }
static uint64_t tm_put(uint64_t h, const void *s, int bi, int st, int cnt, const uint32_t *tw, const VkDescriptorImageInfo *ii, int nums, uint64_t tg, uint64_t sg, int sid, uint64_t sseq) {
    (void)h; (void)s; (void)bi; (void)st; (void)cnt; (void)tw; (void)ii; (void)nums; (void)tg; (void)sg; (void)sid; (void)sseq; abort(); }
''' + ubo_sampler_merge + ubo_tex_raw + r'''
static uint64_t mem_handle(uint64_t h) { return h; }
static uint64_t c2_handle(int st, int o) { (void)st; (void)o; return 11; }
static int tex_desc_for(int st, const dmsv_bind *b, uint64_t h, VkDescriptorImageInfo *d, int storage) {
    (void)st; (void)b; (void)h;
    assert(d >= images && d < images + image_capacity);
    *d = (VkDescriptorImageInfo){storage ? VK_NULL_HANDLE : (VkSampler)(uintptr_t)2,
                               (VkImageView)(uintptr_t)9, VK_IMAGE_LAYOUT_GENERAL};
    return 0;
}
static VkSampler vk_dummy_sampler(void) { return (VkSampler)(uintptr_t)2; }
static VkSampler vk_samp_by_id(int id) { (void)id; return VK_NULL_HANDLE; }
static int vk_tex_by_id(int id, const view_t **v, const tex_t **t) {
    (void)id; (void)v; (void)t; return 0;
}
static int view_num(const tex_t *t, const view_t *v) { (void)t; (void)v; return 0; }
static VkImageView vk_dummy_view(int dim, int arr, int ms, int storage, int num) {
    (void)dim; (void)arr; (void)ms; (void)storage; (void)num; return (VkImageView)(uintptr_t)9;
}
static VkBuffer vk_zero_buffer(void) { return VK_NULL_HANDLE; }
static VkBufferView vk_dummy_tbuf(int storage) { (void)storage; return VK_NULL_HANDLE; }
static VkBufferView vk_tbuf_view(const tex_t *t, int storage) { (void)t; (void)storage; return VK_NULL_HANDLE; }
static void collect(dmsv_bind *bindings, int nbind, uint32_t want_count, VkDescriptorType want_type) {
''' + declarations + r'''
    (void)bi; (void)bv;
    const void *s = NULL; int nmt = 0; uint8_t mti[MEMO_TBL]; uint64_t mts[MEMO_TBL]; (void)mti; (void)mts; memset(wst, 0, sizeof wst);   // stage_set's shader and its tables' stamps (no table memo here; stage_set zeroes a write's stamp as it starts it)
    memset(ii, 0xa5, sizeof ii); images = ii; image_capacity = sizeof ii / sizeof *ii; view_mode = 0;
    int st = 0, dynslots = 0;
    for (int i = 0; i < nbind && nw < 96; i++) {
        const dmsv_bind *b = bindings + i;
        VkWriteDescriptorSet *wr = &w[nw]; memset(wr, 0, sizeof *wr); wr->descriptorCount = 1;
        switch (b->kind) {
''' + cases + fallback + r'''
        abort();  // Every image case continues; buffer cases are outside this fixture.
    }
    assert(!expect_reject);
    assert(nw == (uint32_t)nbind && nii == prefix + want_count);
    const VkWriteDescriptorSet *last = &w[nw - 1];
    assert(last->descriptorCount == want_count && last->descriptorType == want_type);
    assert(last->pImageInfo == ii + prefix);
    for (uint32_t i = 0; i < want_count; i++) {
        const VkDescriptorImageInfo *d = &last->pImageInfo[i];
        if (want_type == VK_DESCRIPTOR_TYPE_SAMPLER) {
            assert(d->sampler == (VkSampler)(uintptr_t)2 && d->imageView == VK_NULL_HANDLE);
        } else {
            assert(d->imageView == (VkImageView)(uintptr_t)9 && d->imageLayout == VK_IMAGE_LAYOUT_GENERAL);
            assert(d->sampler == (want_type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER ? (VkSampler)(uintptr_t)2 : VK_NULL_HANDLE));
        }
    }
    prefix = nii; untouched_tail();
}
static void run(int kind, int desc, unsigned count, unsigned before, int refuse,
                unsigned want_count, VkDescriptorType want_type) {
    dmsv_bind b[96]; int n = 0;
    for (unsigned left = before; left;) {
        unsigned take = left > 32 ? 32 : left;
        assert(n < 95);
        b[n++] = (dmsv_bind){.kind=RK_TEX_C2A, .desc=RD_SAMPLED, .count=(uint16_t)take, .off=-1};
        left -= take;
    }
    b[n++] = (dmsv_bind){.kind=(uint8_t)kind, .desc=(uint8_t)desc, .count=(uint16_t)count, .off=-1};
    prefix = before; expect_reject = refuse; rejected = 0;
    if (!setjmp(rejected_jump)) collect(b, n, want_count, want_type);
    assert(rejected == refuse);
}
static void collect_tbuf(dmsv_bind *bindings, int nbind, uint32_t want_count) {
''' + declarations + r'''
    (void)bi;
    const void *s = NULL; int nmt = 0; uint8_t mti[MEMO_TBL]; uint64_t mts[MEMO_TBL]; (void)mti; (void)mts; memset(wst, 0, sizeof wst);   // as in collect
    memset(bv, 0xa5, sizeof bv); views = bv; view_capacity = sizeof bv / sizeof *bv; view_mode = 1;
    int st = 0, dynslots = 0;
    for (int i = 0; i < nbind && nw < 96; i++) {
        const dmsv_bind *b = bindings + i;
        VkWriteDescriptorSet *wr = &w[nw]; memset(wr, 0, sizeof *wr); wr->descriptorCount = 1;
        switch (b->kind) {
''' + cases + r'''
        default: abort(); }
    }
    assert(!expect_reject);
    assert(nw == (uint32_t)nbind && nbv == vprefix + want_count);
    const VkWriteDescriptorSet *last = &w[nw - 1];
    assert(last->descriptorCount == want_count && last->descriptorType == VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER);
    assert(last->pTexelBufferView == bv + vprefix);
    vprefix = nbv; untouched_view_tail();
}
static void run_tbuf(unsigned count, unsigned before, int refuse, unsigned want_count) {
    dmsv_bind b[96]; int n = 0;
    for (unsigned left = before; left;) {
        unsigned take = left > 32 ? 32 : left;
        b[n++] = (dmsv_bind){.kind=RK_TEXD, .desc=RD_TBUF, .count=(uint16_t)take, .off=-1};
        left -= take;
    }
    b[n++] = (dmsv_bind){.kind=RK_TEXD, .desc=RD_TBUF, .count=(uint16_t)count, .off=-1};
    vprefix = before; expect_reject = refuse; rejected = 0;
    if (!setjmp(rejected_jump)) collect_tbuf(b, n, want_count);
    assert(rejected == refuse);
}
int main(int argc, char **argv) {
    assert(argc == 2);
    int mode = atoi(argv[1]);
    int kinds[] = {RK_TEX, RK_TEX_UBO, RK_TEX_C2A, RK_TEXD, RK_SAMPD, RK_IMG, RK_IMG_UBO, RK_UNKNOWN, RK_UNKNOWN};
    int descs[] = {RD_SAMPLED, RD_SAMPLED, RD_SAMPLED, RD_IMAGE, RD_SAMPLER, RD_STORAGE, RD_STORAGE, RD_SAMPLED, RD_STORAGE};
    VkDescriptorType types[] = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLER,
        VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
        VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE};
    for (int i = 0; i < 9; i++) {
        int scalar = i == 5 || i == 6;
        if (mode == 0) { // Exact boundary and non-full arrays preserve their full contents.
            run(kinds[i], descs[i], scalar ? 1 : 32, scalar ? CAP - 1 : CAP - 32, 0, scalar ? 1 : 32, types[i]);
            run(kinds[i], descs[i], 1, 0, 0, 1, types[i]);
            if (!scalar) run(kinds[i], descs[i], 0, CAP - 32, 0, 32, types[i]);
        } else if (mode == 1 && i < 3) { // No count-to-one truncation, including implicit count 32.
            run(kinds[i], descs[i], 2, CAP - 1, 1, 0, types[i]);
            run(kinds[i], descs[i], 0, CAP - 1, 1, 0, types[i]);
            run(kinds[i], descs[i], 1, CAP, 1, 0, types[i]);
            run(kinds[i], descs[i], 65535, 0, 1, 0, types[i]);
        } else if (mode == 2 && scalar) run(kinds[i], descs[i], 1, CAP, 1, 0, types[i]);
        else if (mode == 3 && i >= 7) {
            run(kinds[i], descs[i], 2, CAP - 1, 1, 0, types[i]);
            run(kinds[i], descs[i], 65535, 0, 1, 0, types[i]);
        } else if (mode == 4 && (i == 3 || i == 4)) {
            run(kinds[i], descs[i], 32, CAP - 31, 1, 0, types[i]);
            run(kinds[i], descs[i], 33, 0, 1, 0, types[i]);
        }
    }
    if (mode == 5) { // The texel buffer array: 32 fit (and exactly fill bv), 33 and a full bv are refused.
        run_tbuf(32, 0, 0, 32);
        run_tbuf(32, 96, 0, 32);
        run_tbuf(33, 0, 1, 0);
        run_tbuf(1, 128, 1, 0);
    }
    return 0;
}
'''
        cls.tmp = tempfile.TemporaryDirectory(prefix='nx2a_descriptor_capacity_')
        cls.addClassCleanup(cls.tmp.cleanup)
        src = Path(cls.tmp.name) / 'test.c'
        cls.exe = Path(cls.tmp.name) / 'test'
        src.write_text(code, encoding='utf-8')
        flags = ['-fsanitize=address,undefined', '-fno-omit-frame-pointer'] if os.getenv('NX2A_TEST_SANITIZE') else []
        subprocess.run(['cc', '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror', *flags,
                        '-I', str(ROOT), '-I', str(ROOT / 'nxnative/dm/gfx/nvn/include'),
                        '-I', str(ROOT / 'nxnative/dm/third_party/vulkan-headers/include'),
                        str(src), '-o', str(cls.exe)], check=True, capture_output=True, text=True)

    def run_case(self, case):
        result = subprocess.run([str(self.exe), str(case)], capture_output=True, text=True,
                                env={**os.environ, 'DM_VK_UBO_SAMPLER_MERGE': '0'})
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_valid_counts_and_exact_capacity_preserve_descriptors(self):
        self.run_case(0)

    def test_sampled_arrays_reject_before_writing_or_truncating(self):
        self.run_case(1)

    def test_scalar_storage_images_reject_when_full(self):
        self.run_case(2)

    def test_fallback_arrays_reject_without_partial_writes(self):
        self.run_case(3)

    def test_dynamic_arrays_keep_count_and_capacity_limits(self):
        self.run_case(4)

    def test_texel_buffer_array_keeps_count_and_capacity_limits(self):
        self.run_case(5)


if __name__ == '__main__':
    unittest.main()
