// Frame generation: pictures made between two game frames, so a game that runs at 30 fps shows 60, 90 or 120 pictures a second. Off unless the app was ported with
// `porter port --lossless-dll` and the player turns it on (pause menu, Game tab, "Frame gen"; settings.txt fg= and flow=).
// The work is done by the compute shaders of Lossless Scaling's LSFG 3.1 (its "performance" set). They are not part of nx2android: the porter takes them out of the
// player's own Lossless.dll and packs them as the asset framegen/shaders.bin (porter/framegen.py). gfx_vk_framegen_plan.h says which passes there are and what each
// reads; what the shaders expect was learned from lsfg-vk 1.0.0 (MIT, dm/third_party/lsfg-vk/LICENSE).
// The present thread is the only caller (gfx_vk_present.c present_frame, under its lock). For each game frame it calls vk_framegen_frame, which copies the picture
// and runs the passes that every generated frame shares, then vk_framegen_between once for each picture to show before the game's own, which it shows last. So the
// game's frame reaches the screen later than without frame generation, by the time the generated ones take on it.
// Everything here is submitted to the one queue and read by the present's own submission after it, so memory barriers order it; the fences only guard the reuse of the
// command buffers. When memory runs out while something is made, the game is shown as without it and it is tried again later (memory_short).
// Whatever else fails turns it off for the run with a [RED] line, and the menu's row goes away
#include "gfx_vk.h"
#include "gfx_vk_framegen_plan.h"
#include <android/asset_manager.h>
#include <stdlib.h>
#include <string.h>

AAssetManager *dm_front_assets(void); int dm_video_flow(void);
extern pthread_mutex_t g_vk_queue_mu;

// ---------------- what the device can do, and the APK's shaders ----------------
enum { DEV_UNKNOWN, DEV_YES, DEV_NO };
static _Atomic int g_dev = DEV_UNKNOWN, g_dead;   // g_dead: something failed, off for the rest of the run
#define FG_FAIL(id, ...) do { VKRED_ONCE(id, "frame generation off: " __VA_ARGS__); atomic_store(&g_dead, 1); } while (0)
static _Atomic int g_short; static _Atomic uint64_t g_again;   // times in a row that memory ran out, and when to try again (now_ns)
static int memory_short(VkResult r, const char *what) {   // 1: r says that memory ran out, which another app or a level's end may change
    if (r != VK_ERROR_OUT_OF_HOST_MEMORY && r != VK_ERROR_OUT_OF_DEVICE_MEMORY) return 0;
    int times = atomic_load(&g_short) + 1; uint32_t s = fg_wait_s(times); atomic_store(&g_short, times); atomic_store(&g_again, now_ns() + s * 1000000000ull);
    if (times <= 5) VKLOG("frame generation: no memory for %s (%d), again in %u s", what, r, s);   // (not every 10 s for the rest of the run)
    return 1;
}

static int fmt_can(VkFormat f, VkFormatFeatureFlags want) { VkFormatProperties p; vkGetPhysicalDeviceFormatProperties(V.pd, f, &p); return (p.optimalTilingFeatures & want) == want; }
void vk_framegen_probe(void) {   // vk_init, once the device is made
    const VkPhysicalDeviceLimits *l = &V.props.limits; const char *no = NULL;
    const VkFormatFeatureFlags work = VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    if (!V.has_storage_fmts) no = "storage images of the extended formats, or written without a format";
    else if (l->maxComputeWorkGroupInvocations < 1024 || l->maxComputeWorkGroupSize[0] < 32 || l->maxComputeWorkGroupSize[1] < 32) no = "compute workgroups of 32x32";
    else if (l->maxPerStageDescriptorStorageImages < FG_MAXOUT) no = "7 storage images in a shader";
    else if (!fmt_can(VK_FORMAT_R8_UNORM, work) || !fmt_can(VK_FORMAT_R8G8B8A8_UNORM, work) || !fmt_can(VK_FORMAT_R16G16B16A16_SFLOAT, work)) no = "storage images in R8, RGBA8 or RGBA16F";
    if (no) VKLOG("frame generation is not available: this device has no %s", no);
    atomic_store(&g_dev, no ? DEV_NO : DEV_YES);
}

