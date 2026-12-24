// ---------------- copies and clears ----------------
static VkImageSubresourceLayers sub_of(vkimg_t *im, const view_t *v, int has_v, int z) {
    uint32_t lv = has_v && v->set_levels ? v->base_level : 0, ly = has_v && v->set_layers ? v->min_layer : 0;
    int layered = im->layers > 1;
    return (VkImageSubresourceLayers){im->aspect & VK_IMAGE_ASPECT_COLOR_BIT ? VK_IMAGE_ASPECT_COLOR_BIT : (im->aspect & VK_IMAGE_ASPECT_DEPTH_BIT ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_STENCIL_BIT), lv, ly + (layered ? (uint32_t)z : 0), 1};
}
static int copy_span_bytes(uint64_t row_bytes, uint64_t pitch, uint64_t slice, uint64_t rows, uint64_t slices, uint64_t *span) {
    if (!row_bytes || !pitch || !rows || !slices || pitch < row_bytes || rows - 1 > (UINT64_MAX - row_bytes) / pitch) return 0;
    uint64_t image = (rows - 1) * pitch + row_bytes, prior = slices - 1;
    if (prior && (!slice || slice < image || prior > (UINT64_MAX - image) / slice)) return 0;
    *span = prior * slice + image; return 1;
}
static int copy_buffer_span(const VkBufferImageCopy *r, const vkfmt_t *f, uint32_t slices, uint64_t *span) {
    uint64_t bw = f->bw ? f->bw : 1, bh = f->bh ? f->bh : 1, bpb = f->bpb;
    uint64_t w = r->imageExtent.width, h = r->imageExtent.height;
    uint64_t cols = (w + bw - 1) / bw, rows = (h + bh - 1) / bh;
    uint64_t row_blocks = (r->bufferRowLength ? r->bufferRowLength : w) + bw - 1;
    uint64_t image_rows = (r->bufferImageHeight ? r->bufferImageHeight : h) + bh - 1;
    row_blocks /= bw; image_rows /= bh;
    if (!bpb || !cols || !rows || row_blocks < cols || image_rows < rows || cols > UINT64_MAX / bpb || row_blocks > UINT64_MAX / bpb) return 0;
    uint64_t tight = cols * bpb, pitch = row_blocks * bpb;
    if (image_rows > UINT64_MAX / pitch) return 0;
    return copy_span_bytes(tight, pitch, pitch * image_rows, rows, slices, span);
}
static void copy_b2t(const p_copy_b2t *c, int to_texture) {
    vk_end_pass_land();
    vkimg_t *im = vk_tex(c->tex); const vkfmt_t *f = vk_fmt(c->tex->d.format);
    if (!im || !f) return;
    if (c->r.width <= 0 || c->r.height < 0 || c->r.depth < 0) { VKRED_ONCE(72, "buffer ↔ texture copy with an invalid extent: skipped"); return; }
    unsigned bw = f->bw ? f->bw : 1, bh = f->bh ? f->bh : 1;
    uint32_t w = (uint32_t)c->r.width, h = (uint32_t)(c->r.height ? c->r.height : 1), depth = (uint32_t)(c->r.depth ? c->r.depth : 1);
    uint64_t rowlen64 = 0, imgh64 = 0;
    if (S.row_stride > 0 && f->bpb) { uint64_t blocks = (uint64_t)S.row_stride / f->bpb; if (blocks > UINT64_MAX / bw) { VKRED_ONCE(73, "buffer ↔ texture copy stride exceeds Vulkan's range: skipped"); return; } rowlen64 = blocks * bw; }
    if (S.image_stride > 0 && S.row_stride > 0) { uint64_t images = (uint64_t)S.image_stride / (uint64_t)S.row_stride; if (images > UINT64_MAX / bh) { VKRED_ONCE(73, "buffer ↔ texture copy stride exceeds Vulkan's range: skipped"); return; } imgh64 = images * bh; }
    if (rowlen64 > UINT32_MAX || imgh64 > UINT32_MAX) { VKRED_ONCE(73, "buffer ↔ texture copy stride exceeds Vulkan's range: skipped"); return; }
    uint32_t rowlen = (uint32_t)rowlen64, imgh = (uint32_t)imgh64;
    int layered = im->layers > 1;
    VkBufferImageCopy r = {0, rowlen, imgh, sub_of(im, &c->view, c->has_view, c->r.zoffset), {c->r.xoffset, c->r.yoffset, layered ? 0 : c->r.zoffset},
                           {w, h, layered ? 1 : depth}};
    if (layered) r.imageSubresource.layerCount = depth;
    VkCommandBuffer cb = vk_cmd(); vk_tex_prepare(cb, im); vk_img_barrier_all(cb);
    uint64_t span;
    if (!copy_buffer_span(&r, f, depth, &span) || span > UINT64_MAX - c->src) { VKRED_ONCE(74, "buffer ↔ texture copy extent overflows: skipped"); return; }
    int decode = f->dec && to_texture;
    if (f->dec && !to_texture) { VKRED_ONCE(71, "copy of a BC texture decoded on the CPU into a buffer: skipped"); return; }
    VkBuffer b = VK_NULL_HANDLE; VkDeviceSize o = 0;
    if (decode) {   // BC formats the device lacks: stage through sparse-aware CPU reads before decoding
        uint64_t cols = ((uint64_t)w + bw - 1) / bw, rows = ((uint64_t)h + bh - 1) / bh;
        if (!f->bpb || cols > UINT64_MAX / f->bpb) { VKRED_ONCE(74, "BC buffer ↔ texture copy extent overflows: skipped"); return; }
        uint64_t tight = cols * f->bpb, pitch = S.row_stride > 0 ? (uint64_t)S.row_stride : tight, slice;
        if (S.image_stride > 0) slice = (uint64_t)S.image_stride;
        else { if (rows > UINT64_MAX / pitch) { VKRED_ONCE(74, "BC buffer ↔ texture copy extent overflows: skipped"); return; } slice = pitch * rows; }
        if (!copy_span_bytes(tight, pitch, slice, rows, depth, &span) || span > UINT64_MAX - c->src) { VKRED_ONCE(74, "BC buffer ↔ texture copy extent overflows: skipped"); return; }
    }
    // The lookup extent: a sparse source must map contiguously, so it is checked (and translated) over its whole span; a regular pool keeps main's
    // 1-byte lookup, so a copy whose span runs past the pool is logged by the block below and still made, as main decides
    uint64_t lookup = nvn_sparse_address_pool(c->src, 1) ? span : 1;
    if (!vk_buf_at(c->src, lookup, &b, &o)) { VKRED_ONCE(70, "buffer of a buffer ↔ texture copy outside the memory pools"); return; }
    {   // a transfer past the image's level or past the buffer is not covered by any robustness feature: Adreno loses the device (checked before the copy and logged; the copy is still made)
        uint32_t lv = r.imageSubresource.mipLevel, lw = im->w >> lv ? im->w >> lv : 1, lh = im->h >> lv ? im->h >> lv : 1, ld = im->d > 1 ? (im->d >> lv ? im->d >> lv : 1) : 1;
        lw = (lw + bw - 1) / bw * bw; lh = (lh + bh - 1) / bh * bh;
        int bad_img = lv >= im->levels || r.imageOffset.x < 0 || r.imageOffset.y < 0 || r.imageOffset.z < 0 || (uint32_t)r.imageOffset.x + r.imageExtent.width > lw ||
                      (uint32_t)r.imageOffset.y + r.imageExtent.height > lh || (uint32_t)r.imageOffset.z + r.imageExtent.depth > ld ||
                      r.imageSubresource.baseArrayLayer + r.imageSubresource.layerCount > (im->layers ? im->layers : 1);
        uint64_t need = 0; int bad_buf = 0;
        if (!f->dec && f->bpb) {
            uint64_t bx = (r.imageExtent.width + bw - 1) / bw, by = (r.imageExtent.height + bh - 1) / bh, row = (uint64_t)((rowlen ? rowlen : r.imageExtent.width) + bw - 1) / bw * f->bpb;
            uint64_t slice = (uint64_t)(((imgh ? imgh : r.imageExtent.height) + bh - 1) / bh) * row, nz = layered ? r.imageSubresource.layerCount : r.imageExtent.depth;
            need = (nz ? nz - 1 : 0) * slice + (by ? by - 1 : 0) * row + bx * f->bpb;
            VkBuffer b2; VkDeviceSize o2; bad_buf = need && !vk_buf_at(c->src, need, &b2, &o2);
        }
        if (bad_img || bad_buf) {
            static unsigned nbad; if (nbad++ < 16) VKLOG("[RED] buffer %s texture copy runs %s (logged, still made: no game seen doing it yet); region %d,%d,%d %ux%ux%u level %u layers %u+%u, image %ux%ux%u layers %u levels %u (nvn format %#x), buffer %#llx +%llu bytes",
                to_texture ? "→" : "←", bad_img ? "past the image" : "past the memory pool", r.imageOffset.x, r.imageOffset.y, r.imageOffset.z, r.imageExtent.width, r.imageExtent.height, r.imageExtent.depth, lv,
                r.imageSubresource.baseArrayLayer, r.imageSubresource.layerCount, im->w, im->h, im->d, im->layers, im->levels, (unsigned)c->tex->d.format, (unsigned long long)c->src, (unsigned long long)need);
        }
    }
    if (decode) {
        uint64_t pixels = (uint64_t)w * h;
        uint64_t out64 = pixels * f->dbpp;
        if (!f->dbpp || out64 > SIZE_MAX || depth > SIZE_MAX / out64 || span > SIZE_MAX) { VKRED_ONCE(74, "BC buffer ↔ texture copy is too large to decode: skipped"); return; }
        size_t out = (size_t)out64, pitch = S.row_stride > 0 ? (size_t)S.row_stride : (size_t)(((uint64_t)w + bw - 1) / bw) * f->bpb;
        size_t slice = S.image_stride > 0 ? (size_t)S.image_stride : pitch * (((size_t)h + bh - 1) / bh);
        uint8_t *raw = malloc((size_t)span); if (!raw) { VKRED_ONCE(75, "BC buffer ↔ texture copy could not allocate a CPU snapshot: skipped"); return; }
        vk_ubd_read(c->src, span, raw);
        VkBuffer sb; VkDeviceSize so; uint8_t *p = vk_scratch(out * depth, 16, &sb, &so);
        for (uint32_t z = 0; z < depth; z++) vk_bc_decode(f, raw + (size_t)z * slice, pitch, w, h, 1, p + (size_t)z * out);
        free(raw); b = sb; r.bufferOffset = so; r.bufferRowLength = 0; r.bufferImageHeight = 0;
    } else r.bufferOffset = o;
    if (g_watch_off >= 0) { char w[96]; snprintf(w, sizeof w, "buffer copy %s (buffer %#llx, %dx%d)", to_texture ? "destination" : "source", (unsigned long long)c->src, c->r.width, c->r.height); vk_watch(im, w); }
    if (vk_log3d(im)) { char st[320] = "not read"; if (to_texture && !decode && span && span <= (1u << 22)) { uint8_t *raw = malloc((size_t)span); if (raw) { vk_ubd_read(c->src, span, raw); vk_stats3d(im->fmt, raw, (size_t)span, st, sizeof st); free(raw); } }   // DM_VK_LOG_3D
        VKLOG("[3d] buffer %s texture: present %llu image %ux%ux%u nvn format %#x pool %#llx+%#llx region %d,%d,%d %ux%ux%u level %u layers %u+%u, row stride %lld image stride %lld, buffer %#llx span %llu: %s", to_texture ? "->" : "<-",
              (unsigned long long)g_tex_frame, im->w, im->h, im->d, im->nvn_format, (unsigned long long)im->pool, (unsigned long long)im->off, r.imageOffset.x, r.imageOffset.y, r.imageOffset.z, r.imageExtent.width, r.imageExtent.height, r.imageExtent.depth,
              r.imageSubresource.mipLevel, r.imageSubresource.baseArrayLayer, r.imageSubresource.layerCount, (long long)S.row_stride, (long long)S.image_stride, (unsigned long long)c->src, (unsigned long long)span, st); }
    if (to_texture) { vkCmdCopyBufferToImage(cb, b, im->img, VK_IMAGE_LAYOUT_GENERAL, 1, &r); im->gpu_w = 1; if (im->novl) vk_bc_alias_wrote(im, 0, 0, 0, 0, 0, 0); }
    else { vkCmdCopyImageToBuffer(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, b, 1, &r);
        void vk_gpu_wrote(uint64_t a, uint64_t n); vk_gpu_wrote(c->src, span); vk_readback_unknown(); }
    vk_img_barrier_all(cb);
    vk_bc_alias_flush(cb);   // DM_VK_BC_ALIAS_SYNC
}
// Scaled copies of depth and stencil: Adreno blits no depth-stencil format (Pokémon Legends: Arceus copies its 1920x1080 D24S8 depth to a 480x270 one, which stayed unwritten), so each
// aspect goes image → buffer, through dm/android/shaders/depthscale.comp (the nearest texel), buffer → image. Two device buffers kept from copy to copy, grown when a region needs more
#include "depthscale_comp.spv.h"
static struct { VkPipeline p; VkPipelineLayout pl; VkDescriptorSetLayout dl; VkDescriptorPool dp; VkBuffer b[2]; VkDeviceMemory m[2]; VkDeviceSize n[2]; VkDescriptorSet set; int bad; } g_dsc;
static int dsc_init(void) {
    if (g_dsc.p || g_dsc.bad) return !g_dsc.bad;
    VkDescriptorSetLayoutBinding lb[2] = {{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}, {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL}};
    VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 2, lb};
    VkPushConstantRange pr = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 20};
    VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 128};
    VkDescriptorPoolCreateInfo pi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, 64, 1, &ps};
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof depthscale_comp_spv, depthscale_comp_spv}; VkShaderModule sm = VK_NULL_HANDLE;
    if (vkCreateDescriptorSetLayout(V.dev, &li, NULL, &g_dsc.dl) || vkCreateDescriptorPool(V.dev, &pi, NULL, &g_dsc.dp) || vkCreateShaderModule(V.dev, &mi, NULL, &sm)) { g_dsc.bad = 1; return 0; }
    VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &g_dsc.dl, 1, &pr};
    VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, NULL, 0, {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_COMPUTE_BIT, sm, "main", NULL}};
    if (vkCreatePipelineLayout(V.dev, &pli, NULL, &g_dsc.pl) || (ci.layout = g_dsc.pl, vkCreateComputePipelines(V.dev, VK_NULL_HANDLE, 1, &ci, NULL, &g_dsc.p))) g_dsc.bad = 1;
    vkDestroyShaderModule(V.dev, sm, NULL);
    if (g_dsc.bad) VKLOG("[RED] the scaled depth copy's compute pipeline could not be made");
    return !g_dsc.bad;
}
static int dsc_buf(int i, VkDeviceSize n) {   // buffer i holds at least n bytes
    if (g_dsc.n[i] >= n) return 1;
    if (g_dsc.b[i]) vk_defer_free_buffer(g_dsc.b[i], g_dsc.m[i]);
    g_dsc.b[i] = VK_NULL_HANDLE; g_dsc.n[i] = 0; g_dsc.set = VK_NULL_HANDLE; n = n < (1u << 20) ? 1u << 20 : n + n / 2;
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, n, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE};
    if (vkCreateBuffer(V.dev, &bi, NULL, &g_dsc.b[i])) return 0;
    VkMemoryRequirements rq; vkGetBufferMemoryRequirements(V.dev, g_dsc.b[i], &rq);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, rq.size, vk_mem_type(rq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)};
    if (vkAllocateMemory(V.dev, &ai, NULL, &g_dsc.m[i])) { vkDestroyBuffer(V.dev, g_dsc.b[i], NULL); g_dsc.b[i] = VK_NULL_HANDLE; return 0; }
    vkBindBufferMemory(V.dev, g_dsc.b[i], g_dsc.m[i], 0); g_dsc.n[i] = n;
    return 1;
}
static int depth_scale(VkCommandBuffer cb, vkimg_t *s, vkimg_t *d, VkImageSubresourceLayers ss, VkImageSubresourceLayers ds, const p_copy_t2t *k) {   // 1: copied
    // Two formats with the same 32-bit float depth copy the aspects both have: EA SPORTS FC 27 copies its D32S8 depth-stencil target into a depth-only texture of the same size every frame
    int f32 = (s->fmt == VK_FORMAT_D32_SFLOAT || s->fmt == VK_FORMAT_D32_SFLOAT_S8_UINT) && (d->fmt == VK_FORMAT_D32_SFLOAT || d->fmt == VK_FORMAT_D32_SFLOAT_S8_UINT);
    VkImageAspectFlags both = s->aspect & d->aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT);
    if (!both || (s->fmt != d->fmt && !f32) || (s->aspect != d->aspect && !f32)) return 0;
    uint32_t sw = (uint32_t)k->sr.width, sh = (uint32_t)k->sr.height, dw = (uint32_t)k->dr.width, dh = (uint32_t)k->dr.height;
    int scale = sw != dw || sh != dh; if (scale && !dsc_init()) return 0;   // the same size: buffer to image as it is
    for (int a = 0; a < 2; a++) {
        VkImageAspectFlags as = a ? VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_DEPTH_BIT; if (!(both & as)) continue;
        uint32_t bytes = a ? 1 : s->fmt == VK_FORMAT_D16_UNORM ? 0 : 4; if (!bytes) return 0;   // (16-bit depth: two texels a word, not handled)
        if (!dsc_buf(0, ((VkDeviceSize)sw * sh * bytes + 3) & ~3ull) || (scale && !dsc_buf(1, ((VkDeviceSize)dw * dh * bytes + 3) & ~3ull))) return 0;
        if (scale && !g_dsc.set) {
            VkDescriptorSetAllocateInfo sa = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, g_dsc.dp, 1, &g_dsc.dl};
            if (vkAllocateDescriptorSets(V.dev, &sa, &g_dsc.set)) { g_dsc.set = VK_NULL_HANDLE; VKRED_ONCE(76, "scaled depth copy: no descriptor set left"); return 0; }
            VkDescriptorBufferInfo bi[2] = {{g_dsc.b[0], 0, VK_WHOLE_SIZE}, {g_dsc.b[1], 0, VK_WHOLE_SIZE}};
            VkWriteDescriptorSet w[2] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, g_dsc.set, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &bi[0], NULL},
                                         {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, g_dsc.set, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, NULL, &bi[1], NULL}};
            vkUpdateDescriptorSets(V.dev, 2, w, 0, NULL);
        }
        VkImageSubresourceLayers sl = ss, dl = ds; sl.aspectMask = as; dl.aspectMask = as;
        VkBufferImageCopy r = {0, 0, 0, sl, {k->sr.xoffset, k->sr.yoffset, 0}, {sw, sh, 1}};
        vkCmdCopyImageToBuffer(cb, s->img, VK_IMAGE_LAYOUT_GENERAL, g_dsc.b[0], 1, &r); vk_img_barrier_all(cb);
        if (scale) {
        uint32_t pc[5] = {sw, sh, dw, dh, bytes}, n = bytes == 4 ? dw * dh : (dw * dh + 3) / 4, groups = (n + 63) / 64, gx = groups < 65535 ? groups : 65535, gy = (groups + gx - 1) / gx;
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_dsc.p);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_dsc.pl, 0, 1, &g_dsc.set, 0, NULL);
        vkCmdPushConstants(cb, g_dsc.pl, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
        vkCmdDispatch(cb, gx, gy, 1); vk_img_barrier_all(cb);
        }
        VkBufferImageCopy w = {0, 0, 0, dl, {k->dr.xoffset, k->dr.yoffset, 0}, {dw, dh, 1}};
        vkCmdCopyBufferToImage(cb, g_dsc.b[scale], d->img, VK_IMAGE_LAYOUT_GENERAL, 1, &w); vk_img_barrier_all(cb);
    }
    if (scale) S.bound_pipe = VK_NULL_HANDLE;   // the compute pipeline took the bind point the replay's dispatches use
    return 1;
}
// A texture blit between formats that needs a transfer image (an sRGB texture over a UNORM image, a format change on either side) is drawn instead: one triangle into a
// view of the destination in its texture's format, sampling the source level in its texture's format (dm/android/shaders/blitdraw.frag; the vertex shader is the masked
// clear's). An sRGB view encodes as the transfer through an sRGB image did, and a filtered sample is what vkCmdBlitImage reads. Link's Awakening blits its 1920x1080
// B10G11R11 scene into an sRGB texture over a UNORM image every frame: through transfer images that was three full-screen transfers and a driver allocation under each
// vkCmdCopyImage (kgsl_sharedmem_alloc, a third of the replay thread on the Y700 with the transfer images kept). DM_VK_BLIT_DRAW=0 (live): transfer images, as before
#include "blitdraw_frag.spv.h"
static struct { VkPipelineLayout pl; VkDescriptorSetLayout dsl; VkSampler samp[2]; VkShaderModule vs, fs; int bad; VkFormat f[8]; VkPipeline p[8]; int n; } g_bd;
static VkPipeline bd_pipeline(VkFormat fmt) {
    for (int i = 0; i < g_bd.n; i++) if (g_bd.f[i] == fmt) return g_bd.p[i];
    if (g_bd.bad || g_bd.n == 8 || !V.has_dynrender) return VK_NULL_HANDLE;
    if (!g_bd.pl) {
        VkDescriptorSetLayoutBinding b = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
        VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 1, &b};
        VkPushConstantRange pr = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16};
        VkShaderModuleCreateInfo vi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof maskclear_vert_spv, maskclear_vert_spv}, fi = vi;
        fi.codeSize = sizeof blitdraw_frag_spv; fi.pCode = blitdraw_frag_spv;
        VkResult r = vkCreateDescriptorSetLayout(V.dev, &li, NULL, &g_bd.dsl);
        VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &g_bd.dsl, 1, &pr};
        if (!r) { void vk_dsl_register(VkDescriptorSetLayout l, const VkDescriptorSetLayoutBinding *b, uint32_t n); vk_dsl_register(g_bd.dsl, &b, 1); r = vkCreatePipelineLayout(V.dev, &pli, NULL, &g_bd.pl); }
        for (int k = 0; k < 2 && !r; k++) { VkFilter f = k ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
            VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, NULL, 0, f, f, VK_SAMPLER_MIPMAP_MODE_NEAREST,
                VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
            r = vkCreateSampler(V.dev, &si, NULL, &g_bd.samp[k]); }
        if (!r) r = vkCreateShaderModule(V.dev, &vi, NULL, &g_bd.vs);
        if (!r) r = vkCreateShaderModule(V.dev, &fi, NULL, &g_bd.fs);
        if (r) { g_bd.bad = 1; VKRED_ONCE(117, "blit draw: layout, sampler or shader (%d): blits go through transfer images", r); return VK_NULL_HANDLE; }
    }
    VkPipelineShaderStageCreateInfo ss[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, g_bd.vs, "main", NULL},
                                             {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, g_bd.fs, "main", NULL}};
    VkPipelineVertexInputStateCreateInfo vin = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, 0};
    VkPipelineViewportStateCreateInfo vs = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, NULL, 1, NULL};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, NULL, 0, 0, 0, VK_POLYGON_MODE_FILL, VK_CULL_MODE_NONE, VK_FRONT_FACE_COUNTER_CLOCKWISE, 0, 0, 0, 0, 1.0f};
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0, VK_SAMPLE_COUNT_1_BIT};
    VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState cba = {0, 0, 0, 0, 0, 0, 0, 0xf};
    VkPipelineColorBlendStateCreateInfo cb = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0, 0, 0, 1, &cba, {0, 0, 0, 0}};
    VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR}; VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0, 2, dyn};
    VkPipelineRenderingCreateInfo rci = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, NULL, 0, 1, &fmt};
    VkGraphicsPipelineCreateInfo ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &rci, 0, 2, ss, &vin, &ia, NULL, &vs, &rs, &ms, &ds, &cb, &dy, g_bd.pl, VK_NULL_HANDLE, 0, VK_NULL_HANDLE, -1};
    VkPipeline p = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(V.dev, V.pcache, 1, &ci, NULL, &p)) { VKRED_ONCE(118, "blit draw: no pipeline for format %d: those blits go through transfer images", fmt); p = VK_NULL_HANDLE; }
    vk_pipeline_cache_changed();
    g_bd.f[g_bd.n] = fmt; g_bd.p[g_bd.n++] = p; return p;
}
static int blit_draw(VkCommandBuffer cb, vkimg_t *s, vkimg_t *d, const vkfmt_t *sf, const vkfmt_t *df, VkImageSubresourceLayers ss, VkImageSubresourceLayers ds, const p_copy_t2t *c, int mir) {   // 1: drawn. mir: NVNcopyFlags' MIRROR_X 4 / MIRROR_Y 8 (CF_MIRROR_*, below)
    { static unsigned chk; static int on = 1; if (!(chk++ & 63)) { const char *e = getenv("DM_VK_BLIT_DRAW"); on = !(e && !atoi(e)); } if (!on) return 0; }
    if (s == d || s->samples > 1 || d->samples > 1 || s->d > 1 || d->d > 1 || s->aspect != VK_IMAGE_ASPECT_COLOR_BIT || d->aspect != VK_IMAGE_ASPECT_COLOR_BIT || sf->is_int || df->is_int || sf->compressed || df->compressed || sf->dec || df->dec) return 0;
    VkFormatProperties sp, dp; vkGetPhysicalDeviceFormatProperties(V.pd, sf->vk, &sp); vkGetPhysicalDeviceFormatProperties(V.pd, df->vk, &dp);
    if (!(sp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) || !(dp.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)) return 0;
    int lin = (c->flags & 1) && (sp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT);
    VkImageView sv = vk_img_view(s, sf->vk, ss.mipLevel, ss.baseArrayLayer, 0), dv = vk_img_view(d, df->vk, ds.mipLevel, ds.baseArrayLayer, 1);
    if (!sv || !dv) return 0;
    VkPipeline p = bd_pipeline(df->vk); if (!p) return 0;
    uint32_t sw = s->w >> ss.mipLevel ? s->w >> ss.mipLevel : 1, sh = s->h >> ss.mipLevel ? s->h >> ss.mipLevel : 1, dw = d->w >> ds.mipLevel ? d->w >> ds.mipLevel : 1, dh = d->h >> ds.mipLevel ? d->h >> ds.mipLevel : 1;
    float srw = (float)c->sr.width, srh = (float)(c->sr.height ? c->sr.height : 1), drw = (float)c->dr.width, drh = (float)(c->dr.height ? c->dr.height : 1);
    float kx = srw / drw, ky = srh / drh, dx0 = (float)c->dr.xoffset, dy0 = (float)c->dr.yoffset;
    // source texel = sx0 + (x - dx0)·k, or mirrored sx0 + (dx0 + dw - x)·k, over the source level's size
    float m[4] = {(mir & 4 ? -kx : kx) / (float)sw, (mir & 8 ? -ky : ky) / (float)sh,
                  ((float)c->sr.xoffset + (mir & 4 ? (dx0 + drw) * kx : -dx0 * kx)) / (float)sw, ((float)c->sr.yoffset + (mir & 8 ? (dy0 + drh) * ky : -dy0 * ky)) / (float)sh};
    VkDescriptorSet set = vk_alloc_set(g_bd.dsl);
    VkDescriptorImageInfo ii = {g_bd.samp[lin], sv, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet wr = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, set, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii};
    vkUpdateDescriptorSets(V.dev, 1, &wr, 0, NULL);
    VkRect2D area = {{c->dr.xoffset, c->dr.yoffset}, {(uint32_t)c->dr.width, (uint32_t)(c->dr.height ? c->dr.height : 1)}};
    int whole = !c->dr.xoffset && !c->dr.yoffset && area.extent.width == dw && area.extent.height == dh;
    VkRenderingAttachmentInfo ca = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, NULL, dv, VK_IMAGE_LAYOUT_GENERAL, VK_RESOLVE_MODE_NONE, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED,
                                    whole ? VK_ATTACHMENT_LOAD_OP_DONT_CARE : VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_STORE_OP_STORE};
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, NULL, 0, area, 1, 0, 1, &ca, NULL, NULL};
    vkCmdBeginRendering(cb, &ri);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p); S.bound_pipe = VK_NULL_HANDLE;
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_bd.pl, 0, 1, &set, 0, NULL);
    VkViewport vp = {0, 0, (float)dw, (float)dh, 0, 1}; vkCmdSetViewport(cb, 0, 1, &vp); vkCmdSetScissor(cb, 0, 1, &area);
    vkCmdPushConstants(cb, g_bd.pl, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof m, m);
    vkCmdDraw(cb, 3, 1, 0, 0);
    vkCmdEndRendering(cb);
    g_bc_stale = 1;   // the next draw sets its viewport, scissor and bindings again (bc_fresh)
    static uint64_t nd; if (!nd++) VKLOG("texture blits between formats are drawn (the first: %dx%d format %d -> %dx%d format %d, filter %s; DM_VK_BLIT_DRAW=0: transfer images)", c->sr.width, c->sr.height, sf->vk, c->dr.width, c->dr.height, df->vk, lin ? "linear" : "nearest");
    return 1;
}
// A texture clear of some channels only, as a draw: dm/android/shaders/maskclear.* with the mask as the colour write mask, in a pass of its own over the one level and
// layer, cut to the clear's rectangle. Persona 5 Royal clears only the alpha of its scene target (mask 0x8) before the battle HUD: skipped, the alpha kept from the 3D
// pass broke the HUD's leader portrait into speckles. 1 = done; 0 (no dynamic rendering, an integer format, a level or layer the view does not hold) = skipped
// Migrated from seedds nxnative: its Metal backend clears a channel mask with a triangle for every game (nvn_mtl.m clear_tex_tri); this is the Vulkan form.
static struct { VkFormat f[16]; uint32_t s[16], m[16]; VkPipeline p[16]; int n; } g_tcm;
static VkPipeline tcm_pipeline(VkFormat fmt, uint32_t samples, uint32_t mask) {
    for (int i = 0; i < g_tcm.n; i++) if (g_tcm.f[i] == fmt && g_tcm.s[i] == samples && g_tcm.m[i] == mask) return g_tcm.p[i];
    if (g_mc.bad || g_tcm.n == 16) return VK_NULL_HANDLE;
    if (!g_mc.pl) {
        VkPushConstantRange pr = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16};
        VkPipelineLayoutCreateInfo li = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 0, NULL, 1, &pr};
        VkShaderModuleCreateInfo vi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof maskclear_vert_spv, maskclear_vert_spv}, fi = vi;
        fi.codeSize = sizeof maskclear_frag_spv; fi.pCode = maskclear_frag_spv;
        if (vkCreatePipelineLayout(V.dev, &li, NULL, &g_mc.pl) || vkCreateShaderModule(V.dev, &vi, NULL, &g_mc.vs) || vkCreateShaderModule(V.dev, &fi, NULL, &g_mc.fs)) { g_mc.bad = 1; return VK_NULL_HANDLE; }
    }
    VkPipelineShaderStageCreateInfo ss[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, g_mc.vs, "main", NULL},
                                             {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, g_mc.fs, "main", NULL}};
    VkPipelineVertexInputStateCreateInfo vin = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, 0};
    VkPipelineViewportStateCreateInfo vs = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, NULL, 1, NULL};
    VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, NULL, 0, 0, 0, VK_POLYGON_MODE_FILL, VK_CULL_MODE_NONE, VK_FRONT_FACE_COUNTER_CLOCKWISE, 0, 0, 0, 0, 1.0f};
    VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0, (VkSampleCountFlagBits)samples, 0, 0, NULL, 0, 0};
    VkPipelineDepthStencilStateCreateInfo ds = {VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState cba; memset(&cba, 0, sizeof cba); cba.colorWriteMask = mask & 0xf;   // NVN's mask bits R G B A are Vulkan's
    VkPipelineColorBlendStateCreateInfo cbs = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0, 0, 0, 1, &cba, {0, 0, 0, 0}};
    VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0, 2, dyn};
    VkPipelineRenderingCreateInfo rci = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, NULL, 0, 1, &fmt, VK_FORMAT_UNDEFINED, VK_FORMAT_UNDEFINED};
    VkGraphicsPipelineCreateInfo ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &rci, 0, 2, ss, &vin, &ia, NULL, &vs, &rs, &ms, &ds, &cbs, &dy, g_mc.pl, VK_NULL_HANDLE, 0, VK_NULL_HANDLE, -1};
    VkPipeline p = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(V.dev, V.pcache, 1, &ci, NULL, &p)) { VKRED_ONCE(179, "masked texture clear pipeline failed: skipped"); p = VK_NULL_HANDLE; }
    vk_pipeline_cache_changed();
    g_tcm.f[g_tcm.n] = fmt; g_tcm.s[g_tcm.n] = samples; g_tcm.m[g_tcm.n] = mask; g_tcm.p[g_tcm.n++] = p; return p;
}
static int tex_clear_masked(VkCommandBuffer cb, const p_clear_tex *c, VkImageSubresourceLayers l) {
    if (!V.has_dynrender) return 0;
    const vkfmt_t *tf = vk_fmt(c->has_view && c->view.set_format ? c->view.format : c->tex->d.format);
    if (!tf || tf->is_int || tf->compressed) return 0;
    vkimg_t *im; VkImageView v = vk_tex_view(c->tex, c->has_view ? &c->view : NULL, 0xff, 0, 1, &im);
    if (!v || !im) return 0;
    uint32_t lv0 = c->has_view && c->view.set_levels ? c->view.base_level : 0, ly0 = c->has_view && c->view.set_layers ? c->view.min_layer : 0;
    if (lv0 != l.mipLevel || ly0 != l.baseArrayLayer || (vk_view_layers ? vk_view_layers : 1) != 1) return 0;   // (the view is the clear's one level and layer)
    VkFormat vf = vk_view_fmt;
    VkPipeline p = tcm_pipeline(vf, im->samples ? im->samples : 1, c->mask); if (!p) return 0;
    int32_t w = (int32_t)(im->w >> l.mipLevel ? im->w >> l.mipLevel : 1), h = (int32_t)(im->h >> l.mipLevel ? im->h >> l.mipLevel : 1);
    int32_t x0 = c->r.xoffset > 0 ? c->r.xoffset : 0, y0 = c->r.yoffset > 0 ? c->r.yoffset : 0, x1 = c->r.xoffset + c->r.width, y1 = c->r.yoffset + c->r.height;
    if (x1 > w) x1 = w; if (y1 > h) y1 = h; if (x1 <= x0 || y1 <= y0) return 1;
    float rgba[4]; memcpy(rgba, c->c.f, 16);
    if ((tf->vk == VK_FORMAT_R8G8B8A8_SRGB || tf->vk == VK_FORMAT_B8G8R8A8_SRGB) && vf != tf->vk)   // the shader's value is stored as is in a UNORM view: encoded here, as clear_tex does
        for (int i = 0; i < 3; i++) { float x = fminf(fmaxf(rgba[i], 0.0f), 1.0f); rgba[i] = x <= 0.0031308f ? 12.92f * x : 1.055f * powf(x, 1.0f / 2.4f) - 0.055f; }
    VkRenderingAttachmentInfo ca = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO}; ca.imageView = v; ca.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    ca.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD; ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRect2D r = {{x0, y0}, {(uint32_t)(x1 - x0), (uint32_t)(y1 - y0)}};
    VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, NULL, 0, r, 1, 0, 1, &ca, NULL, NULL};
    vkCmdBeginRendering(cb, &ri);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, p); S.bound_pipe = VK_NULL_HANDLE;
    VkViewport vp = {0, 0, (float)w, (float)h, 0, 1}; vkCmdSetViewport(cb, 0, 1, &vp); vkCmdSetScissor(cb, 0, 1, &r);
    vkCmdPushConstants(cb, g_mc.pl, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 16, rgba);
    vkCmdDraw(cb, 3, 1, 0, 0);
    vkCmdEndRendering(cb);
    g_bc_stale = 1;   // the next draw sets its viewport, scissor and bindings again (bc_fresh)
    return 1;
}
enum { CF_MIRROR_X = 4, CF_MIRROR_Y = 8 };   // NVNcopyFlags (copy_t2t)
// Transfer commands interpret image formats, not views. Family images are UNORM,
// so an sRGB resolve/blit needs a temporary image in the texture's logical format.
// Copying bytes into/out of it preserves encoding.
// The temporary images are kept for the next copy of the same format and size (XFER_KEEP of them, the least recently used one retired with the submission
// open when it is replaced): Link's Awakening blits sRGB textures every frame, and an image made and retired per copy took 42% of the replay thread in
// Qualcomm's driver on the Y700 (kgsl_sharedmem_alloc ioctls under vkCmdCopyImage at the new image's first use, 11% more in vkAllocateMemory: simpleperf;
// replay 4.2 ms of 330 draws a frame in Mabe Village, docked). A kept image's contents are never read before a copy writes them (UNDEFINED → GENERAL
// below), and every use is between full barriers (copy_t2t), so one image serves any number of copies in and across submissions.
// DM_VK_XFER_KEEP=0 (start-up): made and retired per copy, as before
enum { XFER_KEEP = 16 };
typedef struct { VkImage im; VkDeviceMemory mem; void *sub; VkFormat fmt; uint32_t w, h; uint64_t used; } xfer_img_t;
static xfer_img_t g_xfer[XFER_KEEP]; static uint64_t g_xfer_tick, g_xfer_made, g_xfer_reused;
static VkImage transfer_image(VkCommandBuffer cb, VkFormat fmt, uint32_t w, uint32_t h) {
    static int keep = -1; if (keep < 0) { const char *e = getenv("DM_VK_XFER_KEEP"); keep = !(e && !atoi(e)); }
    VkImage im = VK_NULL_HANDLE; int slot = -1;
    if (keep) for (int i = 0; i < XFER_KEEP; i++) if (g_xfer[i].im && g_xfer[i].fmt == fmt && g_xfer[i].w == w && g_xfer[i].h == h) { slot = i; im = g_xfer[i].im; g_xfer_reused++; break; }
    if (!im) {
        VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D, fmt, {w, h, 1}, 1, 1, VK_SAMPLE_COUNT_1_BIT,
            VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED};
        VkResult r = vkCreateImage(V.dev, &ci, NULL, &im);
        if (r == VK_ERROR_DEVICE_LOST) VKCHK(r);
        if (r) { VKRED_ONCE(108, "transfer image creation failed (%d): %ux%u format %d, copy skipped", r, w, h, fmt); return VK_NULL_HANDLE; }
        VkMemoryRequirements rq; vkGetImageMemoryRequirements(V.dev, im, &rq);
        VkDeviceSize off; void *sub;
        VkDeviceMemory mem = vk_image_memory(&rq, vk_mem_type(rq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT), &off, &sub);
        if (!mem) { VKRED_ONCE(109, "transfer image allocation failed (%llu bytes): copy skipped", (unsigned long long)rq.size); vkDestroyImage(V.dev, im, NULL); return VK_NULL_HANDLE; }
        r = vkBindImageMemory(V.dev, im, mem, off);
        if (r == VK_ERROR_DEVICE_LOST) VKCHK(r);
        if (r || !keep) { if (sub) vk_defer_free_image_sub(im, sub); else vk_defer_free_image(im, mem); }
        if (r) { VKRED_ONCE(110, "transfer image memory binding failed (%d): copy skipped", r); return VK_NULL_HANDLE; }
        if (keep) {   // the least recently used slot is replaced; its image goes once the GPU is past the submission open now
            slot = 0; for (int i = 1; i < XFER_KEEP; i++) if (!g_xfer[i].im || (g_xfer[slot].im && g_xfer[i].used < g_xfer[slot].used)) slot = i;
            xfer_img_t *o = &g_xfer[slot]; if (o->im) { if (o->sub) vk_defer_free_image_sub(o->im, o->sub); else vk_defer_free_image(o->im, o->mem); }
            *o = (xfer_img_t){im, mem, sub, fmt, w, h, 0};
        }
        if (++g_xfer_made <= 4 || !(g_xfer_made & (g_xfer_made - 1)))
            VKLOG("transfer images: %llu made (the last %ux%u format %d), %llu copies took a kept one%s", (unsigned long long)g_xfer_made, w, h, fmt, (unsigned long long)g_xfer_reused, keep ? "" : " (DM_VK_XFER_KEEP=0: none kept)");
    }
    if (slot >= 0) g_xfer[slot].used = ++g_xfer_tick;
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, im, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);   // (after a kept image's last copy)
    return im;
}
// A texture copy into a LINEAR texture in CPU-visible memory: on the Switch the copy writes the texture's storage, which the CPU then reads. Here it writes the Vulkan
// image only, so the copied region is also copied back to the storage at the texture's stride, marked as written by the GPU (the pools' copy-back carries it to the CPU).
// Pokémon Violet captures its scene for the enrollment paper's portrait this way (1920x1080 RGBA8_SRGB into a 1920x1080 RGBA8 LINEAR texture in a CPU_UNCACHED pool,
// stride 7680, a 1440x864 region) and encodes the picture to BC1 on the CPU from that storage; without the copy-back it read zeros and the portrait was black.
// bpb is the image's own texel size only for an uncompressed format the device has (f->dec == 0: a CPU-decoded BC format's image texel is dbpp bytes).
// DM_VK_LIN_COPY_BACK=1 (start-up, a profile env row): on. Off by default
static void t2t_lin_back(VkCommandBuffer cb, vkimg_t *d, const tex_t *t, const vkfmt_t *f, const p_copy_t2t *c) {
    static int on = -1; if (on < 0) { const char *e = getenv("DM_VK_LIN_COPY_BACK"); on = e && atoi(e) != 0; }
    if (!on || !t->mem || !t->pool || !(t->d.flags & NVN_TEXTURE_FLAGS_LINEAR) || (t->pool->flags & NVN_MEMORY_POOL_FLAGS_CPU_NO_ACCESS)) return;
    if (f->dec || !f->bpb || f->bw > 1 || f->bh > 1 || d->levels != 1 || d->layers != 1 || d->d != 1 || d->aspect != VK_IMAGE_ASPECT_COLOR_BIT || d->samples > 1) return;
    if (c->dr.xoffset < 0 || c->dr.yoffset < 0 || c->dr.width <= 0 || c->dr.height <= 0) return;
    size_t stride = t->d.stride ? t->d.stride : (size_t)d->w * f->bpb;
    if (stride % f->bpb || stride < (size_t)d->w * f->bpb) return;
    uint64_t start = (uint64_t)(uintptr_t)t->mem + (uint64_t)c->dr.yoffset * stride + (uint64_t)c->dr.xoffset * f->bpb;
    size_t len = stride * (size_t)(c->dr.height - 1) + (size_t)c->dr.width * f->bpb; VkBuffer b; VkDeviceSize o;
    if (!vk_buf_at(start, len, &b, &o) || o % f->bpb) return;
    vk_img_barrier_all(cb);
    VkBufferImageCopy r = {o, (uint32_t)(stride / f->bpb), 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {c->dr.xoffset, c->dr.yoffset, 0}, {(uint32_t)c->dr.width, (uint32_t)c->dr.height, 1}};
    vkCmdCopyImageToBuffer(cb, d->img, VK_IMAGE_LAYOUT_GENERAL, b, 1, &r);
    void vk_gpu_wrote(uint64_t a, uint64_t n); vk_gpu_wrote(start, len); vk_readback_unknown();
    static int n; if (n++ < 4) VKLOG("texture copy into a linear %ux%u texture (nvn format %#x, stride %zu): region %dx%d copied back to its storage %p (DM_VK_LIN_COPY_BACK)", d->w, d->h, t->d.format, stride, c->dr.width, c->dr.height, (void *)t->mem);
}
static void copy_t2t(const p_copy_t2t *c) {
    vkimg_t *s, *d;
    if (g_defer_clear && S.pass_open == 2 && P_cleared) {
        s = vk_tex(c->src); d = vk_tex(c->dst);
        int keep_pass = 0;
        if (s && d) {
            int s_att = -1, d_att = -1;
            for (int i = 0; i < 9; i++) {
                if (P_att[i].im == s) s_att = i;
                if (P_att[i].im == d) d_att = i;
            }
            if (s_att < 0 && d_att < 0) {
                // Neither source nor destination is in the deferred clear pass; run copy outside it without committing.
                keep_pass = 1;
            } else if (s_att == 8 && d_att < 0 && P_da.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR &&
                (!(d->aspect & VK_IMAGE_ASPECT_STENCIL_BIT) || (P_sa.imageView && P_sa.loadOp == VK_ATTACHMENT_LOAD_OP_CLEAR)) &&
                !(c->flags & (CF_MIRROR_X | CF_MIRROR_Y)) && s->aspect == d->aspect &&
                (d->aspect & VK_IMAGE_ASPECT_DEPTH_BIT) &&
                S.pass_w == s->w && S.pass_h == s->h &&
                s->levels == 1 && d->levels == 1 && s->layers == 1 && d->layers == 1 &&
                s->d <= 1 && d->d <= 1 && c->sr.depth <= 1 && c->dr.depth <= 1 &&
                c->sr.xoffset == 0 && c->sr.yoffset == 0 && c->sr.width == (int32_t)s->w && c->sr.height == (int32_t)s->h &&
                c->dr.xoffset == 0 && c->dr.yoffset == 0 && c->dr.width == (int32_t)d->w && c->dr.height == (int32_t)d->h) {
                VkImageSubresourceLayers ss = sub_of(s, &c->sv, c->has_sv, c->sr.zoffset), ds = sub_of(d, &c->dv, c->has_dv, c->dr.zoffset);
                if (ss.mipLevel == 0 && ss.baseArrayLayer == 0 && ds.mipLevel == 0 && ds.baseArrayLayer == 0) {
                    VkCommandBuffer cb = vk_cmd(); vk_tex_prepare(cb, d); vk_img_barrier_all(cb); d->gpu_w = 1;
                    VkImageSubresourceRange rg = {d->aspect, 0, 1, 0, 1};
                    VkClearDepthStencilValue v = P_da.clearValue.depthStencil;
                    if (d->aspect & VK_IMAGE_ASPECT_STENCIL_BIT) v.stencil = P_sa.clearValue.depthStencil.stencil;
                    vkCmdClearDepthStencilImage(cb, d->img, VK_IMAGE_LAYOUT_GENERAL, &v, 1, &rg);
                    vk_img_barrier_all(cb);
                    return;
                }
            }
        }
        if (!keep_pass) vk_end_pass();
    } else {
        vk_end_pass();
        s = vk_tex(c->src); d = vk_tex(c->dst);
    }
    if (!s || !d) return;
    const vkfmt_t *sf = vk_fmt(c->src->d.format), *df = vk_fmt(c->dst->d.format);
    if (!sf || !df) return;
    if (g_x_tracepass == -2 || (vk_bc_alias_sync() && (sf->compressed != df->compressed || (!df->compressed && df->is_int && df->bpb >= 8)))) {   // (DM_VK_TRACE_PASS=-2 lists texture copies; DM_VK_BC_ALIAS_SYNC the copies between compressed and uncompressed formats and into 64- and 128-bit integer ones, as a GPU block encoder writes)
        static int nl; if (g_x_tracepass == -2 || nl++ < 48) VKLOG("--- texture copy %ux%u nvn format %#x pool %#llx%+lld (%d,%d %dx%d level %u layer %u, overlaps %d) → %ux%u nvn format %#x pool %#llx%+lld (%d,%d %dx%d, overlaps %d), flags %#x, after pass %d",
            s->w, s->h, c->src->d.format, (unsigned long long)s->pool, (long long)s->off, c->sr.xoffset, c->sr.yoffset, c->sr.width, c->sr.height, sub_of(s, &c->sv, c->has_sv, c->sr.zoffset).mipLevel, sub_of(s, &c->sv, c->has_sv, c->sr.zoffset).baseArrayLayer, s->novl,
            d->w, d->h, c->dst->d.format, (unsigned long long)d->pool, (long long)d->off, c->dr.xoffset, c->dr.yoffset, c->dr.width, c->dr.height, d->novl, c->flags, g_sub_pass - 1);
    }
    vk_watch(s, "copy source"); vk_watch(d, "copy destination");
    if (vk_log3d(s) || vk_log3d(d)) VKLOG("[3d] texture copy: present %llu %ux%ux%u nvn format %#x pool %#llx+%#llx (%d,%d,%d %dx%dx%d) -> %ux%ux%u nvn format %#x pool %#llx+%#llx (%d,%d,%d %dx%dx%d), flags %#x",   // DM_VK_LOG_3D
        (unsigned long long)g_tex_frame, s->w, s->h, s->d, c->src->d.format, (unsigned long long)s->pool, (unsigned long long)s->off, c->sr.xoffset, c->sr.yoffset, c->sr.zoffset, c->sr.width, c->sr.height, c->sr.depth,
        d->w, d->h, d->d, c->dst->d.format, (unsigned long long)d->pool, (unsigned long long)d->off, c->dr.xoffset, c->dr.yoffset, c->dr.zoffset, c->dr.width, c->dr.height, c->dr.depth, c->flags);
    VkCommandBuffer cb = vk_cmd(); vk_tex_prepare(cb, s); vk_tex_prepare(cb, d); vk_img_barrier_all(cb);
    VkImageSubresourceLayers ss = sub_of(s, &c->sv, c->has_sv, c->sr.zoffset), ds = sub_of(d, &c->dv, c->has_dv, c->dr.zoffset);
    // sub_of picks one aspect for VkBufferImageCopy; a texture-to-texture copy copies both depth and stencil on combined
    // formats (The Legend of Zelda: Echoes of Wisdom copies its 1024x576 D24S8 depth-stencil target into a second one before
    // its rift stencil-volume pass and samples the copy's stencil in its rift shaders), and STENCIL_BIT on STENCIL8 over D24S8.
    if (!(c->flags & DM_COPY_RESOLVE)) {
        VkImageAspectFlags as = (sf->depth ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) | (sf->stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
        VkImageAspectFlags ad = (df->depth ? VK_IMAGE_ASPECT_DEPTH_BIT : 0) | (df->stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
        VkImageAspectFlags both = (as ? (s->aspect & as) : s->aspect) & (ad ? (d->aspect & ad) : d->aspect);
        if (both) ss.aspectMask = ds.aspectMask = both;
    }
    // Vulkan refuses (vkEndCommandBuffer fails for the whole submission) a region outside either image or a blit the format cannot do: regions are clipped
    // to both images' levels, a copy with nothing left is skipped
    int32_t sw = (int32_t)(s->w >> ss.mipLevel ? s->w >> ss.mipLevel : 1), sh = (int32_t)(s->h >> ss.mipLevel ? s->h >> ss.mipLevel : 1);
    int32_t dw = (int32_t)(d->w >> ds.mipLevel ? d->w >> ds.mipLevel : 1), dh = (int32_t)(d->h >> ds.mipLevel ? d->h >> ds.mipLevel : 1);
    p_copy_t2t k = *c; c = &k; d->gpu_w = 1;
    // NVNcopyFlags: LINEAR_FILTER 1, ENGINE_2D 2 (nothing to do here), MIRROR_X 4, MIRROR_Y 8, MIRROR_Z 0x10: a mirrored copy is a blit with the destination's offsets
    // swapped. Pokémon Sword 1.3.2 captures its picture for a door's fade with MIRROR_Y (its lower-left origin image turned over) and draws it back; copied
    // unmirrored, the fade showed the room upside down for 7 frames (Odin 2, 2026-11-13)
    int mir = (int)(k.flags & (CF_MIRROR_X | CF_MIRROR_Y));
    if (k.flags & ~(DM_COPY_RESOLVE | 1u | 2u | CF_MIRROR_X | CF_MIRROR_Y)) VKRED_ONCE(77, "texture copy flags %#x: mirror Z (or an unknown bit) not done", k.flags & ~DM_COPY_RESOLVE);
    if (k.sr.height <= 0) k.sr.height = 1; if (k.dr.height <= 0) k.dr.height = 1;
    if (ss.mipLevel >= s->levels || ds.mipLevel >= d->levels || k.sr.xoffset < 0 || k.sr.yoffset < 0 || k.dr.xoffset < 0 || k.dr.yoffset < 0 || k.sr.xoffset >= sw || k.sr.yoffset >= sh || k.dr.xoffset >= dw || k.dr.yoffset >= dh) {
        VKRED_ONCE(72, "texture copy outside its images (src %dx%d @%d,%d of %dx%d level %u, dst %dx%d @%d,%d of %dx%d level %u): skipped", c->sr.width, c->sr.height, c->sr.xoffset, c->sr.yoffset, sw, sh, ss.mipLevel,
                   c->dr.width, c->dr.height, c->dr.xoffset, c->dr.yoffset, dw, dh, ds.mipLevel); vk_img_barrier_all(cb); return; }
    int same = k.sr.width == k.dr.width && k.sr.height == k.dr.height;
    if (k.sr.xoffset + k.sr.width > sw) { VKRED_ONCE(73, "texture copy source region clipped to its image"); k.sr.width = sw - k.sr.xoffset; if (same) k.dr.width = k.sr.width; }
    if (k.sr.yoffset + k.sr.height > sh) { VKRED_ONCE(73, "texture copy source region clipped to its image"); k.sr.height = sh - k.sr.yoffset; if (same) k.dr.height = k.sr.height; }
    if (k.dr.xoffset + k.dr.width > dw) { VKRED_ONCE(74, "texture copy destination region clipped to its image"); k.dr.width = dw - k.dr.xoffset; if (same) k.sr.width = k.dr.width; }
    if (k.dr.yoffset + k.dr.height > dh) { VKRED_ONCE(74, "texture copy destination region clipped to its image"); k.dr.height = dh - k.dr.yoffset; if (same) k.sr.height = k.dr.height; }
    if (k.sr.width <= 0 || k.sr.height <= 0 || k.dr.width <= 0 || k.dr.height <= 0) { vk_img_barrier_all(cb); return; }
    if (!(c->flags & DM_COPY_RESOLVE) && (mir || !(k.sr.width == k.dr.width && k.sr.height == k.dr.height && sf->vk == df->vk))) {   // a blit: both formats must allow it (and linear filtering)
        VkFormatProperties sp, dp; vkGetPhysicalDeviceFormatProperties(V.pd, sf->vk, &sp); vkGetPhysicalDeviceFormatProperties(V.pd, df->vk, &dp);
        if (!(sp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT) || !(dp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT) || (s->aspect != d->aspect) || ((s->aspect & ~VK_IMAGE_ASPECT_COLOR_BIT) && s->fmt != d->fmt)) {
            if (depth_scale(cb, s, d, ss, ds, &k)) return;
            VKRED_ONCE(75, "texture blit between formats %d → %d that cannot be blitted (%dx%d → %dx%d, present %llu): skipped", s->fmt, d->fmt, k.sr.width, k.sr.height, k.dr.width, k.dr.height, (unsigned long long)g_tex_frame); vk_img_barrier_all(cb); return; }
        if (!(sp.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) || (s->aspect & ~VK_IMAGE_ASPECT_COLOR_BIT)) k.flags &= ~1u;   // nearest where linear is not allowed
    }
    if (!mir && s == d && sf->vk == df->vk && !memcmp(&ss, &ds, sizeof ss) && k.sr.xoffset == k.dr.xoffset && k.sr.yoffset == k.dr.yoffset && k.sr.width == k.dr.width && k.sr.height == k.dr.height && k.sr.zoffset == k.dr.zoffset) {
        vk_img_barrier_all(cb); return; }   // a copy of a region onto itself (two textures over the same storage): nothing to do, and Vulkan forbids overlapping copies
    if (c->flags & DM_COPY_RESOLVE) {
        VkImageResolve r = {ss, {c->sr.xoffset, c->sr.yoffset, 0}, ds, {c->dr.xoffset, c->dr.yoffset, 0}, {(uint32_t)c->sr.width, (uint32_t)c->sr.height, 1}};
        if (s->fmt == d->fmt) vkCmdResolveImage(cb, s->img, VK_IMAGE_LAYOUT_GENERAL, d->img, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
        else {   // MSAA sRGB is not a family image; its single-sample target can be UNORM.
            if (s->aspect != VK_IMAGE_ASPECT_COLOR_BIT || d->aspect != VK_IMAGE_ASPECT_COLOR_BIT || s->samples <= 1 || d->samples != 1 ||
                sf->vk != s->fmt || sf->vk != df->vk ||
                !((s->fmt == VK_FORMAT_R8G8B8A8_SRGB && d->fmt == VK_FORMAT_R8G8B8A8_UNORM) ||
                  (s->fmt == VK_FORMAT_B8G8R8A8_SRGB && d->fmt == VK_FORMAT_B8G8R8A8_UNORM))) {
                VKRED_ONCE(107, "texture resolve between incompatible image formats %d -> %d (texture formats %d -> %d): skipped", s->fmt, d->fmt, sf->vk, df->vk);
                vk_img_barrier_all(cb); return;
            }
            VkImage tmp = transfer_image(cb, s->fmt, r.extent.width, r.extent.height); if (!tmp) return;
            VkImageCopy cp = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, ds, r.dstOffset, r.extent};
            r.dstSubresource = cp.srcSubresource; r.dstOffset = cp.srcOffset;
            vkCmdResolveImage(cb, s->img, VK_IMAGE_LAYOUT_GENERAL, tmp, VK_IMAGE_LAYOUT_GENERAL, 1, &r); vk_img_barrier_all(cb);
            vkCmdCopyImage(cb, tmp, VK_IMAGE_LAYOUT_GENERAL, d->img, VK_IMAGE_LAYOUT_GENERAL, 1, &cp);
        }
    } else if (!mir && c->sr.width == c->dr.width && c->sr.height == c->dr.height && sf->vk == df->vk) {
        VkImageCopy r = {ss, {c->sr.xoffset, c->sr.yoffset, s->layers > 1 ? 0 : c->sr.zoffset}, ds, {c->dr.xoffset, c->dr.yoffset, d->layers > 1 ? 0 : c->dr.zoffset},
                         {(uint32_t)c->sr.width, (uint32_t)(c->sr.height ? c->sr.height : 1), s->layers > 1 ? 1 : (uint32_t)(c->sr.depth ? c->sr.depth : 1)}};
        vkCmdCopyImage(cb, s->img, VK_IMAGE_LAYOUT_GENERAL, d->img, VK_IMAGE_LAYOUT_GENERAL, 1, &r);
    } else if ((s->fmt != sf->vk || d->fmt != df->vk) && blit_draw(cb, s, d, sf, df, ss, ds, c, mir)) {
        // drawn (blit_draw): no transfer images
    } else {
        VkImageBlit r = {ss, {{c->sr.xoffset, c->sr.yoffset, 0}, {c->sr.xoffset + c->sr.width, c->sr.yoffset + (c->sr.height ? c->sr.height : 1), 1}},
                         ds, {{c->dr.xoffset, c->dr.yoffset, 0}, {c->dr.xoffset + c->dr.width, c->dr.yoffset + (c->dr.height ? c->dr.height : 1), 1}}};
        VkImage si = s->img, di = d->img;
        VkImageCopy back = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, ds, r.dstOffsets[0], {(uint32_t)c->dr.width, (uint32_t)c->dr.height, 1}};
        if (s->fmt != sf->vk) {
            si = transfer_image(cb, sf->vk, (uint32_t)c->sr.width, (uint32_t)c->sr.height); if (!si) return;
            VkImageCopy cp = {ss, r.srcOffsets[0], {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {(uint32_t)c->sr.width, (uint32_t)c->sr.height, 1}};
            vkCmdCopyImage(cb, s->img, VK_IMAGE_LAYOUT_GENERAL, si, VK_IMAGE_LAYOUT_GENERAL, 1, &cp); vk_img_barrier_all(cb);
            r.srcSubresource = cp.dstSubresource; r.srcOffsets[0] = cp.dstOffset; r.srcOffsets[1] = (VkOffset3D){c->sr.width, c->sr.height, 1};
        }
        if (d->fmt != df->vk) {
            di = transfer_image(cb, df->vk, (uint32_t)c->dr.width, (uint32_t)c->dr.height); if (!di) return;
            r.dstSubresource = back.srcSubresource; r.dstOffsets[0] = back.srcOffset; r.dstOffsets[1] = (VkOffset3D){c->dr.width, c->dr.height, 1};
        }
        if (mir & CF_MIRROR_X) { int32_t x = r.dstOffsets[0].x; r.dstOffsets[0].x = r.dstOffsets[1].x; r.dstOffsets[1].x = x; }
        if (mir & CF_MIRROR_Y) { int32_t y = r.dstOffsets[0].y; r.dstOffsets[0].y = r.dstOffsets[1].y; r.dstOffsets[1].y = y; }
        vkCmdBlitImage(cb, si, VK_IMAGE_LAYOUT_GENERAL, di, VK_IMAGE_LAYOUT_GENERAL, 1, &r, (c->flags & 1) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST);
        if (di != d->img) { vk_img_barrier_all(cb); vkCmdCopyImage(cb, di, VK_IMAGE_LAYOUT_GENERAL, d->img, VK_IMAGE_LAYOUT_GENERAL, 1, &back); }
    }
    t2t_lin_back(cb, d, k.dst, df, &k);
    vk_img_barrier_all(cb);
    if (d->novl && vk_bc_alias_sync()) { vk_bc_alias_wrote(d, ds.mipLevel, ds.baseArrayLayer, k.dr.xoffset, k.dr.yoffset, k.dr.width, k.dr.height); vk_bc_alias_flush(cb); }
}
static void clear_tex(const p_clear_tex *c) {
    vk_end_pass();
    vkimg_t *im = vk_tex(c->tex); if (!im) return;
    VkCommandBuffer cb = vk_cmd(); vk_tex_prepare(cb, im); vk_img_barrier_all(cb); im->gpu_w = 1;
    if (im->novl) vk_bc_alias_wrote(im, 0, 0, 0, 0, 0, 0);   // DM_VK_BC_ALIAS_SYNC: copied at the next flush point
    VkImageSubresourceLayers l = sub_of(im, &c->view, c->has_view, c->r.zoffset);
    if (vk_log3d(im)) VKLOG("[3d] clear: present %llu %ux%ux%u nvn format %#x pool %#llx+%#llx level %u region %d,%d,%d %dx%dx%d", (unsigned long long)g_tex_frame, im->w, im->h, im->d, im->nvn_format,   // DM_VK_LOG_3D
        (unsigned long long)im->pool, (unsigned long long)im->off, l.mipLevel, c->r.xoffset, c->r.yoffset, c->r.zoffset, c->r.width, c->r.height, c->r.depth);
    VkImageSubresourceRange rg = {l.aspectMask, l.mipLevel, 1, l.baseArrayLayer, im->layers > 1 ? (uint32_t)(c->r.depth ? c->r.depth : 1) : 1};
    if (c->r.xoffset || c->r.yoffset || (uint32_t)c->r.width < (im->w >> l.mipLevel) || (uint32_t)c->r.height < (im->h >> l.mipLevel)) VKRED_ONCE(71, "partial texture clear: the whole level is cleared");
    if (im->aspect & VK_IMAGE_ASPECT_COLOR_BIT) {
        // ClearColorImage writes every channel: with DM_VK_TEX_CLEAR_MASK=1 (a profile sets it) a clear of some channels only is a masked draw (tex_clear_masked), as seedds
        // nxnative's Metal backend draws it (clear_tex_tri), and skipped only where the draw cannot be done (Persona 5 Royal clears only the alpha of its 1920x1080 scene target after a battle's 3D pass; cleared whole, the battle was black
        // under the menus). Default 0: every channel is cleared, as before.
        {   // the channels the image has: a mask that keeps all of them is a whole clear (an R8 target cleared with mask 0x1)
            VkFormat x = im->fmt; uint32_t have = 0xf;
            if (x == VK_FORMAT_R8_UNORM || x == VK_FORMAT_R8_SNORM || x == VK_FORMAT_R8_UINT || x == VK_FORMAT_R8_SINT || x == VK_FORMAT_R16_UNORM || x == VK_FORMAT_R16_SFLOAT ||
                x == VK_FORMAT_R16_UINT || x == VK_FORMAT_R16_SINT || x == VK_FORMAT_R32_SFLOAT || x == VK_FORMAT_R32_UINT || x == VK_FORMAT_R32_SINT) have = 0x1;
            else if (x == VK_FORMAT_R8G8_UNORM || x == VK_FORMAT_R8G8_SNORM || x == VK_FORMAT_R8G8_UINT || x == VK_FORMAT_R8G8_SINT || x == VK_FORMAT_R16G16_UNORM ||
                     x == VK_FORMAT_R16G16_SFLOAT || x == VK_FORMAT_R16G16_UINT || x == VK_FORMAT_R16G16_SINT || x == VK_FORMAT_R32G32_SFLOAT || x == VK_FORMAT_R32G32_UINT ||
                     x == VK_FORMAT_R32G32_SINT) have = 0x3;
            else if (x == VK_FORMAT_B10G11R11_UFLOAT_PACK32 || x == VK_FORMAT_R5G6B5_UNORM_PACK16 || x == VK_FORMAT_B5G6R5_UNORM_PACK16) have = 0x7;
            const char *e = getenv("DM_VK_TEX_CLEAR_MASK");
            if ((c->mask & have) != have && e && atoi(e)) {
                if (rg.layerCount == 1 && tex_clear_masked(cb, c, l)) { vk_img_barrier_all(cb); return; }
                VKRED_ONCE(178, "texture clear of channels %#x only: skipped", c->mask); vk_img_barrier_all(cb); return; }
        }
        VkClearColorValue v; memcpy(&v, c->c.u, 16);
        const vkfmt_t *f = vk_fmt(c->has_view && c->view.set_format ? c->view.format : c->tex->d.format);
        if (f && ((f->vk == VK_FORMAT_R8G8B8A8_SRGB && im->fmt == VK_FORMAT_R8G8B8A8_UNORM) ||
                  (f->vk == VK_FORMAT_B8G8R8A8_SRGB && im->fmt == VK_FORMAT_B8G8R8A8_UNORM))) {
            // ClearColorImage encodes only an sRGB image; family backing is UNORM.
            for (int i = 0; i < 3; i++) { float x = fminf(fmaxf(v.float32[i], 0.0f), 1.0f); v.float32[i] = x <= 0.0031308f ? 12.92f * x : 1.055f * powf(x, 1.0f / 2.4f) - 0.055f; }
        }
        vkCmdClearColorImage(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, &v, 1, &rg);
    }
    else { VkClearDepthStencilValue v = {c->c.f[0], c->c.u[1]}; rg.aspectMask = im->aspect; vkCmdClearDepthStencilImage(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, &v, 1, &rg); }
    vk_img_barrier_all(cb);
}

