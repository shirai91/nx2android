// gfx_vk_exec_res_scale.inc and scissor_rect with a Vulkan that only counts (tests/test_vk_res_scale.py): which image is drawn into, filled and read
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nxnative/dm/gfx/nvn/nvn_obj.h"
#define VKLOG(...) ((void)0)
#define VKRED_ONCE(n, ...) ((void)0)
/* TYPES */
int vk_rs_scene_size(uint32_t w, uint32_t h); int spv_uses_frag_coord(const uint32_t *w, uint32_t nw); uint64_t spv_texel_bindings(const uint32_t *w, uint32_t nw, const uint16_t *b, int nb);
typedef struct { uint16_t binding; } bind_t;
typedef struct { bind_t b[4]; int nbind, stage, rs_known, rs_coord; uint64_t rs_texel; const uint32_t *spv; uint32_t nspv; } vkshader_t;
static struct { VkPhysicalDevice pd; } V;
static struct { uint64_t passes; } g_vkst;
static uint64_t g_tex_frame = 1; uint64_t g_tex_gen = 1;
static int g_gs_fx_pass, g_lower_left, g_flipy = 1; int g_rs_live, g_rs_att;
static int g_rs_pct = 100; static struct { int on; uint32_t w, h; } g_rsp;
static struct { int pass_open; uint32_t pass_w, pass_h; tex_t rt_col[8], rt_dep; view_t rt_cview[8], rt_dview; uint8_t rt_has_col[8], rt_has_cview[8], rt_has_dep, rt_has_dview; int rt_n; p_scissor sc; int sc_set; } S;
static struct { vkimg_t *im; } P_att[9]; static VkRenderingAttachmentInfo P_ca[8], P_da; static VkRenderingInfo P_ri; static vkimg_t g_s0_image;
static vkimg_t scene, depth, window; static tex_t tscene, tdepth, twindow;
static const vkfmt_t cf = {.vk = VK_FORMAT_R8G8B8A8_UNORM}, df = {.vk = VK_FORMAT_D32_SFLOAT, .depth = 1};
static const vkfmt_t *vk_fmt(int f) { return f == NVN_FORMAT_DEPTH32F ? &df : &cf; }
static vkimg_t *vk_tex(const tex_t *t) { return t->serial == 1 ? &scene : t->serial == 2 ? &depth : &window; }
static int ups, downs, copies, ends, drops;
static VkCommandBuffer vk_cmd(void) { return NULL; }
static void vk_tex_prepare(VkCommandBuffer cb, vkimg_t *im) { (void)cb; (void)im; }
static void vk_img_barrier_all(VkCommandBuffer cb) { (void)cb; }
static void vk_end_pass(void) { S.pass_open = 0; ends++; }
static void vkGetPhysicalDeviceFormatProperties(VkPhysicalDevice p, VkFormat f, VkFormatProperties *o) { (void)p; (void)f; o->optimalTilingFeatures = f == VK_FORMAT_D32_SFLOAT ? 0 : ~0u; }
static void count(const vkimg_t *s, const vkimg_t *d) { if (s->w < d->w) ups++; else downs++; }
static vkimg_t *of(VkImage i) { return (vkimg_t *)(uintptr_t)i; }
static void vkCmdBlitImage(VkCommandBuffer cb, VkImage s, VkImageLayout a, VkImage d, VkImageLayout b, uint32_t n, const VkImageBlit *r, VkFilter f) { (void)cb; (void)a; (void)b; (void)n; assert(f == VK_FILTER_LINEAR && r->srcOffsets[1].x == (int32_t)of(s)->w && r->dstOffsets[1].y == (int32_t)of(d)->h); count(of(s), of(d)); }
static void vkCmdCopyImage(VkCommandBuffer cb, VkImage s, VkImageLayout a, VkImage d, VkImageLayout b, uint32_t n, const VkImageCopy *r) { (void)cb; (void)s; (void)a; (void)d; (void)b; (void)n; (void)r; copies++; }
static int depth_scale(VkCommandBuffer cb, vkimg_t *s, vkimg_t *d, VkImageSubresourceLayers ss, VkImageSubresourceLayers ds, const p_copy_t2t *k) { (void)cb; (void)ss; (void)ds; assert(k->sr.width == (int32_t)s->w && k->dr.height == (int32_t)d->h); count(s, d); return 1; }
vkimg_t *vk_img_twin_size(const vkimg_t *im, uint32_t w, uint32_t h) { vkimg_t *t = calloc(1, sizeof *t); assert(t); *t = (vkimg_t){.w = w, .h = h, .fmt = im->fmt, .aspect = im->aspect, .levels = im->levels}; t->img = (VkImage)(uintptr_t)t; return t; }
void vk_rs_drop(vkimg_t *im) { if (!im->rs) return; free(im->rs); im->rs = NULL; im->rs_state = 0; g_rs_live--; drops++; }
/* FUNCTIONS */
static void image(vkimg_t *im, tex_t *t, uint64_t serial, uint32_t w, uint32_t h, int fmt, int flags) {
    *im = (vkimg_t){.w = w, .h = h, .d = 1, .layers = 1, .levels = 1, .samples = 1, .vtype = VK_IMAGE_VIEW_TYPE_2D, .fmt = vk_fmt(fmt)->vk, .aspect = fmt == NVN_FORMAT_DEPTH32F ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT};
    im->img = (VkImage)(uintptr_t)im; *t = (tex_t){.serial = serial}; t->d.format = fmt; t->d.target = NVN_TEXTURE_TARGET_2D; t->d.flags = flags;
}
static int pass(const tex_t *c, const tex_t *z, int load) {   // begin_pass and pass_commit as they use the file
    S.rt_n = 1; S.rt_has_col[0] = 1; S.rt_col[0] = *c; S.rt_has_dep = z != NULL; if (z) S.rt_dep = *z;
    int on = rs_plan(); vkimg_t *a = vk_tex(c), *d = z ? vk_tex(z) : NULL; if (on) { a = a->rs; if (d) d = d->rs; }
    memset(P_att, 0, sizeof P_att); P_att[0].im = a; P_att[8].im = d; P_ca[0].imageView = P_da.imageView = (VkImageView)(uintptr_t)1;
    P_ca[0].loadOp = P_da.loadOp = load ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR; P_ri.pDepthAttachment = d ? &P_da : NULL;
    S.pass_open = 1; S.pass_w = a->w; S.pass_h = a->h; rs_commit(); return on;
}
int main(void) {
    image(&scene, &tscene, 1, 1920, 1080, NVN_FORMAT_RGBA8, 0); image(&depth, &tdepth, 2, 1920, 1080, NVN_FORMAT_DEPTH32F, 0); image(&window, &twindow, 3, 1920, 1080, NVN_FORMAT_RGBA8, NVN_TEXTURE_FLAGS_DISPLAY);
    // 100 %: nothing is made, nothing copied
    assert(!pass(&tscene, &tdepth, 1) && !scene.rs && !g_rs_live && ups + downs == 0);
    // 60 %: a cleared scene is drawn small without a copy; sampling keeps the small one, a texel read fills the full one once
    g_rs_pct = 60; assert(pass(&tscene, &tdepth, 0) && scene.rs->w == 1152 && scene.rs->h == 648 && depth.rs->w == 1152 && g_rs_live == 2);
    assert(scene.rs_state == 1 && depth.rs_state == 1 && ups + downs == 0);
    // the scissor: the game's rectangle in small pixels, every touched one in it, an empty one empty, never outside the pass
    S.sc_set = 1; S.sc = (p_scissor){.x = 1, .y = 1, .w = 1919, .h = 1079}; VkRect2D r = scissor_rect(); assert(r.offset.x == 0 && r.offset.y == 0 && r.extent.width == 1152 && r.extent.height == 648);
    S.sc = (p_scissor){.x = 960, .y = 540, .w = 0, .h = 10}; r = scissor_rect(); assert(r.offset.x == 576 && r.offset.y == 324 && r.extent.width == 0 && r.extent.height == 6);
    S.sc_set = 0; r = scissor_rect(); assert(r.extent.width == 1152 && r.extent.height == 648);
    uint64_t gen = g_tex_gen; vk_rs_use(&scene, 0); assert(ups == 1 && ends == 1 && scene.rs_state == 2 && g_tex_gen == gen); vk_rs_use(&scene, 0); assert(ups == 1);
    // going on with the scene after the read copies nothing; the next write makes the small one the newest again, for every cache
    assert(pass(&tscene, &tdepth, 1) && ups + downs == 1 && scene.rs_state == 2); rs_wrote(P_att[0].im); assert(scene.rs_state == 1 && g_tex_gen == gen + 1);
    // written full-size (a copy into it, here in part): the small texels first go up, and a pass that goes on fetches them back down
    vk_rs_use(&scene, 1); assert(ups == 2 && scene.rs_state == 0); assert(pass(&tscene, &tdepth, 1) && downs == 1 && scene.rs_state == 2);
    // the window's image is never small, nor is a scene drawn together with it
    assert(!pass(&twindow, NULL, 0) && !window.rs); rs_wrote(&scene); assert(scene.rs_state == 2);
    assert(!pass(&twindow, &tdepth, 1) && ups == 3 && depth.rs_state == 0);   // (its depth goes up for that pass)
    // a whole copy of a small scene stays small; back at 100 % the small image fills the full one and goes
    static p_copy_t2t c; image(&window, &twindow, 3, 1920, 1080, NVN_FORMAT_RGBA8, 0); c.src = &tscene; c.dst = &twindow; c.sr.width = c.dr.width = 1920; c.sr.height = c.dr.height = 1080; c.sr.depth = c.dr.depth = 1;
    g_tex_frame++; assert(pass(&tscene, NULL, 0) && rs_copy(&c, &scene, &window) && copies == 1 && window.rs_state == 1);
    c.sr.width = 960; assert(!rs_copy(&c, &scene, &window));
    int u = ups; g_rs_pct = 100; assert(!pass(&tscene, NULL, 1) && ups == u + 1 && !scene.rs && drops == 1);
    // a target that swaps all the time stays full-size
    g_rs_pct = 75; g_tex_frame++; for (int i = 0; i < 12 && !depth.rs_no; i++) { if (pass(&tdepth, NULL, 1)) { rs_wrote(P_att[0].im); vk_rs_use(&depth, 1); } } assert(depth.rs_no && !pass(&tdepth, NULL, 1));
    // not the scene: shadow maps, small bloom targets, a texture the CPU fills, a linear one
    assert(vk_rs_scene_size(1280, 720) && vk_rs_scene_size(1600, 900) && !vk_rs_scene_size(2048, 2048) && !vk_rs_scene_size(2048, 1024) && !vk_rs_scene_size(480, 270) && !vk_rs_scene_size(1080, 1920));
    image(&scene, &tscene, 1, 1280, 720, NVN_FORMAT_RGBA8, 0); scene.packaged = 1; assert(!pass(&tscene, NULL, 0));
    image(&scene, &tscene, 1, 1280, 720, NVN_FORMAT_RGBA8, NVN_TEXTURE_FLAGS_LINEAR); assert(!pass(&tscene, NULL, 0));
    image(&scene, &tscene, 1, 1280, 720, NVN_FORMAT_RGBA8, 0); scene.samples = 4; assert(!pass(&tscene, NULL, 0));
    puts("ok"); return 0;
}