// The bundle: "NXFG", version, shader count, then for each shader its uniform blocks, samplers, sampled and storage images (one byte each) and the offset and size of
// its half precision and its full precision SPIR-V module; all words little-endian
enum { BUNDLE_VERSION = 1, BUNDLE_HEAD = 12, BUNDLE_ROW = 20 };
static struct { uint8_t *b; size_t n; } g_bundle; static _Atomic int g_have;   // g_have: 1 a bundle this file can use, -1 none
static uint32_t le32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static const uint8_t *bundle_module(const uint8_t *b, size_t n, int shader, int full, uint32_t *size) {   // NULL when its row or its module is not right
    const uint8_t *r = b + BUNDLE_HEAD + shader * BUNDLE_ROW; const fg_shader *s = &FG_SHADER[shader];
    if (r[0] != s->ubo || r[1] != s->samplers || r[2] != s->in || r[3] != s->out) return NULL;
    uint32_t at = le32(r + 4 + full * 8), len = le32(r + 8 + full * 8);
    if (at % 4 || len % 4 || len < 20 || at > n || len > n - at || le32(b + at) != 0x07230203) return NULL;
    *size = len; return b + at;
}
static void bundle_load(void) {
    AAsset *a = AAssetManager_open(dm_front_assets(), "framegen/shaders.bin", AASSET_MODE_BUFFER);
    if (!a) { atomic_store(&g_have, -1); return; }   // (an app ported without --lossless-dll)
    size_t n = (size_t)AAsset_getLength(a); uint8_t *b = malloc(n + 1); int ok = b && AAsset_read(a, b, n) == (int)n; AAsset_close(a);
    ok = ok && n >= BUNDLE_HEAD + FG_SHADERS * BUNDLE_ROW && !memcmp(b, "NXFG", 4) && le32(b + 4) == BUNDLE_VERSION && le32(b + 8) == FG_SHADERS;
    for (int i = 0; ok && i < FG_SHADERS * 2; i++) { uint32_t len; ok = bundle_module(b, n, i / 2, i % 2, &len) != NULL; }
    if (!ok) { free(b); VKRED_ONCE(210, "frame generation off: assets/framegen/shaders.bin (%zu bytes) is not a bundle this version reads; port the game again", n); atomic_store(&g_have, -1); return; }
    g_bundle.b = b; g_bundle.n = n; atomic_store(&g_have, 1);
}
int dm_menu_fg_available(void) {   // the menu's row, and through dm_video_fg everything here
    if (atomic_load(&g_dead) || atomic_load(&g_dev) == DEV_NO) return 0;
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    if (!atomic_load(&g_have)) { if (!dm_front_assets()) return 0; pthread_once(&once, bundle_load); }
    return atomic_load(&g_have) > 0;
}

