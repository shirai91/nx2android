"""A block-compressed image drawn into through an uncompressed view (DM_VK_BC_DRAW): gfx_vk_tex.c bc_standin_ok decides whether
it takes a stand-in in blocks (only 3D images by default when on, every one with 2, never where the image's levels exceed the
stand-in's own chain), and gfx_vk_exec.c copies the level and layers a pass draws from the image into the stand-in before the
pass (bc_fill) and back after it (bc_draw_back), each through a buffer. Where the device lacks the BC format (the image holds
CPU-decoded texels) the stand-in is seeded once from guest memory and its blocks are decoded into the image (bc_decode_back)."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import csrc  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]


def between(text, a, b):
    i = text.index(a); return text[i:text.index(b, i)]


HEAD = r'''
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct tex_stub tex_t;
@FMT@
@IMG@
__attribute__((unused)) static const vkfmt_t F_BC4 = {.vk = VK_FORMAT_BC4_UNORM_BLOCK, .bpb = 8, .bw = 4, .bh = 4, .compressed = 1}, F_BC7 = {.vk = VK_FORMAT_BC7_UNORM_BLOCK, .bpb = 16, .bw = 4, .bh = 4, .compressed = 1},
                     F_U16 = {.vk = VK_FORMAT_R16G16B16A16_UINT, .bpb = 8}, F_U32 = {.vk = VK_FORMAT_R32G32B32A32_UINT, .bpb = 16},
                     // BC the device lacks, decoded on the CPU (gfx_vk_tex.c bc_target): BC4 into R8, BC6H and BC7; and a compressed format the host also converts
                     F_BC4D = {.vk = VK_FORMAT_R8_UNORM, .bpb = 8, .bw = 4, .bh = 4, .dec = 5, .dbpp = 1}, F_BC6D = {.vk = VK_FORMAT_R16G16B16A16_SFLOAT, .bpb = 16, .bw = 4, .bh = 4, .dec = 9, .dbpp = 8},
                     F_BC7D = {.vk = VK_FORMAT_R8G8B8A8_UNORM, .bpb = 16, .bw = 4, .bh = 4, .dec = 11, .dbpp = 4}, F_BC1C = {.vk = VK_FORMAT_ASTC_4x4_UNORM_BLOCK, .bpb = 8, .bw = 4, .bh = 4, .compressed = 1, .dec = 2, .dbpp = 4};
'''

COPIES = HEAD + r'''
@PATT@
static const vkfmt_t *vk_fmt(int f) { return f == 0x49 ? &F_BC4 : f == 0x4a ? &F_BC4D : f == 0x2c ? &F_U16 : NULL; }
static int seeds, seed_ret = 1; static int vk_bc_seed(VkCommandBuffer cb, vkimg_t *d) { (void)cb; assert(d->bc_of); seeds++; return seed_ret; }
static VkBufferImageCopy dec_rd, dec_rp; static VkDeviceSize dec_bytes; static int decodes, decode_ok = 1;
static int bc_decode_back(VkCommandBuffer cb, vkimg_t *d, vkimg_t *p, const vkfmt_t *pf, VkBufferImageCopy rd, VkBufferImageCopy rp, VkDeviceSize bytes) {
    (void)cb; assert(d->bc_of == p && pf->dec == 5); dec_rd = rd; dec_rp = rp; dec_bytes = bytes; decodes++; return decode_ok; }
static VkDeviceSize scratch_n; static int prepared, barriers;
static void *vk_scratch(VkDeviceSize n, VkDeviceSize align, VkBuffer *buf, VkDeviceSize *off) { static char mem[8]; (void)align; scratch_n = n; *buf = (VkBuffer)(uintptr_t)7; *off = 4096; return mem; }
static VkCommandBuffer vk_cmd(void) { return (VkCommandBuffer)(uintptr_t)1; }
static void vk_tex_prepare(VkCommandBuffer cb, vkimg_t *im) { (void)cb; (void)im; prepared++; }
static void vk_img_barrier_all(VkCommandBuffer cb) { (void)cb; barriers++; }
static VkBufferImageCopy out_r, in_r; static VkImage out_img, in_img; static int order;
static void vkCmdCopyImageToBuffer(VkCommandBuffer cb, VkImage i, VkImageLayout l, VkBuffer b, uint32_t n, const VkBufferImageCopy *r) { (void)cb; (void)l; assert(n == 1 && b == (VkBuffer)(uintptr_t)7 && order++ == 0); out_r = *r; out_img = i; }
static void vkCmdCopyBufferToImage(VkCommandBuffer cb, VkBuffer b, VkImage i, VkImageLayout l, uint32_t n, const VkBufferImageCopy *r) { (void)cb; (void)l; assert(n == 1 && b == (VkBuffer)(uintptr_t)7 && order++ == 1 && barriers >= 2); in_r = *r; in_img = i; }
@FN@
int main(void) {
    // Breath of the Wild's noise: 32x32x32 BC4 with 6 levels, level 1's depth slice 5 through an RGBA16UI view
    vkimg_t p = {.img = (VkImage)(uintptr_t)11, .w = 32, .h = 32, .d = 32, .layers = 1, .levels = 6, .vtype = VK_IMAGE_VIEW_TYPE_3D, .nvn_format = 0x49, .layout = VK_IMAGE_LAYOUT_GENERAL};
    vkimg_t d = {.img = (VkImage)(uintptr_t)12, .w = 8, .h = 8, .d = 32, .layers = 1, .levels = 6, .vtype = VK_IMAGE_VIEW_TYPE_3D, .nvn_format = 0x2c, .bc_of = &p};
    P_att[0].im = &d; P_att[0].bc_lv = 1; P_att[0].bc_ly = 5; P_att[0].bc_nly = 1;
    bc_draw_back();
    assert(order == 2 && prepared == 1 && out_img == d.img && in_img == p.img && p.gpu_w == 1 && scratch_n == 4 * 4 * 8);
    assert(out_r.bufferOffset == 4096 && out_r.imageSubresource.mipLevel == 1 && out_r.imageSubresource.baseArrayLayer == 0 && out_r.imageSubresource.layerCount == 1);
    assert(out_r.imageOffset.z == 5 && out_r.imageExtent.width == 4 && out_r.imageExtent.height == 4 && out_r.imageExtent.depth == 1);
    assert(in_r.bufferOffset == 4096 && in_r.imageSubresource.mipLevel == 1 && in_r.imageOffset.z == 5 && in_r.imageExtent.width == 16 && in_r.imageExtent.height == 16 && in_r.imageExtent.depth == 1);
    // the fill before the pass: the same region the other way, image → buffer → stand-in
    order = 0; barriers = 0; bc_fill(&d, 1, 5, 1);
    assert(order == 2 && out_img == p.img && in_img == d.img && scratch_n == 4 * 4 * 8);
    assert(out_r.imageSubresource.mipLevel == 1 && out_r.imageOffset.z == 5 && out_r.imageExtent.width == 16 && out_r.imageExtent.height == 16 && out_r.imageExtent.depth == 1);
    assert(in_r.imageSubresource.mipLevel == 1 && in_r.imageOffset.z == 5 && in_r.imageExtent.width == 4 && in_r.imageExtent.height == 4 && in_r.bufferOffset == 4096);
    // an image never used (its blocks undefined): no fill, the stand-in stays as it is
    p.layout = VK_IMAGE_LAYOUT_UNDEFINED; order = 0; bc_fill(&d, 1, 5, 1); assert(order == 0); p.layout = VK_IMAGE_LAYOUT_GENERAL;
    // the last level: one block for a 1x1 level
    order = 0; P_att[0].bc_lv = 5; P_att[0].bc_ly = 0; bc_draw_back();
    assert(out_r.imageExtent.width == 1 && out_r.imageExtent.height == 1 && in_r.imageExtent.width == 1 && in_r.imageExtent.height == 1 && scratch_n == 8);
    // an array (a cube's faces): layer 3 of level 0, and an attachment that is no stand-in is left alone
    vkimg_t pa = {.img = (VkImage)(uintptr_t)21, .w = 64, .h = 64, .d = 1, .layers = 6, .levels = 1, .vtype = VK_IMAGE_VIEW_TYPE_CUBE, .nvn_format = 0x49, .layout = VK_IMAGE_LAYOUT_GENERAL};
    vkimg_t da = {.img = (VkImage)(uintptr_t)22, .w = 16, .h = 16, .d = 1, .layers = 6, .levels = 1, .vtype = VK_IMAGE_VIEW_TYPE_CUBE, .nvn_format = 0x2c, .bc_of = &pa};
    vkimg_t plain = {.img = (VkImage)(uintptr_t)31, .w = 8, .h = 8, .d = 1, .layers = 1, .levels = 1, .nvn_format = 0x2c};
    order = 0; P_att[0].im = &plain; P_att[1].im = &da; P_att[1].bc_lv = 0; P_att[1].bc_ly = 3; P_att[1].bc_nly = 1;
    bc_draw_back();
    assert(order == 2 && out_img == da.img && in_img == pa.img && scratch_n == 16 * 16 * 8);
    assert(out_r.imageSubresource.baseArrayLayer == 3 && out_r.imageSubresource.layerCount == 1 && out_r.imageOffset.z == 0 && out_r.imageExtent.width == 16 && out_r.imageExtent.depth == 1);
    assert(in_r.imageSubresource.baseArrayLayer == 3 && in_r.imageExtent.width == 64 && in_r.imageExtent.height == 64 && in_r.imageExtent.depth == 1);
    // the noise where the device lacks BC: the image holds texels, so the fill seeds the stand-in from guest memory once and copies nothing from the image
    vkimg_t pd = {.img = (VkImage)(uintptr_t)41, .w = 32, .h = 32, .d = 32, .layers = 1, .levels = 6, .vtype = VK_IMAGE_VIEW_TYPE_3D, .nvn_format = 0x4a, .layout = VK_IMAGE_LAYOUT_GENERAL};
    vkimg_t dd = {.img = (VkImage)(uintptr_t)42, .w = 8, .h = 8, .d = 32, .layers = 1, .levels = 6, .vtype = VK_IMAGE_VIEW_TYPE_3D, .nvn_format = 0x2c, .bc_of = &pd};
    // scratch memory ran out: the texture is kept and the next pass seeds again; once seeded (or not seedable) the texture is freed
    dd.bc_tex = malloc(1); seed_ret = -1; order = 0; bc_fill(&dd, 1, 5, 1); assert(seeds == 1 && !dd.bc_seeded && dd.bc_tex && order == 0);
    seed_ret = 1; bc_fill(&dd, 1, 5, 1); assert(seeds == 2 && dd.bc_seeded && !dd.bc_tex && order == 0);
    bc_fill(&dd, 0, 0, 1); assert(seeds == 2 && order == 0);
    vkimg_t dn = dd; dn.bc_seeded = 0; dn.bc_tex = malloc(1); seed_ret = 0; bc_fill(&dn, 0, 0, 1); assert(seeds == 3 && dn.bc_seeded && !dn.bc_tex); seed_ret = 1;
    // after the pass its blocks are decoded into the image: the texels in rows of 4 a block, which the copy into a level smaller than its blocks skips
    P_att[0].im = &dd; P_att[1].im = NULL; P_att[0].bc_lv = 1; P_att[0].bc_ly = 5; P_att[0].bc_nly = 1; order = 0; prepared = 0;
    bc_draw_back();
    assert(decodes == 1 && order == 0 && prepared == 1 && pd.gpu_w == 1 && dec_bytes == 4 * 4 * 8);
    assert(dec_rd.imageSubresource.mipLevel == 1 && dec_rd.imageOffset.z == 5 && dec_rd.imageExtent.width == 4 && dec_rd.imageExtent.height == 4 && dec_rd.imageExtent.depth == 1);
    assert(dec_rp.imageOffset.z == 5 && dec_rp.imageExtent.width == 16 && dec_rp.imageExtent.height == 16 && dec_rp.bufferRowLength == 16 && dec_rp.bufferImageHeight == 16);
    P_att[0].bc_lv = 4; P_att[0].bc_ly = 0; bc_draw_back();
    assert(decodes == 2 && dec_rd.imageExtent.width == 1 && dec_rp.imageExtent.width == 2 && dec_rp.imageExtent.height == 2 && dec_rp.bufferRowLength == 4 && dec_rp.bufferImageHeight == 4);
    // a decode not recorded (no pipeline) leaves the image as not written by the GPU
    pd.gpu_w = 0; decode_ok = 0; bc_draw_back(); assert(decodes == 3 && pd.gpu_w == 0);
    return 0;
}
'''

CHOICE = HEAD + r'''
@FN@
static vkimg_t img(uint32_t w, uint32_t h, uint32_t d, uint32_t levels, VkImageViewType t) { vkimg_t i = {.w = w, .h = h, .d = d, .layers = 1, .levels = levels, .samples = 1, .vtype = t}; return i; }
static int ok(vkimg_t i, const vkfmt_t *cf, const vkfmt_t *vf, int mode, uint32_t *bw, uint32_t *bh) { *bw = *bh = 0; return bc_standin_ok(&i, cf, vf, mode, bw, bh); }
int main(void) {
    uint32_t bw, bh; const VkImageViewType D3 = VK_IMAGE_VIEW_TYPE_3D, D2 = VK_IMAGE_VIEW_TYPE_2D;
    // off by default: mode 0 never stands in
    assert(!ok(img(32, 32, 32, 6, D3), &F_BC4, &F_U16, 0, &bw, &bh));
    // mode 1: a 3D image (Breath of the Wild's 32x32x32 BC4 noise, 6 levels: an 8x8x32 stand-in holds 6), not a 2D one
    assert(ok(img(32, 32, 32, 6, D3), &F_BC4, &F_U16, 1, &bw, &bh) && bw == 8 && bh == 8);
    assert(!ok(img(64, 64, 1, 1, D2), &F_BC4, &F_U16, 1, &bw, &bh));
    // mode 2: a 2D one too
    assert(ok(img(64, 64, 1, 1, D2), &F_BC4, &F_U16, 2, &bw, &bh) && bw == 16 && bh == 16);
    // the level guard: a 32x32x16 BC4 image of 6 levels is an 8x8x16 stand-in of 5 at most, so it keeps the direct path; with 5 it stands in
    assert(!ok(img(32, 32, 16, 6, D3), &F_BC4, &F_U16, 1, &bw, &bh));
    assert(ok(img(32, 32, 16, 5, D3), &F_BC4, &F_U16, 1, &bw, &bh));
    // a square 2D BC texture with its full chain (64x64, 7 levels): a 16x16 stand-in holds 5, so not even with mode 2
    assert(!ok(img(64, 64, 1, 7, D2), &F_BC7, &F_U32, 2, &bw, &bh));
    assert(ok(img(64, 64, 1, 5, D2), &F_BC7, &F_U32, 2, &bw, &bh));
    // a view that is not one texel a block, a compressed view, an uncompressed image, a multisampled one
    assert(!ok(img(32, 32, 32, 1, D3), &F_BC4, &F_U32, 1, &bw, &bh));
    assert(!ok(img(32, 32, 32, 1, D3), &F_BC4, &F_BC4, 1, &bw, &bh));
    assert(!ok(img(32, 32, 32, 1, D3), &F_U16, &F_U16, 1, &bw, &bh));
    vkimg_t ms = img(64, 64, 1, 1, D2); ms.samples = 4; assert(!bc_standin_ok(&ms, &F_BC4, &F_U16, 2, &bw, &bh));
    // levels not whole in blocks of the stand-in's chain (a 20x20 image: level 1 is 10x10, 3x3 blocks, where the 5x5 stand-in's level 1 is 2x2)
    assert(!ok(img(20, 20, 1, 2, D2), &F_BC4, &F_U16, 2, &bw, &bh));
    // BC the device lacks: BC1-BC5 stand in (their blocks are decoded on the GPU), BC6H and BC7 do not; nor a compressed format the host converts
    assert(ok(img(32, 32, 32, 6, D3), &F_BC4D, &F_U16, 1, &bw, &bh) && bw == 8 && bh == 8);
    assert(!ok(img(32, 32, 32, 6, D3), &F_BC6D, &F_U32, 1, &bw, &bh));
    assert(!ok(img(64, 64, 1, 1, D2), &F_BC7D, &F_U32, 2, &bw, &bh));
    assert(!ok(img(64, 64, 1, 1, D2), &F_BC1C, &F_U16, 2, &bw, &bh));
    return 0;
}
'''


SEED = HEAD + r'''
#include <stddef.h>
#define NVN_TEXTURE_FLAGS_LINEAR 0x10
#define NVN_TEXTURE_FLAGS_LINEAR_RENDER_TARGET 0x20
#define VKRED_ONCE(id, ...) (reds++)
struct tex_stub { struct { int format, flags; uint32_t w, h, d; int is3d; } d; uint8_t *mem; void *pool; };
static int reds, sparse; static int sparse_tex(const tex_t *t) { (void)t; return sparse; }
static const vkfmt_t *vk_fmt(int f) { return f == 0x4a ? &F_BC4D : NULL; }
static unsigned char scratch[1 << 16]; static VkDeviceSize scratch_n, scratch_used; static int scratch_left = -1;
static void *vk_scratch(VkDeviceSize n, VkDeviceSize align, VkBuffer *buf, VkDeviceSize *off) { (void)align; if (scratch_left == 0) return NULL; if (scratch_left > 0) scratch_left--; scratch_n = n; *buf = (VkBuffer)(uintptr_t)7; *off = scratch_used; scratch_used += n; assert(scratch_used <= sizeof scratch); return scratch + *off; }
// deswizzle: writes the level's rows of blocks (row bytes = its blocks across x 8, rows = blocks down, slices = depth for 3D), which must fit the slab it was given
static int deswizzles; static unsigned last_lv, last_ly;
static int nvn_deswizzle(const void *dp, unsigned lv, unsigned ly, const void *src, void *dst, size_t pitch) {
    const struct tex_stub *t = (const struct tex_stub *)((const char *)dp - offsetof(struct tex_stub, d)); (void)src;
    uint32_t w = t->d.w >> lv ? t->d.w >> lv : 1, h = t->d.h >> lv ? t->d.h >> lv : 1, z = t->d.is3d && t->d.d >> lv ? t->d.d >> lv : 1;
    size_t row = (size_t)((w + 3) / 4) * 8, rows = (h + 3) / 4;
    assert(row <= pitch && pitch * rows * z <= scratch_n && (unsigned char *)dst + pitch * rows * z <= scratch + scratch_used);
    memset(dst, 0xab, pitch * rows * z); deswizzles++; last_lv = lv; last_ly = ly; return 0; }
static VkBufferImageCopy cps[64]; static int ncp;
static void vkCmdCopyBufferToImage(VkCommandBuffer cb, VkBuffer b, VkImage i, VkImageLayout l, uint32_t n, const VkBufferImageCopy *r) { (void)cb; (void)b; (void)i; (void)l; assert(n == 1 && ncp < 64); cps[ncp++] = *r; }
@FN@
int main(void) {
    uint8_t guest[8]; (void)vk_bc_gpu_decodes;
    // Breath of the Wild's noise: 32x32x32 BC4, 6 levels; the stand-in 8x8x32 in blocks
    struct tex_stub t = {{0x4a, 0, 32, 32, 32, 1}, guest, NULL};
    vkimg_t p = {.w = 32, .h = 32, .d = 32, .layers = 1, .levels = 6, .vtype = VK_IMAGE_VIEW_TYPE_3D, .nvn_format = 0x4a};
    vkimg_t d = {.img = (VkImage)(uintptr_t)5, .w = 8, .h = 8, .d = 32, .layers = 1, .levels = 6, .vtype = VK_IMAGE_VIEW_TYPE_3D, .nvn_format = 0x2c, .bc_of = &p, .bc_tex = &t};
    assert(vk_bc_seed((VkCommandBuffer)(uintptr_t)1, &d) && deswizzles == 6 && ncp == 6 && !reds);
    assert(cps[0].imageExtent.width == 8 && cps[0].imageExtent.height == 8 && cps[0].imageExtent.depth == 32 && cps[0].imageSubresource.mipLevel == 0 && cps[0].imageSubresource.baseArrayLayer == 0);
    assert(cps[2].imageExtent.width == 2 && cps[2].imageExtent.height == 2 && cps[2].imageExtent.depth == 8 && cps[2].imageSubresource.mipLevel == 2);
    assert(cps[5].imageExtent.width == 1 && cps[5].imageExtent.height == 1 && cps[5].imageExtent.depth == 1 && cps[5].imageSubresource.mipLevel == 5);
    // a 2D array (a cube's six faces, 64x64, 2 levels): every layer of every level, one slice each
    struct tex_stub ta = {{0x4a, 0, 64, 64, 1, 0}, guest, NULL};
    vkimg_t pa = {.w = 64, .h = 64, .d = 1, .layers = 6, .levels = 2, .vtype = VK_IMAGE_VIEW_TYPE_CUBE, .nvn_format = 0x4a};
    vkimg_t da = {.img = (VkImage)(uintptr_t)6, .w = 16, .h = 16, .d = 1, .layers = 6, .levels = 2, .vtype = VK_IMAGE_VIEW_TYPE_CUBE, .nvn_format = 0x2c, .bc_of = &pa, .bc_tex = &ta};
    ncp = 0; deswizzles = 0; scratch_used = 0;
    assert(vk_bc_seed((VkCommandBuffer)(uintptr_t)1, &da) && deswizzles == 12 && ncp == 12 && last_lv == 1 && last_ly == 5);
    assert(cps[11].imageSubresource.mipLevel == 1 && cps[11].imageSubresource.baseArrayLayer == 5 && cps[11].imageSubresource.layerCount == 1 && cps[11].imageExtent.width == 8 && cps[11].imageExtent.depth == 1);
    // not read: sparse storage, linear storage, no texture kept
    ncp = 0; sparse = 1; assert(!vk_bc_seed((VkCommandBuffer)(uintptr_t)1, &d) && ncp == 0); sparse = 0;
    t.d.flags = NVN_TEXTURE_FLAGS_LINEAR; assert(!vk_bc_seed((VkCommandBuffer)(uintptr_t)1, &d) && ncp == 0); t.d.flags = 0;
    // scratch memory runs out after two levels: -1 (try again), no red
    ncp = 0; reds = 0; scratch_used = 0; scratch_left = 2; assert(vk_bc_seed((VkCommandBuffer)(uintptr_t)1, &d) == -1 && ncp == 2 && !reds); scratch_left = -1;
    d.bc_tex = NULL; ncp = 0; assert(!vk_bc_seed((VkCommandBuffer)(uintptr_t)1, &d) && ncp == 0);
    return 0;
}
'''


def build_and_run(code, tag):
    with tempfile.TemporaryDirectory(prefix='nx2a_bc_draw_') as d:
        c = Path(d) / f'{tag}.c'; c.write_text(code, encoding='utf-8')
        exe = Path(d) / (f'{tag}.exe' if shutil.which('cc').lower().endswith('.exe') else tag)
        subprocess.run(['cc', '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-missing-field-initializers', '-I', str(ROOT / 'nxnative/dm/third_party/vulkan-headers/include'), '-o', str(exe), str(c)], check=True)
        return subprocess.run([str(exe)], capture_output=True, text=True)


@unittest.skipUnless(shutil.which('cc'), 'host C compiler required')
class BcDraw(unittest.TestCase):
    def setUp(self):
        header = (ROOT / 'nxnative/dm/android/gfx_vk.h').read_text(encoding='utf-8')
        self.head = {'@FMT@': between(header, 'typedef struct { VkFormat vk;', 'const vkfmt_t *vk_fmt'),
                     '@IMG@': between(header, 'typedef struct vkimg vkimg_t;', 'vkimg_t *vk_tex(')}

    def fill(self, code, **parts):
        for k, v in {**self.head, **parts}.items(): code = code.replace(k, v)
        return code

    def test_the_level_and_layers_a_pass_draws_are_filled_and_copied_back_as_blocks(self):
        src = csrc.unit((ROOT / 'nxnative/dm/android/gfx_vk_exec.c'))
        a = src.index(next(line for line in src.splitlines() if line.startswith('static struct {') and '} P_att[9];' in line))
        f = src.index('static int bc_region('); g = src.index('\n}\n', src.index('static void bc_draw_back(void) {')) + 3
        r = build_and_run(self.fill(COPIES, **{'@PATT@': src[a:src.index('\n', a)], '@FN@': src[f:g]}), 'copies')
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_a_decoded_images_stand_in_is_seeded_from_guest_memory_within_its_scratch(self):
        src = (ROOT / 'nxnative/dm/android/gfx_vk_tex.c').read_text(encoding='utf-8')
        f = src.index('int vk_bc_seed('); g = src.index('\n}\n', f) + 3
        r = build_and_run(self.fill(SEED, **{'@FN@': src[f:g]}), 'seed')
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_which_images_take_a_stand_in(self):
        src = (ROOT / 'nxnative/dm/android/gfx_vk_tex.c').read_text(encoding='utf-8')
        f = src.index('static int bc_standin_ok('); g = src.index('\n}\n', f) + 3
        r = build_and_run(self.fill(CHOICE, **{'@FN@': src[f:g]}), 'choice')
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


if __name__ == '__main__':
    unittest.main()
