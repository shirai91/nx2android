"""Bounds checks for sparse Vulkan buffer bindings and image transfers."""
from pathlib import Path

import sys
sys.path.insert(0, str(Path(__file__).resolve().parent))
import csrc  # noqa: E402
import shutil
import subprocess
import tempfile
import unittest


def function_source(source, name):
    start = source.index(f"static int {name}(")
    brace = source.index('{', start)
    depth = 0
    for end in range(brace, len(source)):
        if source[end] == '{':
            depth += 1
        elif source[end] == '}':
            depth -= 1
            if not depth:
                return source[start:end + 1]
    raise AssertionError(f"unterminated function {name}")


class SparseBufferRanges(unittest.TestCase):
    def test_callers_validate_the_extent_the_gpu_can_access(self):
        dm = Path(__file__).resolve().parents[1] / 'nxnative/dm/android'
        core = (dm / 'gfx_vk_core.c').read_text(encoding='utf-8')
        exec_src = csrc.unit(dm / 'gfx_vk_exec.c')

        self.assertIn('b < 16 && S.vbuf[b].size && nvn_sparse_address_pool(S.vbuf[b].address, 1) ? S.vbuf[b].size : 1', exec_src)
        self.assertIn('nvn_sparse_address_pool(d->ibuf, 1) ? index_bytes : 1', exec_src)
        self.assertEqual(exec_src.count('uint64_t index_bytes ='), 1)
        self.assertIn('vk_buf_at(d->ibuf, index_lookup, &ib, &io)', exec_src)
        self.assertIn('copy_buffer_span(&r, f, depth, &span)', exec_src)
        self.assertIn('nvn_sparse_address_pool(c->src, 1) ? span : 1', exec_src)
        self.assertIn('vk_buf_at(c->src, lookup, &b, &o)', exec_src)
        # main's bounds block logs a copy past the pool and still makes it: a regular pool keeps a 1-byte lookup, so only a sparse
        # source (which must map contiguously) is looked up over its whole span
        self.assertIn('uint64_t lookup = nvn_sparse_address_pool(c->src, 1) ? span : 1', exec_src)
        self.assertIn('logged, still made', exec_src)
        self.assertIn('vk_ubd_read(d->ibuf, raw_n, raw)', exec_src)
        self.assertIn('uint8_t *raw = malloc((size_t)raw_n)', exec_src)
        self.assertIn('free(raw);', exec_src)
        self.assertIn('if (raw_n > SIZE_MAX)', exec_src)
        self.assertNotIn('if (nq > QUAD_MAX) nq = QUAD_MAX', exec_src)
        self.assertIn('quad_indices(nq * 4, raw,', exec_src)
        self.assertIn('vk_ubd_read(c->src, span, raw)', exec_src)
        self.assertNotIn('(const uint8_t *)(uintptr_t)d->ibuf', exec_src)
        self.assertNotIn('(const uint8_t *)(uintptr_t)c->src', exec_src)
        self.assertIn('sub_gpu_wrote(dst, n)', core)

    def test_sparse_paths_keep_common_case_fast_and_bound_snapshots(self):
        dm = Path(__file__).resolve().parents[1] / 'nxnative/dm'
        nvn = (dm / 'gfx/nvn/hle_nvn.c').read_text(encoding='utf-8')
        tex = (dm / 'android/gfx_vk_tex.c').read_text(encoding='utf-8')
        exec_src = csrc.unit(dm / 'android/gfx_vk_exec.c')

        self.assertIn('static _Atomic int g_vp_count', nvn)
        self.assertIn('atomic_fetch_add_explicit(&g_vp_count, 1', nvn)
        self.assertIn('atomic_fetch_sub_explicit(&g_vp_count, 1', nvn)
        pool_lookup = nvn.split('const void *nvn_sparse_address_pool(', 1)[1].split('\n}', 1)[0]
        self.assertLess(pool_lookup.index('if (!vpool_any()) return NULL;'), pool_lookup.index('pthread_mutex_lock(&g_vp_mu)'))
        self.assertIn('(im->packaged && !im->gpu_w)', tex)
        self.assertIn('SPARSE_SBUF_COPY_CAP = 32 * 1024 * 1024', exec_src)
        self.assertLess(exec_src.index('if (size > SPARSE_SBUF_COPY_CAP)'), exec_src.index('vk_scratch(size, SB_ALIGN'))
        tex_view = (dm / 'android/gfx_vk_tex.c').read_text(encoding='utf-8').split('VkBufferView vk_tbuf_view(', 1)[1].split('\n}\n', 1)[0]
        self.assertLess(tex_view.index('if (!pl) {'), tex_view.index('nvn_hm_get(&g_tbuf_cache, &k)'))
        unpooled = tex_view.split('if (!pl) {', 1)[1].split('\n    tbkey k', 1)[0]
        self.assertIn('nvn_sparse_address_pool(addr, n)', unpooled)   # the whole copy, not one byte (the extent can run past the virtual pool)
        self.assertIn('if (storage) return vk_dummy_tbuf(storage)', unpooled)
        self.assertIn('vk_ubd_read(addr, n, p)', unpooled)
        self.assertIn('return v;   // the per-bind copy is not cached', unpooled)
        self.assertIn('return vk_dummy_tbuf(storage)', unpooled)
        self.assertNotIn('nvn_hm_put(&g_tbuf_cache', unpooled)
        self.assertIn('tbkey k = {addr, pl->serial,', tex_view)
        self.assertNotIn('pl ? pl->serial : 0', tex_view)

    @unittest.skipUnless(shutil.which('cc'), 'a host C compiler is required')
    def test_transfer_span_includes_row_and_image_strides(self):
        source = csrc.unit(Path(__file__).resolve().parents[1] / 'nxnative/dm/android/gfx_vk_exec.c')
        helpers = '\n'.join(function_source(source, name) for name in ('copy_span_bytes', 'copy_buffer_span'))
        harness = r'''
#include <assert.h>
#include <stdint.h>
typedef struct { uint32_t bw, bh, bpb; } vkfmt_t;
typedef struct {
    uint32_t bufferRowLength, bufferImageHeight;
    struct { uint32_t width, height, depth; } imageExtent;
} VkBufferImageCopy;
HELPERS
int main(void) {
    uint64_t span = 0;
    vkfmt_t rgba = {1, 1, 4};
    VkBufferImageCopy padded = {16, 4, {10, 3, 1}};
    assert(copy_buffer_span(&padded, &rgba, 2, &span) && span == 424);

    VkBufferImageCopy tight = {0, 0, {10, 3, 1}};
    assert(copy_buffer_span(&tight, &rgba, 1, &span) && span == 120);

    vkfmt_t bc = {4, 4, 16};
    VkBufferImageCopy blocks = {12, 8, {7, 5, 1}};
    assert(copy_buffer_span(&blocks, &bc, 2, &span) && span == 176);

    VkBufferImageCopy short_row = {4, 4, {10, 3, 1}};
    assert(!copy_buffer_span(&short_row, &rgba, 1, &span));
    VkBufferImageCopy short_image = {16, 2, {10, 3, 1}};
    assert(!copy_buffer_span(&short_image, &rgba, 2, &span));

    vkfmt_t huge = {1, 1, UINT32_MAX};
    VkBufferImageCopy overflow = {UINT32_MAX, UINT32_MAX, {UINT32_MAX, UINT32_MAX, 1}};
    assert(!copy_buffer_span(&overflow, &huge, UINT32_MAX, &span));
}
'''.replace('HELPERS', helpers)
        with tempfile.TemporaryDirectory(prefix='nx2a-sparse-buffer-ranges-') as tmp:
            c, exe = Path(tmp) / 'check.c', Path(tmp) / 'check'
            c.write_text(harness, encoding='utf-8')
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', str(c), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=15)

    @unittest.skipUnless(shutil.which('cc'), 'a host C compiler is required')
    def test_a_source_inside_a_block_is_copied_from_aligned_memory(self):
        source = csrc.unit(Path(__file__).resolve().parents[1] / 'nxnative/dm/android/gfx_vk_exec.c')
        harness = r'''
#include <assert.h>
#include <stdint.h>
typedef int VkCommandBuffer, VkBuffer; typedef uint64_t VkDeviceSize;
typedef struct { uint32_t bw, bh, bpb; } vkfmt_t;
typedef struct { VkDeviceSize srcOffset, dstOffset, size; } VkBufferCopy;
static int mapped = 1, copies, barriers, reds;
#define VKRED_ONCE(id, ...) (reds++)
static VkDeviceSize used, room; static VkBufferCopy last;
static int vk_buf_at(uint64_t a, uint64_t n, VkBuffer *b, VkDeviceSize *o) { (void)n; if (!mapped) return 0; *b = 7; *o = a - 0x1000; return 1; }
static void *vk_scratch(VkDeviceSize n, VkDeviceSize al, VkBuffer *b, VkDeviceSize *o) { *b = 9; *o = (used + al - 1) & ~(al - 1); room = *o + n; return 0; }
static void vkCmdCopyBuffer(VkCommandBuffer cb, VkBuffer s, VkBuffer d, uint32_t n, const VkBufferCopy *c) { (void)cb; assert(s == 7 && d == 9 && n == 1); last = *c; copies++; }
static void vk_img_barrier_all(VkCommandBuffer cb) { (void)cb; assert(copies == barriers + 1); barriers++; }
HELPER
static int run(uint32_t bpb, uint64_t at, uint64_t span, VkBuffer *b, VkDeviceSize *o) {
    vkfmt_t f = {4, 4, bpb}; *b = 7; *o = at; return b2t_align(1, &f, 0x1000 + at, span, b, o);
}
int main(void) {
    VkBuffer b; VkDeviceSize o;
    assert(!run(8, 24, 64, &b, &o) && b == 7 && o == 24 && !copies);     // BC1 8 bytes past a multiple of 16: whole blocks, untouched
    assert(!run(16, 32, 64, &b, &o) && b == 7 && o == 32 && !copies);    // BC7, aligned
    assert(!run(0, 3, 64, &b, &o) && !copies);                           // no block size
    used = 5;
    assert(run(16, 24, 64, &b, &o) && b == 9 && o % 16 == 0 && copies == 1 && barriers == 1);   // BC7 half a block off
    assert(last.srcOffset == 24 && last.dstOffset == o && last.size == 64 && o + 64 <= room);
    used = 16;
    assert(run(12, 16, 120, &b, &o) && o % 12 == 0 && o >= 16 && o + 120 <= room && last.dstOffset == o);   // no power of two
    mapped = 0; copies = 0;
    assert(!run(16, 32, 64, &b, &o) && !copies && !reds);                // aligned: nothing to say
    assert(!run(16, 24, 64, &b, &o) && b == 7 && o == 24 && !copies && reds == 1);    // not in one buffer: as before, and logged
}
'''.replace('HELPER', function_source(source, 'b2t_align'))
        with tempfile.TemporaryDirectory(prefix='nx2a-copy-align-') as tmp:
            c, exe = Path(tmp) / 'check.c', Path(tmp) / 'check'
            c.write_text(harness, encoding='utf-8')
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', str(c), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=15)
        body = source.split('static void copy_b2t(', 1)[1].split('\n}\n', 1)[0]
        self.assertLess(body.index('b2t_align(cb, f, c->src, span, &b, &r.bufferOffset)'), body.index('vkCmdCopyBufferToImage(cb, b, im->img'))


if __name__ == '__main__':
    unittest.main()