// ---------------- the pipelines: made once, on a thread of their own ----------------
static struct { VkSampler black, white, edge; VkDescriptorSetLayout set[FG_SHADERS]; VkPipelineLayout layout[FG_SHADERS]; VkPipeline pipe[FG_SHADERS]; } g_sh;
enum { SH_NONE, SH_MAKING, SH_READY }; static _Atomic int g_shaders;   // SH_READY: g_sh is complete (its release makes the rest visible)
// What g_sh already holds from a try that ran out of memory is kept
static VkResult shader_make(int i) {
    const fg_shader *s = &FG_SHADER[i]; VkDescriptorSetLayoutBinding b[1 + 2 + FG_MAXIN + FG_MAXOUT]; uint32_t nb = 0;
    const VkSampler *first = s->white ? &g_sh.white : &g_sh.black;
    if (s->ubo) b[nb++] = (VkDescriptorSetLayoutBinding){0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    for (uint32_t k = 0; k < s->samplers; k++) b[nb++] = (VkDescriptorSetLayoutBinding){16 + k, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, k ? &g_sh.edge : first};
    for (uint32_t k = 0; k < s->in; k++) b[nb++] = (VkDescriptorSetLayoutBinding){32 + k, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    for (uint32_t k = 0; k < s->out; k++) b[nb++] = (VkDescriptorSetLayoutBinding){48 + k, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, nb, b};
    VkResult r = VK_SUCCESS; if (!g_sh.set[i] && (r = vkCreateDescriptorSetLayout(V.dev, &li, NULL, &g_sh.set[i]))) { g_sh.set[i] = VK_NULL_HANDLE; return r; }
    VkPipelineLayoutCreateInfo pl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &g_sh.set[i], 0, NULL};
    if (!g_sh.layout[i] && (r = vkCreatePipelineLayout(V.dev, &pl, NULL, &g_sh.layout[i]))) { g_sh.layout[i] = VK_NULL_HANDLE; return r; }
    uint32_t size = 0; const uint8_t *code = bundle_module(g_bundle.b, g_bundle.n, i, !V.has_float16, &size); if (!code) return VK_ERROR_UNKNOWN;
    VkShaderModuleCreateInfo mi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, size, (const uint32_t *)(const void *)code}; VkShaderModule m;
    r = vkCreateShaderModule(V.dev, &mi, NULL, &m); if (r) return r;
    VkComputePipelineCreateInfo ci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, NULL, 0,
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_COMPUTE_BIT, m, "main", NULL}, g_sh.layout[i], VK_NULL_HANDLE, -1};
    if ((r = vkCreateComputePipelines(V.dev, V.pcache, 1, &ci, NULL, &g_sh.pipe[i]))) g_sh.pipe[i] = VK_NULL_HANDLE;
    vkDestroyShaderModule(V.dev, m, NULL); return r;
}
static VkResult sampler_make(const VkSamplerCreateInfo *si, VkSampler *s) { VkResult r = *s ? VK_SUCCESS : vkCreateSampler(V.dev, si, NULL, s); if (r) *s = VK_NULL_HANDLE; return r; }
static void *shaders_make(void *arg) {
    (void)arg; pthread_setname_np(pthread_self(), "vk framegen"); uint64_t t0 = now_ns();
    VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, NULL, 0, VK_FILTER_LINEAR, VK_FILTER_LINEAR, VK_SAMPLER_MIPMAP_MODE_LINEAR,
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER};
    si.maxLod = VK_LOD_CLAMP_NONE; si.borderColor = VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK;
    VkResult r = sampler_make(&si, &g_sh.black);
    si.borderColor = VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE; if (!r) r = sampler_make(&si, &g_sh.white);
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE; if (!r) r = sampler_make(&si, &g_sh.edge);
    int i = 0; for (; !r && i < FG_SHADERS; i++) if (!g_sh.pipe[i]) r = shader_make(i);
    vk_pipeline_cache_changed();
    if (memory_short(r, "its shaders")) { atomic_store_explicit(&g_shaders, SH_NONE, memory_order_release); return NULL; }   // (the bundle stays for the next try)
    free(g_bundle.b); g_bundle.b = NULL;
    if (r) { FG_FAIL(211, "shader %d of %d: %d", i, FG_SHADERS, r); return NULL; }
    VKLOG("frame generation: %d shaders ready in %.0f ms, %s precision", FG_SHADERS, (now_ns() - t0) / 1e6, V.has_float16 ? "half" : "full");
    atomic_store_explicit(&g_shaders, SH_READY, memory_order_release); return NULL;
}
static void shaders_start(void) {
    pthread_t t; atomic_store(&g_shaders, SH_MAKING);
    if (!pthread_create(&t, NULL, shaders_make, NULL)) pthread_detach(t);
    else { memory_short(VK_ERROR_OUT_OF_HOST_MEMORY, "a thread for its shaders"); atomic_store(&g_shaders, SH_NONE); }
}

// ---------------- the images, the sets and the uniform blocks of one picture size ----------------
typedef struct { uint32_t input_offset[2], first_gamma, first_delta, colour_kind, hdr; float flow_inverse, time, ui_threshold; uint32_t pad[3]; } fg_block;   // the shaders' uniform block
_Static_assert(sizeof(fg_block) == 48, "the shaders' uniform block is 48 bytes");
enum { SLOTS = 16, HOLD = 30 };   // HOLD: a new picture size is built for once this many frames had it (a game that scales its resolution changes it all the time)
typedef struct { uint32_t w, h; int flow; VkFormat fmt; } fg_size;
static struct {
    int built; fg_size size, next; int next_n; fg_plan plan; uint64_t frame;   // frame: game frames since the history began
    VkImage img[FG_MAXIMG]; VkImageView view[FG_MAXIMG]; VkDeviceMemory mem; int fresh;   // fresh: the images have no layout yet
    VkDescriptorPool pool; VkDescriptorSet set[FG_MAXPASS][FG_HISTORY];
    VkBuffer blocks; VkDeviceMemory blocks_mem; uint8_t *blocks_at; uint32_t stride;
    vkimg_t result;
} g;
// the fences and command buffers, and each submission's GPU time for the log
static struct { VkCommandPool pool; VkCommandBuffer cb[SLOTS]; VkFence fence[SLOTS]; VkQueryPool times; uint8_t timed[SLOTS]; uint32_t at; uint64_t ticks; uint32_t frames, made; } g_run;

static uint32_t block_at(int time, int k, int n, int flag) {   // time k of n
    if (time == FGT_START) { k = 0; n = 1; } else if (time == FGT_MIDDLE) { k = 1; n = 2; }
    return (uint32_t)(((n - 1) * (FG_MAXGEN + 1) + k) * FG_FLAGS + flag) * g.stride;
}
static VkResult blocks_fill(void) {
    if (!g.blocks_at) {
        uint32_t al = (uint32_t)V.props.limits.minUniformBufferOffsetAlignment; if (al < 16) al = 16;
        g.stride = (uint32_t)(sizeof(fg_block) + al - 1) / al * al;
        VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, (VkDeviceSize)g.stride * FG_FLAGS * (FG_MAXGEN + 1) * (FG_MAXGEN + 1), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, VK_SHARING_MODE_EXCLUSIVE};
        VkResult r = vkCreateBuffer(V.dev, &bi, NULL, &g.blocks); if (r) { g.blocks = VK_NULL_HANDLE; return r; }
        VkMemoryRequirements req; vkGetBufferMemoryRequirements(V.dev, g.blocks, &req);
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req.size, vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0)};
        if ((r = vkAllocateMemory(V.dev, &ai, NULL, &g.blocks_mem))) g.blocks_mem = VK_NULL_HANDLE;
        if (!r) r = vkBindBufferMemory(V.dev, g.blocks, g.blocks_mem, 0);
        if (!r) r = vkMapMemory(V.dev, g.blocks_mem, 0, VK_WHOLE_SIZE, 0, (void **)&g.blocks_at);
        if (r) {
            vkDestroyBuffer(V.dev, g.blocks, NULL); if (g.blocks_mem) vkFreeMemory(V.dev, g.blocks_mem, NULL);
            g.blocks = VK_NULL_HANDLE; g.blocks_mem = VK_NULL_HANDLE; g.blocks_at = NULL; return r;
        }
    }
    for (int n = 1; n <= FG_MAXGEN + 1; n++) for (int k = 0; k < n; k++) for (int f = 0; f < FG_FLAGS; f++) {
        fg_block b = {.first_gamma = f == FGF_FIRST_GAMMA, .first_delta = f == FGF_FIRST_DELTA, .flow_inverse = 100.0f / g.size.flow, .time = (float)k / n, .ui_threshold = 0.5f};
        memcpy(g.blocks_at + block_at(FGT_MOMENT, k, n, f), &b, sizeof b);
    }
    return VK_SUCCESS;
}
static void images_drop(void) {   // the queue is idle
    if (g.result.full) vkDestroyImageView(V.dev, g.result.full, NULL);
    for (int i = 0; i < FG_MAXIMG; i++) { if (g.view[i]) vkDestroyImageView(V.dev, g.view[i], NULL); if (g.img[i]) vkDestroyImage(V.dev, g.img[i], NULL); g.view[i] = VK_NULL_HANDLE; g.img[i] = VK_NULL_HANDLE; }
    if (g.mem) vkFreeMemory(V.dev, g.mem, NULL);
    g.mem = VK_NULL_HANDLE; memset(&g.result, 0, sizeof g.result); g.built = 0; g.frame = 0;
}
static VkResult images_make(VkDeviceSize *total) {
    static const VkFormat FMT[] = {[FGI_FRAME] = VK_FORMAT_R8G8B8A8_UNORM, [FGI_RESULT] = VK_FORMAT_R8G8B8A8_UNORM, [FGI_NONE] = VK_FORMAT_R8G8B8A8_UNORM,
                                   [FGI_R8] = VK_FORMAT_R8_UNORM, [FGI_RGBA8] = VK_FORMAT_R8G8B8A8_UNORM, [FGI_RGBA16F] = VK_FORMAT_R16G16B16A16_SFLOAT};
    static const VkImageUsageFlags USE[] = {[FGI_FRAME] = VK_IMAGE_USAGE_TRANSFER_DST_BIT, [FGI_RESULT] = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, [FGI_NONE] = VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                                            [FGI_R8] = VK_IMAGE_USAGE_STORAGE_BIT, [FGI_RGBA8] = VK_IMAGE_USAGE_STORAGE_BIT, [FGI_RGBA16F] = VK_IMAGE_USAGE_STORAGE_BIT};
    VkDeviceSize at[FG_MAXIMG], end = 0; uint32_t bits = ~0u; VkResult r = VK_SUCCESS;
    for (int i = 0; i < g.plan.nimg; i++) {
        const fg_image *m = &g.plan.img[i]; int picture = m->kind == FGI_FRAME || m->kind == FGI_RESULT;
        // the frames and the result have the game picture's own sRGB-ness, so a blit moves the bytes as they are; the shaders see those bytes through a UNORM view
        VkFormat own = picture ? g.size.fmt : FMT[m->kind], list[2] = {own, FMT[m->kind]}; int two = own != FMT[m->kind];
        VkImageFormatListCreateInfo fl = {VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO, NULL, 2, list};
        VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, two ? &fl : NULL, two ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT : 0, VK_IMAGE_TYPE_2D, own,
            {m->w, m->h, 1}, 1, 1, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL, USE[m->kind] | VK_IMAGE_USAGE_SAMPLED_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED};
        if ((r = vkCreateImage(V.dev, &ci, NULL, &g.img[i]))) { g.img[i] = VK_NULL_HANDLE; return r; }
        VkMemoryRequirements req; vkGetImageMemoryRequirements(V.dev, g.img[i], &req);
        at[i] = (end + req.alignment - 1) / req.alignment * req.alignment; end = at[i] + req.size; bits &= req.memoryTypeBits;
    }
    if (!bits) return VK_ERROR_FEATURE_NOT_PRESENT;
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, end, vk_mem_type(bits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)};
    if ((r = vkAllocateMemory(V.dev, &ai, NULL, &g.mem))) { g.mem = VK_NULL_HANDLE; return r; }
    for (int i = 0; i < g.plan.nimg; i++) {
        if ((r = vkBindImageMemory(V.dev, g.img[i], g.mem, at[i]))) return r;
        VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, g.img[i], VK_IMAGE_VIEW_TYPE_2D, FMT[g.plan.img[i].kind], {0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        if ((r = vkCreateImageView(V.dev, &vi, NULL, &g.view[i]))) { g.view[i] = VK_NULL_HANDLE; return r; }
    }
    // the result as the present code takes a game picture; its view for super resolution is made here, sampled only: an sRGB view cannot have the image's storage use
    g.result = (vkimg_t){.img = g.img[FG_RESULT], .fmt = g.size.fmt, .vtype = VK_IMAGE_VIEW_TYPE_2D, .aspect = VK_IMAGE_ASPECT_COLOR_BIT, .w = g.size.w, .h = g.size.h, .d = 1, .layers = 1,
                         .levels = 1, .samples = 1, .layout = VK_IMAGE_LAYOUT_GENERAL};
    VkImageViewUsageCreateInfo vu = {VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO, NULL, VK_IMAGE_USAGE_SAMPLED_BIT};
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, &vu, 0, g.img[FG_RESULT], VK_IMAGE_VIEW_TYPE_2D, g.size.fmt, {0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if ((r = vkCreateImageView(V.dev, &vi, NULL, &g.result.full))) { g.result.full = VK_NULL_HANDLE; return r; }
    *total = end; return VK_SUCCESS;
}
static VkResult sets_make(void) {
    VkResult r;
    if (!g.pool) {   // the plan has the same passes at every size, so the pool is made once and emptied for the next size
        uint32_t n[4] = {0};
        for (int p = 0; p < g.plan.npass; p++) { const fg_pass *a = &g.plan.pass[p]; const fg_shader *s = &FG_SHADER[a->shader]; n[0] += (uint32_t)a->turns * s->ubo; n[1] += (uint32_t)a->turns * s->samplers; n[2] += (uint32_t)a->turns * s->in; n[3] += (uint32_t)a->turns * s->out; }
        VkDescriptorPoolSize ps[4] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, n[0]}, {VK_DESCRIPTOR_TYPE_SAMPLER, n[1]}, {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, n[2]}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, n[3]}};
        VkDescriptorPoolCreateInfo pi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, (uint32_t)g.plan.nset, 4, ps};
        if ((r = vkCreateDescriptorPool(V.dev, &pi, NULL, &g.pool))) { g.pool = VK_NULL_HANDLE; return r; }
    } else if ((r = vkResetDescriptorPool(V.dev, g.pool, 0))) return r;
    for (int p = 0; p < g.plan.npass; p++) for (int t = 0; t < g.plan.pass[p].turns; t++) {
        const fg_pass *a = &g.plan.pass[p]; const fg_shader *s = &FG_SHADER[a->shader]; VkDescriptorSet set;
        VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, g.pool, 1, &g_sh.set[a->shader]};
        if ((r = vkAllocateDescriptorSets(V.dev, &ai, &set))) return r;
        g.set[p][t] = set;
        VkDescriptorBufferInfo bi = {g.blocks, 0, sizeof(fg_block)}; VkDescriptorImageInfo ii[FG_MAXIN + FG_MAXOUT]; VkWriteDescriptorSet w[1 + FG_MAXIN + FG_MAXOUT]; uint32_t nw = 0, ni = 0;
        if (s->ubo) w[nw++] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, set, 0, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, NULL, &bi};
        for (uint32_t k = 0; k < s->in; k++, ni++) { ii[ni] = (VkDescriptorImageInfo){VK_NULL_HANDLE, g.view[a->in[t][k]], VK_IMAGE_LAYOUT_GENERAL};
            w[nw++] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, set, 32 + k, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &ii[ni]}; }
        for (uint32_t k = 0; k < s->out; k++, ni++) { ii[ni] = (VkDescriptorImageInfo){VK_NULL_HANDLE, g.view[a->out[t][k]], VK_IMAGE_LAYOUT_GENERAL};
            w[nw++] = (VkWriteDescriptorSet){VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, set, 48 + k, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &ii[ni]}; }
        vkUpdateDescriptorSets(V.dev, nw, w, 0, NULL);
    }
    return VK_SUCCESS;
}
static void queue_idle(void) { pthread_mutex_lock(&g_vk_queue_mu); vkQueueWaitIdle(V.q); pthread_mutex_unlock(&g_vk_queue_mu); }
static int size_build(const fg_size *s) {
    if (g.img[0]) { queue_idle(); images_drop(); }
    g.size = *s; g.next_n = 0; fg_plan_make(&g.plan, s->w, s->h, s->flow);
    VkDeviceSize total = 0; VkResult r = blocks_fill(); if (!r) r = images_make(&total); if (!r) r = sets_make();
    if (r) { images_drop(); if (!memory_short(r, "its images")) FG_FAIL(213, "its images for %ux%u: %d", s->w, s->h, r); return 0; }   // (nothing used them yet)
    g.built = g.fresh = 1; g.frame = 0;
    VKLOG("frame generation: %ux%u, motion searched at %d%%, %.1f MB, %d passes a game frame and %d a generated one", s->w, s->h, s->flow, total / 1048576.0, g.plan.nshared, g.plan.npass - g.plan.nshared);
    return 1;
}

// ---------------- running it ----------------
static int run_init(void) {
    if (g_run.pool) return 1;
    VkCommandPoolCreateInfo pi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, V.qf};
    VkResult r = vkCreateCommandPool(V.dev, &pi, NULL, &g_run.pool); if (r) g_run.pool = VK_NULL_HANDLE;
    VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, g_run.pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, SLOTS};
    if (!r) r = vkAllocateCommandBuffers(V.dev, &ai, g_run.cb);
    VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, VK_FENCE_CREATE_SIGNALED_BIT};
    for (int i = 0; !r && i < SLOTS; i++) if ((r = vkCreateFence(V.dev, &fi, NULL, &g_run.fence[i]))) g_run.fence[i] = VK_NULL_HANDLE;
    VkQueryPoolCreateInfo qi = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, NULL, 0, VK_QUERY_TYPE_TIMESTAMP, SLOTS * 2, 0};
    if (!r && (!V.props.limits.timestampComputeAndGraphics || vkCreateQueryPool(V.dev, &qi, NULL, &g_run.times))) g_run.times = VK_NULL_HANDLE;   // (only the log needs it)
    if (!r) return 1;
    for (int i = 0; i < SLOTS; i++) if (g_run.fence[i]) { vkDestroyFence(V.dev, g_run.fence[i], NULL); g_run.fence[i] = VK_NULL_HANDLE; }
    if (g_run.pool) { vkDestroyCommandPool(V.dev, g_run.pool, NULL); g_run.pool = VK_NULL_HANDLE; }   // (its command buffers go with it)
    if (!memory_short(r, "its command buffers")) FG_FAIL(214, "its command buffers: %d", r);
    return 0;
}
static VkCommandBuffer run_begin(uint32_t *slot) {
    uint32_t s = *slot = g_run.at++ % SLOTS; VkCommandBuffer cb = g_run.cb[s];
    VkResult r = vkWaitForFences(V.dev, 1, &g_run.fence[s], VK_TRUE, UINT64_MAX); if (r) { FG_FAIL(215, "waiting for the GPU: %d", r); return VK_NULL_HANDLE; }
    if (g_run.timed[s]) { uint64_t t[2]; if (!vkGetQueryPoolResults(V.dev, g_run.times, s * 2, 2, sizeof t, t, sizeof *t, VK_QUERY_RESULT_64_BIT) && t[1] > t[0]) g_run.ticks += t[1] - t[0]; g_run.timed[s] = 0; }
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT}; vkBeginCommandBuffer(cb, &bi);
    vk_img_barrier_all(cb);   // after everything submitted before on this queue: the game's frame, the passes before, the present that read the last result
    if (g_run.times) { vkCmdResetQueryPool(cb, g_run.times, s * 2, 2); vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_run.times, s * 2); }
    return cb;
}
static int run_end(VkCommandBuffer cb, uint32_t s) {
    if (g_run.times) vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_run.times, s * 2 + 1);
    vk_img_barrier_all(cb);
    VkResult r = vkEndCommandBuffer(cb); if (r) { FG_FAIL(216, "recording: %d", r); return 0; }
    vkResetFences(V.dev, 1, &g_run.fence[s]); VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cb, 0, NULL};
    pthread_mutex_lock(&g_vk_queue_mu); r = vkQueueSubmit(V.q, 1, &si, g_run.fence[s]); pthread_mutex_unlock(&g_vk_queue_mu);
    if (r) { FG_FAIL(217, "submitting: %d", r); return 0; }   // (its fence stays unsignalled, and nothing waits for it again: g_dead)
    g_run.timed[s] = g_run.times != VK_NULL_HANDLE; return 1;
}
static void passes_run(VkCommandBuffer cb, int first, int end, int k, int n) {
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT};
    for (int p = first; p < end; p++) {
        const fg_pass *a = &g.plan.pass[p]; int sh = a->shader;
        if (p > first && a->stage != a[-1].stage) vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
        uint32_t off = block_at(a->time, k, n, a->flag);
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_sh.pipe[sh]);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, g_sh.layout[sh], 0, 1, &g.set[p][g.frame % a->turns], FG_SHADER[sh].ubo, &off);
        vkCmdDispatch(cb, a->gx, a->gy, 1);
    }
}
static void images_first_use(VkCommandBuffer cb) {
    static VkImageMemoryBarrier b[FG_MAXIMG]; VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    for (int i = 0; i < g.plan.nimg; i++) b[i] = (VkImageMemoryBarrier){VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
        VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, g.img[i], all};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, (uint32_t)g.plan.nimg, b);
    VkClearColorValue zero = {{0, 0, 0, 0}}; vkCmdClearColorImage(cb, g.img[FG_NONE], VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &all);
    g.fresh = 0;
}
// One game frame, given by the game at `at` (ns) with this period: its picture (crop: the part shown, NULL for all of it) goes in and the shared passes run. 1 when
// pictures between it and the one before can be made
int vk_framegen_frame(vkimg_t *im, const int crop[4], uint64_t at, double period) {
    static uint64_t last; if (!fg_follows(last, at, period)) vk_framegen_rest(); last = at;
    if (atomic_load(&g_dead) || im->samples != 1) return 0;
    int sh = atomic_load_explicit(&g_shaders, memory_order_acquire); if (sh == SH_MAKING) return 0;   // the game is shown as it is until they are made
    if (atomic_load(&g_short) && now_ns() < atomic_load(&g_again)) return 0;
    if (sh == SH_NONE) { shaders_start(); return 0; }
    int x = 0, y = 0, w = (int)im->w, h = (int)im->h; if (crop && crop[2] > 0 && crop[3] > 0) { x = crop[0]; y = crop[1]; w = crop[2]; h = crop[3]; }
    int srgb = im->fmt == VK_FORMAT_R8G8B8A8_SRGB || im->fmt == VK_FORMAT_B8G8R8A8_SRGB || im->fmt == VK_FORMAT_A8B8G8R8_SRGB_PACK32;   // (as present_window picks the swapchain's)
    fg_size s = {(uint32_t)w, (uint32_t)h, dm_video_flow(), srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM};
    if (!run_init()) return 0;
    if (!g.built || s.fmt != g.size.fmt) { if (!size_build(&s)) return 0; }
    else if (s.w == g.size.w && s.h == g.size.h && s.flow == g.size.flow) g.next_n = 0;
    else {   // another size: until it has held, the picture is scaled into the images there are
        if (!g.next_n || s.w != g.next.w || s.h != g.next.h || s.flow != g.next.flow) { g.next = s; g.next_n = 0; }
        if (++g.next_n >= HOLD && !size_build(&s)) return 0;
    }
    uint32_t slot; VkCommandBuffer cb = run_begin(&slot); if (!cb) return 0;
    if (g.fresh) images_first_use(cb);
    if (im->layout == VK_IMAGE_LAYOUT_UNDEFINED) {   // an imported frame buffer, first shown (as in present_window)
        VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL,
            VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, im->img, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b); im->layout = VK_IMAGE_LAYOUT_GENERAL;
    }
    // rows stay in the game's order (vk_window_bottom_up), so the result is shown the way the game's own picture is
    int same = s.w == g.size.w && s.h == g.size.h;
    VkImageBlit b = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{x, y, 0}, {x + w, y + h, 1}}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {(int)g.size.w, (int)g.size.h, 1}}};
    vkCmdBlitImage(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, g.img[FG_FRAME0 + g.frame % 2], VK_IMAGE_LAYOUT_GENERAL, 1, &b, same ? VK_FILTER_NEAREST : VK_FILTER_LINEAR);
    vk_img_barrier_all(cb);
    passes_run(cb, 0, g.frame + 1 < FG_HISTORY ? g.plan.nown : g.plan.nshared, 0, 1);   // (no history to compare yet: only this frame's features)
    if (!run_end(cb, slot)) return 0;
    atomic_store(&g_short, 0);   // everything is made
    if (++g_run.frames == 600) {
        VKLOG("[perf] frame generation: %.1f generated a game frame, %.2f ms of GPU a game frame (last 600)", g_run.made / 600.0, g_run.ticks * (double)V.props.limits.timestampPeriod / 6e8);
        g_run.frames = g_run.made = 0; g_run.ticks = 0;
    }
    return ++g.frame >= FG_HISTORY;   // the shared passes compare 3 frames
}
// The picture at k/n of the way from the frame before the last vk_framegen_frame's to it (0 < k < n <= 4); the next call reuses the image. NULL: not made
vkimg_t *vk_framegen_between(int k, int n) {
    if (atomic_load(&g_dead) || !g.built || g.frame < FG_HISTORY || k < 1 || k >= n || n > FG_MAXGEN + 1) return NULL;
    uint32_t slot; VkCommandBuffer cb = run_begin(&slot); if (!cb) return NULL;
    g.frame--; passes_run(cb, g.plan.nshared, g.plan.npass, k, n); g.frame++;   // (the sets of the frame that vk_framegen_frame has already counted)
    if (!run_end(cb, slot)) return NULL;
    g_run.made++; return &g.result;
}
void vk_framegen_rest(void) { g.frame = 0; }   // the next frame does not follow the last one given: the history starts again
void vk_framegen_off(void) {   // the player turned it off: its memory goes back, the pipelines stay
    if (!g.img[0]) return;
    queue_idle(); images_drop(); g_run.frames = g_run.made = 0; g_run.ticks = 0; VKLOG("frame generation off");
}
