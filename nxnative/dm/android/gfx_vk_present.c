// Android port, Vulkan backend: presentation (see gfx_vk.h).
// With a window (the app's ANativeWindow, dm_front_window): the game's swap chain texture is scaled into a Vulkan swapchain image (aspect kept, black borders) and
// presented with FIFO (vsync) pacing. Headless (dmhost from adb shell): frames are counted, and DM_VK_SHOT=n1,n2,... writes those presented frames as PPM files to
// DM_VK_SHOT_DIR (default DM_ROOT), which is how a run without a screen is checked.
#include "gfx_vk.h"
#include "gfx_vk_lsfg.h"
#include "dm_pacing.h"   // the frame-pacing policy
#include <android/native_window.h>
#include <jni.h>
#include <errno.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include "overlay_layout.h"
#include "pixel_font.h"
#include "overlay_vert.spv.h"
#include "overlay_frag.spv.h"
#include "rot_vert.spv.h"
#include "rot_frag.spv.h"
static int framegen_display_clock(void);
#include "sr_vert.spv.h"
#include "sr_frag.spv.h"

__attribute__((weak)) ANativeWindow *dm_front_window(void) { return NULL; }
__attribute__((weak)) int dm_external_active(void) { return 0; }
__attribute__((weak)) int dm_overlay_dpi(void) { return 0; }
static uint64_t g_presents;
// Vulkan present IDs include generated frames and overlay redraws; only real frames have NVN tickets.
enum { PRES_TIMES = 64 };
static struct { uint64_t ticket, ns, ready_ns; } g_pres_t[PRES_TIMES];
static struct { uint32_t id; uint64_t ticket; int generated; } g_pres_ids[PRES_TIMES];
static pthread_mutex_t g_pres_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_pres_recorded;   // display times recorded so far (present_time_record): none after 240 presents with display timing on, the hand-over time stands in
static uint64_t g_real_displayed, g_generated_displayed;   // excludes pause menu redraws
static struct { uint64_t total_ns, max_ns; unsigned samples; } g_real_latency;   // driver feedback, under g_present_mu
// The latency from the game's present to its frame on screen (issue #147), in stages: queued for the present thread, waiting for a swapchain image, the blit
// and the present call, and held by the display (its desired time, the compositor's latch, the vsync). Every 600 frames with a display time, one line
// "[perf] latency" (p50 / p90 ms). The stamps are CLOCK_MONOTONIC, the clock of VK_GOOGLE_display_timing's actual present time
static struct { uint64_t ticket, call, deq, acq, qp; } g_lat[PRES_TIMES];
static uint64_t lat_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static void lat_mark(uint64_t ticket, int stage) {   // stage 1: the present thread takes the frame, 2: it has a swapchain image, 3: vkQueuePresentKHR returned
    if (!ticket) return;
    uint64_t t = lat_now(); pthread_mutex_lock(&g_pres_mu);
    typeof(g_lat[0]) *l = &g_lat[ticket % PRES_TIMES];
    if (l->ticket == ticket) { if (stage == 1) l->deq = t; else if (stage == 2) l->acq = t; else l->qp = t; }
    pthread_mutex_unlock(&g_pres_mu);
}
static int lat_cmp(const void *a, const void *b) { float x = *(const float *)a, y = *(const float *)b; return x < y ? -1 : x > y; }
static void lat_add(const typeof(g_lat[0]) *l, uint64_t shown) {   // under g_pres_mu
    enum { N = 600 }; static float s[5][N]; static int n;
    if (!l->deq || !l->acq || !l->qp || shown < l->qp || l->qp < l->acq || l->acq < l->deq || l->deq < l->call) return;
    s[0][n] = (float)(shown - l->call) / 1e6f; s[1][n] = (float)(l->deq - l->call) / 1e6f; s[2][n] = (float)(l->acq - l->deq) / 1e6f;
    s[3][n] = (float)(l->qp - l->acq) / 1e6f; s[4][n] = (float)(shown - l->qp) / 1e6f;
    if (++n < N) return;
    n = 0; float p[5][2];
    for (int i = 0; i < 5; i++) { qsort(s[i], N, sizeof s[i][0], lat_cmp); p[i][0] = s[i][N / 2]; p[i][1] = s[i][N * 9 / 10]; }
    VKLOG("[perf] latency (last %d frames, p50 / p90 ms): present call to on screen %.1f / %.1f; queued for the present thread %.1f / %.1f, waiting for a swapchain image %.1f / %.1f, "
          "blit and present call %.1f / %.1f, held for the display %.1f / %.1f", N, p[0][0], p[0][1], p[1][0], p[1][1], p[2][0], p[2][1], p[3][0], p[3][1], p[4][0], p[4][1]);
}
static void present_time_begin(uint64_t ticket, uint64_t ns, uint64_t ready_ns) {   // ns: the time to report now (no display times on this device), or 0 for the display's
    pthread_mutex_lock(&g_pres_mu);
    g_pres_t[ticket % PRES_TIMES] = (typeof(g_pres_t[0])){ticket, ns, ready_ns};
    g_lat[ticket % PRES_TIMES] = (typeof(g_lat[0])){ticket, lat_now(), 0, 0, 0};
    pthread_mutex_unlock(&g_pres_mu);
}
static void present_time_map(uint32_t id, uint64_t ticket, int generated) {   // under g_present_mu
    g_pres_ids[id % PRES_TIMES] = (typeof(g_pres_ids[0])){id, ticket, generated};
}
static void present_time_record(uint32_t id, uint64_t ns) {   // the present thread, under g_present_mu
    typeof(g_pres_ids[0]) *m = &g_pres_ids[id % PRES_TIMES];
    if (m->id != id || !ns) return;
    uint64_t ticket = m->ticket;
    if (m->generated) ++g_generated_displayed;
    else if (ticket) ++g_real_displayed;
    m->ticket = 0;
    m->generated = 0;
    if (!ticket) return;
    pthread_mutex_lock(&g_pres_mu);
    typeof(g_pres_t[0]) *p = &g_pres_t[ticket % PRES_TIMES];
    if (p->ticket == ticket) {
        p->ns = ns;
        if (p->ready_ns && ns >= p->ready_ns) {
            uint64_t latency = ns - p->ready_ns;
            g_real_latency.total_ns += latency;
            if (latency > g_real_latency.max_ns) g_real_latency.max_ns = latency;
            ++g_real_latency.samples;
        }
    }
    if (g_lat[ticket % PRES_TIMES].ticket == ticket) lat_add(&g_lat[ticket % PRES_TIMES], ns);
    pthread_mutex_unlock(&g_pres_mu); g_pres_recorded++;
}
static void present_time_reset(void) {   // the old swapchain's pending results cannot describe the new one
    memset(g_pres_ids, 0, sizeof g_pres_ids);
    pthread_mutex_lock(&g_pres_mu); memset(g_pres_t, 0, sizeof g_pres_t); pthread_mutex_unlock(&g_pres_mu);
}
static double present_time_get(uint64_t ticket) {
    pthread_mutex_lock(&g_pres_mu);
    typeof(g_pres_t[0]) *p = &g_pres_t[ticket % PRES_TIMES];
    double t = ticket && p->ticket == ticket ? p->ns / 1e9 : 0;
    pthread_mutex_unlock(&g_pres_mu);
    return t;
}
static VkSurfaceKHR g_surf; static VkSwapchainKHR g_swap; static VkImage g_simg[8]; static uint32_t g_nsimg; static VkExtent2D g_sext; static VkFormat g_sfmt;
static uint64_t g_real_presented, g_generated_presented;   // successful hand-overs, not measured display times
// The swapchain's format follows the window texture's sRGB-ness: a blit from an sRGB image into a UNORM one decodes to linear and stores that unencoded, which darkened the whole
// picture (Donkey Kong Country Returns HD presents RGBA8_SRGB, NVN format 0x38; issue #4). The Switch scans the window texture's bytes out as they are, and an SRGB -> SRGB blit
// decodes and encodes them again. UNORM games keep the UNORM swapchain. The overlay drawn after the blit is encoded too in an sRGB swapchain, so it shows a little lighter there
static VkFormat g_want = VK_FORMAT_R8G8B8A8_UNORM;
static VkSemaphore g_acq[8], g_done_sem[8]; static VkFence g_pfence[8]; static VkCommandPool g_ppool; static VkCommandBuffer g_pcb[8]; static uint32_t g_pi;
static ANativeWindow *g_win;
static VkImageView g_sview[8];
// Where the game's picture lies in the window (fractions: x, y, width, height; black borders around it with Fit), for the front end's touch points, which hle_touch.c
// takes relative to the picture: normalized by the whole window, a tap in Unpacking's 3040x1904 window (97 px borders) was off by up to 5% of the height. Signed:
// Display's Fill puts the picture's corner outside the window (overlay_layout.h ov_fit)
static _Atomic int32_t g_pic[4] = {0, 0, 1 << 20, 1 << 20};
static void vk_pic_set(float x, float y, float w, float h) { atomic_store(&g_pic[0], (int32_t)lroundf(x * (1 << 20))); atomic_store(&g_pic[1], (int32_t)lroundf(y * (1 << 20))); atomic_store(&g_pic[2], (int32_t)lroundf(w * (1 << 20))); atomic_store(&g_pic[3], (int32_t)lroundf(h * (1 << 20))); }
void dm_picture_rect(float r[4]) { for (int i = 0; i < 4; i++) r[i] = (float)atomic_load(&g_pic[i]) / (1 << 20); }
__attribute__((weak)) int dm_overlay_visible(void) { return 0; }
__attribute__((weak)) float dm_overlay_scale(void) { return 1; }
__attribute__((weak)) void dm_overlay_knob(int stick, float *dx, float *dy) { (void)stick; *dx = *dy = 0; }
__attribute__((weak)) int dm_overlay_display(void) { return OV_FIT; }   // front_android.c: the pause menu's Display (settings.txt display=)
__attribute__((weak)) int dm_overlay_stick_zone(void) { return 0; }   // front_android.c: the pause menu's Stick area (settings.txt stick_zone=)
__attribute__((weak)) int dm_overlay_stick_at(int stick, float W, float H, float b[4]) { (void)stick; (void)W; (void)H; (void)b; return 0; }
__attribute__((weak)) int64_t dm_overlay_pressed(int ctl, uint64_t bit) { (void)ctl; (void)bit; return 0; }
__attribute__((weak)) int dm_menu_state(void) { return -1; }
__attribute__((weak)) int dm_menu_scroll_position(void) { return 0; }
__attribute__((weak)) int dm_menu_audio_available(void) { return 0; }
__attribute__((weak)) int dm_menu_btn_available(void) { return 1; }
__attribute__((weak)) int dm_menu_btn_autohide(void) { return 0; }
__attribute__((weak)) float dm_menu_btn_fade(int64_t now) { (void)now; return 1.0f; }
__attribute__((weak)) int dm_fps_opts(void) { return FPSO_DEFAULT; }   // front_android.c: the counter's options, packed (overlay_layout.h fpso_*)
__attribute__((weak)) int dm_menu_external_size_available(void) { return 0; }
__attribute__((weak)) int dm_overlay_fps(void) { return 0; }   // front_android.c: the pause menu's Show FPS
__attribute__((weak)) int dm_framegen_enabled(void) { return 0; }
__attribute__((weak)) int dm_framegen_target(void) { return 0; }
__attribute__((weak)) void dm_framegen_window_mode(int uncapped) { (void)uncapped; }
void dm_perf_framegen_rate(int fps);
__attribute__((weak)) int dm_game_held(void) { return 0; }
__attribute__((weak)) int dm_overlay_sr(void) { return 0; }   // front_android.c: the pause menu's Super resolution (settings.txt sr=)
__attribute__((weak)) int dm_overlay_sharp(void) { return 0; }   // front_android.c: and its Sharpness (settings.txt sharpness=, percent)
__attribute__((weak)) int dm_save_note(char *out, int cap) { if (cap > 0) out[0] = 0; return OVX_IDLE; }   // front_android.c: the save manager's rows
__attribute__((weak)) int dm_save_rows(ov_srow rows[OVM_VIEW_ROWS]) { (void)rows; return 0; }
__attribute__((weak)) int dm_overlay_custom(int layout, int ctl, float *x, float *y, float *s) { (void)layout; (void)ctl; (void)x; (void)y; *s = 1; return 0; }
__attribute__((weak)) int dm_overlay_custom_ver(void) { return 0; }
__attribute__((weak)) int dm_overlay_hidden(int layout, int ctl) { (void)layout; (void)ctl; return 0; }
__attribute__((weak)) int dm_overlay_off(int layout, int ctl) { (void)layout; (void)ctl; return 0; }
__attribute__((weak)) float dm_overlay_opacity(void) { return 0.6f; }
__attribute__((weak)) int dm_overlay_layout(void) { return 0; }
__attribute__((weak)) int dm_text_entry(char *title, int tcap, char *text, int xcap, int *sel, int *shift) { (void)title; (void)tcap; (void)text; (void)xcap; (void)sel; (void)shift; return 0; }
__attribute__((weak)) int dm_ui_zh(void) { return 0; }
__attribute__((weak)) int dm_touch_passthrough(void) { return 0; }
static void pace_reset(void); static void ov_fb_drop(void);
extern pthread_mutex_t g_vk_queue_mu;
void dm_perf_window(ANativeWindow *w, double fps);
// Pre-rotation. A landscape window on a panel whose own orientation is portrait (the Retroid Pocket 5: 1080x1920, the window 1920x1080, currentTransform
// ROTATE_90) left the turn to Android's compositor, and its display hardware does not rotate such a layer: SurfaceFlinger composited it on the GPU every
// frame ("CLIENT", "ROT_90" in its layer table) and showed a new frame only every second vsync, 30 fps on screen whatever the game made. With the surface's
// rotation as the swapchain's preTransform the images are in the panel's orientation and the display shows them as they are: the frame is composed as before
// (blit and overlay) into an image in the window's orientation (g_rot.img), and one draw (shaders/rot.*) copies it turned into the swapchain image.
// DM_VK_PRETRANSFORM=0 (at the next swapchain) leaves the turn to the compositor; it needs dynamic rendering, else the compositor turns it as before
static VkSurfaceTransformFlagBitsKHR g_pre = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;   // the swapchain's preTransform
static VkExtent2D g_next;   // the swapchain images' extent: the window's (g_sext), or the panel's orientation when pre-rotated
static struct { VkImage img; VkDeviceMemory mem; VkImageView view; VkDescriptorSetLayout dsl; VkPipelineLayout layout; VkDescriptorPool pool; VkDescriptorSet set;
                VkSampler samp; VkPipeline pipe; VkFormat pfmt; } g_rot;
static void rot_drop_image(void) {
    if (g_rot.view) vkDestroyImageView(V.dev, g_rot.view, NULL);
    if (g_rot.img) vkDestroyImage(V.dev, g_rot.img, NULL);
    if (g_rot.mem) vkFreeMemory(V.dev, g_rot.mem, NULL);
    g_rot.view = VK_NULL_HANDLE; g_rot.img = VK_NULL_HANDLE; g_rot.mem = VK_NULL_HANDLE;
}
static void swap_destroy(void) {
    pace_reset();
    present_time_reset();
    if (g_swap) { pthread_mutex_lock(&g_vk_queue_mu); vkQueueWaitIdle(V.q); pthread_mutex_unlock(&g_vk_queue_mu);
                  vk_lsfg_destroy(); ov_fb_drop(); for (uint32_t i = 0; i < g_nsimg; i++) if (g_sview[i]) { vkDestroyImageView(V.dev, g_sview[i], NULL); g_sview[i] = VK_NULL_HANDLE; }
                  for (uint32_t i = 0; i < g_nsimg; i++) { vkDestroySemaphore(V.dev, g_done_sem[i], NULL); g_done_sem[i] = VK_NULL_HANDLE; }
                  vkDestroySwapchainKHR(V.dev, g_swap, NULL); g_swap = VK_NULL_HANDLE; rot_drop_image(); g_pre = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR; }
    if (g_surf) { vkDestroySurfaceKHR(V.inst, g_surf, NULL); g_surf = VK_NULL_HANDLE; }
}
// The objects of the rotated copy: the pipeline (once per swapchain format) and the image the frame is composed into (the window's size); 0 = not available
static int rot_setup(void) {
    if (!g_rot.dsl) {
        VkDescriptorSetLayoutBinding b = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
        VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 1, &b};
        VkPushConstantRange pr = {VK_SHADER_STAGE_VERTEX_BIT, 0, 6 * sizeof(float)};
        VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1}; VkDescriptorPoolCreateInfo pi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, 1, 1, &ps};
        VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, NULL, 0, VK_FILTER_NEAREST, VK_FILTER_NEAREST, VK_SAMPLER_MIPMAP_MODE_NEAREST,
            VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
        VkResult r = vkCreateDescriptorSetLayout(V.dev, &li, NULL, &g_rot.dsl);
        VkPipelineLayoutCreateInfo pl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &g_rot.dsl, 1, &pr};
        if (!r) r = vkCreatePipelineLayout(V.dev, &pl, NULL, &g_rot.layout);
        if (!r) r = vkCreateDescriptorPool(V.dev, &pi, NULL, &g_rot.pool);
        VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, g_rot.pool, 1, &g_rot.dsl};
        if (!r) r = vkAllocateDescriptorSets(V.dev, &ai, &g_rot.set);
        if (!r) r = vkCreateSampler(V.dev, &si, NULL, &g_rot.samp);
        if (r) { VKRED_ONCE(110, "pre-rotation: descriptor set, layout or sampler: %d; the compositor turns the picture", r); return 0; }
    }
    if (g_rot.pfmt != g_sfmt) {
        if (g_rot.pipe) { vkDestroyPipeline(V.dev, g_rot.pipe, NULL); g_rot.pipe = VK_NULL_HANDLE; }
        VkShaderModule vm = VK_NULL_HANDLE, fm = VK_NULL_HANDLE;
        VkShaderModuleCreateInfo vc = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof rot_vert_spv, rot_vert_spv};
        VkShaderModuleCreateInfo fc = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof rot_frag_spv, rot_frag_spv};
        VkResult r = vkCreateShaderModule(V.dev, &vc, NULL, &vm); if (!r) r = vkCreateShaderModule(V.dev, &fc, NULL, &fm);
        VkPipelineShaderStageCreateInfo ss[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, vm, "main", NULL},
                                                {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fm, "main", NULL}};
        VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, 0};
        VkPipelineViewportStateCreateInfo vs = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, NULL, 1, NULL};
        VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, NULL, 0, 0, 0, VK_POLYGON_MODE_FILL, VK_CULL_MODE_NONE, VK_FRONT_FACE_COUNTER_CLOCKWISE, 0, 0, 0, 0, 1};
        VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0, VK_SAMPLE_COUNT_1_BIT};
        VkPipelineColorBlendAttachmentState ba = {0, 0, 0, 0, 0, 0, 0, 0xf};
        VkPipelineColorBlendStateCreateInfo cbs = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0, 0, 0, 1, &ba};
        VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR}; VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0, 2, dyn};
        VkPipelineRenderingCreateInfo rci = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, NULL, 0, 1, &g_sfmt};
        VkGraphicsPipelineCreateInfo ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &rci, 0, 2, ss, &vi, &ia, NULL, &vs, &rs, &ms, NULL, &cbs, &dy, g_rot.layout, VK_NULL_HANDLE};
        if (!r) r = vkCreateGraphicsPipelines(V.dev, V.pcache, 1, &ci, NULL, &g_rot.pipe);
        vk_pipeline_cache_changed();
        if (vm) vkDestroyShaderModule(V.dev, vm, NULL); if (fm) vkDestroyShaderModule(V.dev, fm, NULL);
        if (r) { g_rot.pipe = VK_NULL_HANDLE; VKRED_ONCE(111, "pre-rotation: pipeline for format %d: %d; the compositor turns the picture", g_sfmt, r); return 0; }
        g_rot.pfmt = g_sfmt;
    }
    rot_drop_image();
    VkImageCreateInfo ic = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D, g_sfmt, {g_sext.width, g_sext.height, 1}, 1, 1, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL,
        VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED};
    VkResult r = vkCreateImage(V.dev, &ic, NULL, &g_rot.img);
    VkMemoryRequirements rq = {0}; if (!r) vkGetImageMemoryRequirements(V.dev, g_rot.img, &rq);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, rq.size, vk_mem_type(rq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)};
    if (!r) r = vkAllocateMemory(V.dev, &ai, NULL, &g_rot.mem);
    if (!r) r = vkBindImageMemory(V.dev, g_rot.img, g_rot.mem, 0);
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, g_rot.img, VK_IMAGE_VIEW_TYPE_2D, g_sfmt, {0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if (!r) r = vkCreateImageView(V.dev, &vi, NULL, &g_rot.view);
    if (r) { rot_drop_image(); VKRED_ONCE(112, "pre-rotation: the %ux%u image: %d; the compositor turns the picture", g_sext.width, g_sext.height, r); return 0; }
    VkDescriptorImageInfo ii = {g_rot.samp, g_rot.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet wr = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, g_rot.set, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii};
    vkUpdateDescriptorSets(V.dev, 1, &wr, 0, NULL);
    return 1;
}
static int swap_make(void) {
    ANativeWindow *w = dm_front_window();
    if (w != g_win) { swap_destroy(); g_win = w; }
    if (!w) return 0;
    int ww = ANativeWindow_getWidth(w), wh = ANativeWindow_getHeight(w);
    if (g_swap && ww > 0 && wh > 0 && ((uint32_t)ww != g_sext.width || (uint32_t)wh != g_sext.height)) swap_destroy();
    if (g_swap) return 1;
    VkAndroidSurfaceCreateInfoKHR si = {VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR, NULL, 0, w};
    if (vkCreateAndroidSurfaceKHR(V.inst, &si, NULL, &g_surf)) return 0;
    VkSurfaceCapabilitiesKHR caps; vkGetPhysicalDeviceSurfaceCapabilitiesKHR(V.pd, g_surf, &caps);
    uint32_t nf = 0; vkGetPhysicalDeviceSurfaceFormatsKHR(V.pd, g_surf, &nf, NULL); VkSurfaceFormatKHR sf[32]; if (nf > 32) nf = 32; vkGetPhysicalDeviceSurfaceFormatsKHR(V.pd, g_surf, &nf, sf);
    g_sfmt = sf[0].format; for (uint32_t i = 0; i < nf; i++) if (sf[i].format == VK_FORMAT_R8G8B8A8_UNORM) g_sfmt = sf[i].format;
    for (uint32_t i = 0; i < nf; i++) if (sf[i].format == g_want) g_sfmt = g_want;   // the window texture's sRGB-ness (g_want), so the blit copies its bytes as they are
    if (g_sfmt != g_want) VKRED_ONCE(95, "the surface offers no format %d for the window texture: its picture is %s", g_want, g_want == VK_FORMAT_R8G8B8A8_SRGB ? "darker" : "lighter");
    g_sext = (VkExtent2D){(uint32_t)ANativeWindow_getWidth(w), (uint32_t)ANativeWindow_getHeight(w)};   // the window as it is now; Android's compositor rotates (identity transform)
    if (!g_sext.width || !g_sext.height) g_sext = caps.currentExtent;
    uint32_t n = caps.minImageCount < 3 ? 3 : caps.minImageCount; if (caps.maxImageCount && n > caps.maxImageCount) n = caps.maxImageCount;
    int want = 1; { const char *e = getenv("DM_VK_PRETRANSFORM"); if (e && *e) want = atoi(e) != 0; }
    VkSurfaceTransformFlagBitsKHR turn = (VkSurfaceTransformFlagBitsKHR)(caps.currentTransform & (VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR | VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR));
    g_pre = want && turn && (caps.supportedTransforms & turn) && V.has_dynrender && rot_setup() ? turn : VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    g_next = g_pre == VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR ? g_sext : (VkExtent2D){g_sext.height, g_sext.width};
    VkSwapchainCreateInfoKHR ci = {VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, NULL, 0, g_surf, n, g_sfmt, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR, g_next, 1,
        VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL, g_pre,
        (caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR) ? VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR : VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, VK_PRESENT_MODE_FIFO_KHR, 1, VK_NULL_HANDLE};
    VkResult r = vkCreateSwapchainKHR(V.dev, &ci, NULL, &g_swap);
    if (r) { VKLOG("[RED] swapchain creation failed: %d", r); swap_destroy(); return 0; }
    g_nsimg = 8; vkGetSwapchainImagesKHR(V.dev, g_swap, &g_nsimg, g_simg);
    VkSemaphoreCreateInfo sem = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    // A present's wait may outlive the submit fence. Reacquiring the same image releases its semaphore.
    for (uint32_t i = 0; i < g_nsimg; i++) { VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, g_simg[i], VK_IMAGE_VIEW_TYPE_2D, g_sfmt, {0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        VKCHK(vkCreateImageView(V.dev, &vi, NULL, &g_sview[i]));
        VKCHK(vkCreateSemaphore(V.dev, &sem, NULL, &g_done_sem[i])); }
    if (!g_ppool) {
        VkCommandPoolCreateInfo pci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, V.qf}; VKCHK(vkCreateCommandPool(V.dev, &pci, NULL, &g_ppool));
        VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, g_ppool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 8}; VKCHK(vkAllocateCommandBuffers(V.dev, &ai, g_pcb));
        for (int i = 0; i < 8; i++) {
            VKCHK(vkCreateSemaphore(V.dev, &sem, NULL, &g_acq[i]));
            VkFenceCreateInfo f = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, VK_FENCE_CREATE_SIGNALED_BIT}; VKCHK(vkCreateFence(V.dev, &f, NULL, &g_pfence[i]));
        }
    }
    if (g_pre != VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) VKLOG("swapchain %ux%u format %d, %u images, pre-rotated (transform %#x; the window %ux%u)", g_next.width, g_next.height, g_sfmt, g_nsimg, (unsigned)g_pre, g_sext.width, g_sext.height);
    else VKLOG("swapchain %ux%u format %d, %u images%s", g_sext.width, g_sext.height, g_sfmt, g_nsimg, turn ? " (the compositor turns the picture)" : "");
    return 1;
}
static void barrier(VkCommandBuffer cb, VkImage img, VkImageLayout from, VkImageLayout to) {
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, from, to,
        VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, img, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
}
// ---- the on-screen gamepad: rasterized on the CPU once per window size (half resolution), blended over each frame ----
// The texture is the static layer (w x h), a strip of sprites under it (sh rows) and the pause menu's panel under that (pw x ph). The sprites: each stick's
// knob, drawn every frame where the finger holds it; the menu button, drawn on its own at OV_MENU_ALPHA whether the gamepad is shown or not; a white disc, the
// glow over a pressed round button (a wider one glows in its own shape); a black block, the dimming behind the menu. sp: each sprite in the strip (centre x, y,
// half width and height, texels; 0 = none). The panel is rasterized again whenever the menu's state (dm_menu_state) changes. Under the panel, the frame rate
// counter's characters (OV_FPS_CHARS, gh rows: one cell each), from which the counter is put together on every present, so a changing number needs no upload.
// With a theme in the APK (overlay_theme.c), the gamepad is its sprites instead: an atlas per layout in a texture of its own (g_tt), uploaded once, every
// control drawn from it on each present; the procedural layer is then only the menu's panel, the dimming and the counter.
enum { SP_DISC = OV_N, SP_BLACK, SP_WHITE, SP_ACCENT, SP_GREEN, SP_AMBER, SP_RED, SP_GREY, SP_N };   // (black, white, accent: solid blocks, the dimming and the layout editor's frames; green, amber, red, grey: the frame-time graph's bars and target line)
#define OV_FPS_CHARS "0123456789 FPS-CBATOURNIQM.DELGVY渲染显示提交"   // (the temperature rows: "SOC 52C", "BAT 38C"; the driver row: "TURNIP 27.0.0", "QCOM 512.676.53", "NVIDIA ...", "ID 1AB2 ...")
static struct { VkImage img; VkDeviceMemory mem; VkImageView view; VkSampler samp; VkDescriptorSetLayout dsl; VkPipelineLayout layout; VkDescriptorPool pool; VkDescriptorSet set;
                VkPipeline pipe; VkFormat pfmt; uint32_t w, h, sh, pw, ph, gh, gs, gl, cpr, pad; int fk; VkBuffer up; VkDeviceMemory upm; uint8_t *px, *map; uint64_t panel; int uploaded, lay, cver; float sp[SP_N][4];
                VkRenderPass rp; VkFramebuffer fb[8]; VkImageView fbview[8]; VkExtent2D fbext[8]; } g_ov;
static struct { const ov_theme *t; VkImage img; VkDeviceMemory mem; VkImageView view; VkDescriptorSet set; VkBuffer up; VkDeviceMemory upm; uint32_t upk; int ready; } g_tt[2];   // per layout
// Without dynamic rendering (a Vulkan 1.1 / 1.2 device, V.has_dynrender) the overlay draws in a render pass object over the swapchain image: one pass for the swapchain's
// format (load and store, the image already in COLOR_ATTACHMENT_OPTIMAL), and a framebuffer per swapchain image, made again when its view or the extent changes
static VkRenderPass ov_rp(void) {
    static VkFormat fmt; if (g_ov.rp && fmt == g_sfmt) return g_ov.rp;
    if (g_ov.rp) { vkDestroyRenderPass(V.dev, g_ov.rp, NULL); g_ov.rp = VK_NULL_HANDLE; }   // the swapchain's format changed (g_want); swap_destroy dropped its framebuffers
    fmt = g_sfmt;
    VkAttachmentDescription a = {0, g_sfmt, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                 VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkAttachmentReference r = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sp = {0, VK_PIPELINE_BIND_POINT_GRAPHICS, 0, NULL, 1, &r, NULL, NULL, 0, NULL};
    VkRenderPassCreateInfo ci = {VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, NULL, 0, 1, &a, 1, &sp, 0, NULL};
    if (vkCreateRenderPass(V.dev, &ci, NULL, &g_ov.rp)) { VKRED_ONCE(93, "overlay render pass failed"); g_ov.rp = VK_NULL_HANDLE; }
    return g_ov.rp;
}
// every overlay framebuffer goes with the views or the pass it was made for: a view handle made again later may have the same value (ov_fb would take it for its own)
static void ov_fb_drop(void) { for (int i = 0; i < 8; i++) { if (g_ov.fb[i]) vkDestroyFramebuffer(V.dev, g_ov.fb[i], NULL); g_ov.fb[i] = VK_NULL_HANDLE; g_ov.fbview[i] = VK_NULL_HANDLE; g_ov.fbext[i] = (VkExtent2D){0, 0}; } }
static VkFramebuffer ov_fb(uint32_t idx) {
    if (idx >= 8 || !ov_rp()) return VK_NULL_HANDLE;
    if (g_ov.fb[idx] && g_ov.fbview[idx] == g_sview[idx] && g_ov.fbext[idx].width == g_sext.width && g_ov.fbext[idx].height == g_sext.height) return g_ov.fb[idx];
    if (g_ov.fb[idx]) vkDestroyFramebuffer(V.dev, g_ov.fb[idx], NULL);   // (swap_destroy drops them all with the views; here only an extent change)
    VkFramebufferCreateInfo ci = {VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, NULL, 0, g_ov.rp, 1, &g_sview[idx], g_sext.width, g_sext.height, 1};
    if (vkCreateFramebuffer(V.dev, &ci, NULL, &g_ov.fb[idx])) { VKRED_ONCE(94, "overlay framebuffer failed"); g_ov.fb[idx] = VK_NULL_HANDLE; return VK_NULL_HANDLE; }
    g_ov.fbview[idx] = g_sview[idx]; g_ov.fbext[idx] = g_sext;
    return g_ov.fb[idx];
}
// The frame-time graph's samples: the monotonic time (ns) of each shown present, in a ring of 128 (the graph draws the last 120 intervals). One writer, the thread that
// presents (fg_note, from mtl_present / vk_present_vkimg: one path or the other, never both at once): it stores the time, then the head with release; the overlay
// (the presenting thread of the window) loads the head with acquire and copies the times it needs, no lock and no allocation
#define FG_N 120
static _Atomic uint64_t g_fg_ts[128], g_fg_head;
static _Atomic int g_fg_on;   // the graph row is shown (vk_present_vkimg sets it for each present): no clock read or stores while it is not (its history clears after 2 s anyway)
static void fg_note(void) {
    if (!atomic_load_explicit(&g_fg_on, memory_order_relaxed)) return;
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); uint64_t h = atomic_load_explicit(&g_fg_head, memory_order_relaxed);
    atomic_store_explicit(&g_fg_ts[h & 127], (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec, memory_order_relaxed);
    atomic_store_explicit(&g_fg_head, h + 1, memory_order_release);
}
static _Atomic uint64_t g_fps_frames;   // the game's frames shown (mtl_present), which the counter counts
static uint64_t g_fg_sample_ns;
static uint64_t g_fg_sample_real, g_fg_sample_generated;
static int ov_round(const ov_ctl *c) { return c->w == c->h; }
static uint32_t ov_layout_sprites(uint32_t w, uint32_t h) {   // places the sprites, returns the strip's height
    // in rows under the gamepad: a sprite that does not fit in w starts a new row (large controls, or the layout editor's, on a narrow raster would otherwise put the
    // last sprites, the graph's colour blocks among them, past the texture's edge, where the clamp-to-edge sampler gives transparent texels); each row is as tall as its tallest sprite
    float x = 4, top = (float)h, mr = 0, disc = 0, b[4]; int row[SP_N], nrow = 0; float rmr[SP_N] = {0};
    for (int i = 0; i < OV_N; i++) { ov_box(&OV_CTLS[i], (float)w, (float)h, b); if (OV_CTLS[i].kind == OV_BUTTON && ov_round(&OV_CTLS[i]) && b[2] > disc) disc = b[2]; }
    for (int i = 0; i < SP_N; i++) {
        const ov_ctl *c = i < OV_N ? &OV_CTLS[i] : NULL; float hw = 0, hh = 0;
        if (!c) hw = hh = i == SP_DISC ? disc : 6;
        else { ov_box(c, (float)w, (float)h, b);
            if (c->kind == OV_STICK_L || c->kind == OV_STICK_R) hw = hh = b[2] * OV_KNOB;
            else if (c->kind == OV_MENU || (c->kind == OV_BUTTON && !ov_round(c))) { hw = b[2]; hh = b[3]; } }   // a wider button's glow is its own shape
        g_ov.sp[i][2] = hw; g_ov.sp[i][3] = hh; row[i] = nrow; if (!hw) continue;
        if (x > 4 && x + 2 * hw + 6 > (float)w) { x = 4; nrow++; row[i] = nrow; }   // (a sprite wider than the raster alone in its row: clipped as before)
        g_ov.sp[i][0] = x + hw + 2; x += 2 * hw + 8; if (hh > rmr[nrow]) rmr[nrow] = hh;
    }
    float ry[SP_N]; for (int r = 0; r <= nrow; r++) { ry[r] = top; top += 2 * rmr[r] + 8; mr += 2 * rmr[r] + 8; }
    for (int i = 0; i < SP_N; i++) g_ov.sp[i][1] = ry[row[i]] + rmr[row[i]] + 4;
    return (uint32_t)mr;
}
static void ov_plot(uint8_t *px, uint32_t w, uint32_t h, int x, int y, uint8_t a, uint8_t v) {
    if (x < 0 || y < 0 || (uint32_t)x >= w || (uint32_t)y >= h) return;
    uint8_t *p = px + 4 * ((size_t)y * w + (size_t)x); if (p[3] >= a) return;
    p[0] = p[1] = p[2] = v; p[3] = a;
}
static void ov_circle(uint8_t *px, uint32_t w, uint32_t h, float cx, float cy, float r, float ring) {
    for (int y = (int)(cy - r - 2); y <= (int)(cy + r + 2); y++) for (int x = (int)(cx - r - 2); x <= (int)(cx + r + 2); x++) {
        float d = sqrtf((x - cx) * (x - cx) + (y - cy) * (y - cy));
        if (d <= r && d >= r - ring) ov_plot(px, w, h, x, y, 150, 255);   // the ring
        else if (d < r - ring) ov_plot(px, w, h, x, y, 50, 30);           // a dark, see-through inside
    }
}
static void ov_box_ring(uint8_t *px, uint32_t w, uint32_t h, const ov_ctl *c, const float b[4], float ring) {   // ov_circle for any control's shape (b: ov_box)
    for (int y = (int)(b[1] - b[3] - 2); y <= (int)(b[1] + b[3] + 2); y++) for (int x = (int)(b[0] - b[2] - 2); x <= (int)(b[0] + b[2] + 2); x++) {
        float d = ov_sdf(c, b, x - b[0], y - b[1]);
        if (d <= 0 && d >= -ring) ov_plot(px, w, h, x, y, 150, 255);
        else if (d < -ring) ov_plot(px, w, h, x, y, 50, 30);
    }
}
const uint8_t *dm_overlay_font(void);   // overlay_theme.c
typedef struct { uint8_t *px; uint32_t w, h; } ov_plain;
static void ov_text_plot(void *u, int x, int y) { const ov_plain *o = u; ov_plot(o->px, o->w, o->h, x, y, 220, 255); }
static void ov_text(uint8_t *px, uint32_t w, uint32_t h, float cx, float cy, const char *s, int scale) {
    const uint8_t *f = dm_overlay_font(); ov_plain o = {px, w, h};
    pf_draw(f, s, (int)(cx - pf_width(f, s) * scale / 2.0f), (int)(cy + PF_CAP * scale / 2.0f), scale, ov_text_plot, &o);
}
// colour drawing for the menu button and the panel: straight alpha, "over" blending, shapes antialiased by their distance
typedef struct { uint8_t *px; uint32_t stride, x0, y0, w, h; } ov_canvas;   // a w x h window of rows `stride` texels wide, at (x0, y0)
static void cv_blend(const ov_canvas *cv, int x, int y, const uint8_t c[4], float cov) {
    if (x < 0 || y < 0 || (uint32_t)x >= cv->w || (uint32_t)y >= cv->h || cov <= 0) return;
    uint8_t *p = cv->px + 4 * ((size_t)(cv->y0 + y) * cv->stride + cv->x0 + x);
    float a = c[3] / 255.0f * (cov > 1 ? 1 : cov), da = p[3] / 255.0f, oa = a + da * (1 - a);
    if (oa <= 0) return;
    for (int k = 0; k < 3; k++) p[k] = (uint8_t)((c[k] * a + p[k] * da * (1 - a)) / oa + 0.5f);
    p[3] = (uint8_t)(oa * 255 + 0.5f);
}
static void cv_rrect(const ov_canvas *cv, float x0, float y0, float x1, float y1, float rad, const uint8_t c[4]) {   // a filled rounded rectangle
    float cx = (x0 + x1) / 2, cy = (y0 + y1) / 2, hx = (x1 - x0) / 2 - rad, hy = (y1 - y0) / 2 - rad;
    for (int y = (int)y0 - 1; y <= (int)y1 + 1; y++) for (int x = (int)x0 - 1; x <= (int)x1 + 1; x++) {
        float qx = fabsf(x + 0.5f - cx) - hx, qy = fabsf(y + 0.5f - cy) - hy, ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0;
        float d = sqrtf(ox * ox + oy * oy) + fminf(fmaxf(qx, qy), 0) - rad;
        cv_blend(cv, x, y, c, 0.5f - d);
    }
}
static void cv_disc(const ov_canvas *cv, float cx, float cy, float r, const uint8_t c[4]) { cv_rrect(cv, cx - r, cy - r, cx + r, cy + r, r, c); }
static void cv_box(const ov_canvas *cv, const ov_ctl *c, const float b[4], float inset, const uint8_t col[4]) {   // a control's shape filled (b: ov_box), inset texels in
    for (int y = (int)(b[1] - b[3]) - 1; y <= (int)(b[1] + b[3]) + 1; y++) for (int x = (int)(b[0] - b[2]) - 1; x <= (int)(b[0] + b[2]) + 1; x++)
        cv_blend(cv, x, y, col, 0.5f - (ov_sdf(c, b, x + 0.5f - b[0], y + 0.5f - b[1]) + inset));
}
static void cv_ring(const ov_canvas *cv, float cx, float cy, float r, float t, const uint8_t c[4]) {
    for (int y = (int)(cy - r) - 1; y <= (int)(cy + r) + 1; y++) for (int x = (int)(cx - r) - 1; x <= (int)(cx + r) + 1; x++) {
        float d = sqrtf((x + 0.5f - cx) * (x + 0.5f - cx) + (y + 0.5f - cy) * (y + 0.5f - cy));
        cv_blend(cv, x, y, c, fminf(0.5f - (d - r), 0.5f + (d - (r - t))));
    }
}
static float cv_text_w(const char *s, int scale) { return (float)(pf_width(dm_overlay_font(), s) * scale); }
typedef struct { const ov_canvas *cv; const uint8_t *c; } cv_ink;
static void cv_text_plot(void *u, int x, int y) { const cv_ink *k = u; cv_blend(k->cv, x, y, k->c, 1); }
static void cv_text(const ov_canvas *cv, float x, float cy, const char *s, int scale, const uint8_t c[4]) {   // x: the left edge
    cv_ink k = {cv, c}; pf_draw(dm_overlay_font(), s, (int)(x + 0.5f), (int)(cy + PF_CAP * scale / 2.0f + 0.5f), scale, cv_text_plot, &k);
}
static const uint8_t C_WHITE[4] = {255, 255, 255, 255}, C_ACCENT[4] = {255, 60, 142, 255}, C_HOT[4] = {255, 64, 48, 255};
static void ov_menu_icon(const ov_canvas *cv, const ov_ctl *c, const float b[4]) {   // the menu button: a dark pill with a ring and three bars
    static const uint8_t fill[4] = {20, 20, 26, 170}, ring[4] = {255, 255, 255, 210};
    float r = b[3], t = fmaxf(2, r * 0.07f);
    for (int y = (int)(b[1] - b[3]) - 1; y <= (int)(b[1] + b[3]) + 1; y++) for (int x = (int)(b[0] - b[2]) - 1; x <= (int)(b[0] + b[2]) + 1; x++) {
        float d = ov_sdf(c, b, x + 0.5f - b[0], y + 0.5f - b[1]);
        cv_blend(cv, x, y, fill, 0.5f - d); cv_blend(cv, x, y, ring, fminf(0.5f - d, 0.5f + d + t));
    }
    float bw = r * 0.50f, bt = fmaxf(2, r * 0.11f), gap = r * 0.30f, cx = b[0], cy = b[1];
    for (int k = -1; k <= 1; k++) cv_rrect(cv, cx - bw, cy + k * gap - bt / 2, cx + bw, cy + k * gap + bt / 2, bt / 2, C_WHITE);
}
// the text entry (front_android.c front_text_input), in the pause menu's panel: the game's title for it, the field with the text and a caret, the keyboard
// (overlay_layout.h ov_kb_*: the same rectangles the touches are tested against) with the highlighted key, and the controller's keys
static void ov_text_panel(const ov_canvas *cv) {
    char title[128], text[256]; int sel, shift; if (!dm_text_entry(title, sizeof title, text, sizeof text, &sel, &shift)) return;
    float W = (float)cv->w, H = (float)cv->h, p[4] = {0, 0, W, H}, pad = W * 0.03f;
    static const uint8_t bg[4] = {14, 14, 20, 236}, field[4] = {255, 255, 255, 30}, key[4] = {255, 255, 255, 26}, dim[4] = {200, 200, 210, 255};
    cv_rrect(cv, 0, 0, W, H, H * 0.03f, bg);
    int ts = (int)fmaxf(1, roundf(H * 0.045f / PF_CAP)), xs = (int)fmaxf(1, roundf(H * 0.06f / PF_CAP)), ks = (int)fmaxf(1, roundf(H * 0.05f / PF_CAP)), hs = (int)fmaxf(1, roundf(H * 0.036f / PF_CAP));
    float room = W - 4 * pad;
    while (title[0] && cv_text_w(title, ts) > room) pf_chop(title, strlen(title));   // a long title is cut
    cv_text(cv, (W - cv_text_w(title, ts)) / 2, H * 0.07f, title, ts, C_WHITE);
    cv_rrect(cv, pad, H * 0.14f, W - pad, H * 0.27f, H * 0.02f, field);
    char shown[260]; snprintf(shown, sizeof shown, "%s_", text);   // the caret
    const char *s = shown; while (*s && cv_text_w(s, xs) > room) pf_next(&s);   // the end of a long text
    cv_text(cv, 2 * pad, H * 0.205f, s, xs, C_WHITE);
    const char *wide[4] = {TR("Shift", "大小写"), TR("Space", "空格"), TR("Del", "退格"), TR("OK", "确定")};
    for (int i = 0; i < OVK_N; i++) {
        float r[4]; ov_kb_key(i, p, r);
        int on = i == sel || (i == OVK_SHIFT && shift);
        cv_rrect(cv, r[0], r[1], r[0] + r[2], r[1] + r[3], r[3] * 0.18f, i == sel ? C_ACCENT : on ? field : key);
        char one[2] = {(char)ov_kb_char(i, shift), 0}; const char *l = i < 40 ? one : wide[i - 40];
        int ls = ks; while (ls > 1 && cv_text_w(l, ls) > r[2] * 0.85f) ls--;   // a wide key's word fits inside it
        cv_text(cv, r[0] + (r[2] - cv_text_w(l, ls)) / 2, r[1] + r[3] / 2, l, ls, i == OVK_OK && i != sel ? C_ACCENT : C_WHITE);
    }
    const char *k = TR("A key  B delete  Y shift  + OK  - cancel", "A 输入  B 删除  Y 大小写  + 确定  - 取消");   // one line, centred, smaller until it fits
    while (hs > 1 && cv_text_w(k, hs) > W - 2 * pad) hs--;
    cv_text(cv, (W - cv_text_w(k, hs)) / 2, H * 0.95f, k, hs, dim);
}
static const uint8_t C_BG[4] = {14, 14, 20, 236}, C_LINE[4] = {255, 255, 255, 40}, C_HI[4] = {255, 255, 255, 34}, C_DIM[4] = {200, 200, 210, 255}, C_OFF[4] = {80, 80, 92, 255},
                     C_KNOB_OFF[4] = {215, 215, 222, 255};
static void cv_button(const ov_canvas *cv, const float b[4], const char *l, int fill, int held) {   // a rounded button with its word, as large as fits
    static const uint8_t face[4] = {255, 255, 255, 30}, rim[4] = {255, 255, 255, 90};
    float rad = b[3] * 0.28f; cv_rrect(cv, b[0], b[1], b[0] + b[2], b[1] + b[3], rad, held ? C_WHITE : rim);
    cv_rrect(cv, b[0] + 2, b[1] + 2, b[0] + b[2] - 2, b[1] + b[3] - 2, rad - 2, held ? C_ACCENT : fill ? C_ACCENT : face);
    int s = (int)fmaxf(1, roundf(b[3] * 0.40f / PF_CAP)); while (s > 1 && cv_text_w(l, s) > b[2] * 0.82f) s--;
    cv_text(cv, b[0] + (b[2] - cv_text_w(l, s)) / 2, b[1] + b[3] / 2, l, s, C_WHITE);
}
// The pause menu (overlay_layout.h: the rows, the tabs, the slider's track), in the raster's panel rectangle. Its letters are as large as a row allows (0.30 of
// its height, about 2.7 mm on a 6.7" phone and 3.6 mm on the 8.8" tablet) and smaller only when the widest row would not fit beside its control
static const char *ovm_label(int it) {
    switch (it) {
    case OVM_OVERLAY: return TR("Show gamepad", "显示手柄");
    case OVM_OPACITY: return TR("Opacity", "透明度");
    case OVM_EDIT: return TR("Edit layout", "编辑布局");
    case OVM_RUMBLE: return TR("Rumble", "震动");
    case OVM_FPS: return TR("Show FPS", "显示帧率");
    case OVM_SR: return TR("Super resolution", "超级分辨率");
    case OVM_SHARP: return TR("Sharpness", "锐度");
    case OVM_MODE: return TR("Mode", "模式");
    case OVM_EXPORT: return TR("Export save", "导出存档");
    case OVM_IMPORT: return TR("Import save", "导入存档");
    case OVM_PAD: return TR("Face buttons", "按键布局");
    case OVM_FRAMEGEN: return TR("Frame generation", "帧生成");
    case OVM_FG_TARGET: return TR("Target FPS", "目标帧率");
    case OVM_FG_IMPORT: return "Lossless.dll";
    case OVM_EXTERNAL_SIZE: return TR("External resolution", "外屏分辨率");
    case OVM_MENU_BTN: return TR("Menu button", "菜单键");
    case OVM_AUDIO: return TR("Audio output", "音频输出");
    case OVM_ZONE: return TR("Stick area", "摇杆区域");
    case OVM_DISPLAY: return TR("Display", "画面");
    case OVM_TOUCH: return TR("Touch input", "触控输入");
    case OVM_ROW_FPS: return TR("FPS row", "帧率行");
    case OVM_ROW_SOC: return TR("SOC row", "SoC 行");
    case OVM_ROW_BAT: return TR("BAT row", "电量行");
    case OVM_ROW_DRV: return TR("Driver row", "驱动行");
    case OVM_ROW_GRAPH: return TR("Graph row", "帧时图");
    case OVM_POS: return TR("Position", "位置");
    case OVM_COLOUR: return TR("Colour", "颜色");
    case OVM_OUTLINE: return TR("Outline", "描边");
    case OVM_SIZE: return TR("Size", "大小");
    case OVM_RESUME: return TR("Resume", "继续游戏");
    default: return "";
    }
}
static const char *ovm_button(int it) {
    switch (it) {
    case OVM_EDIT: return TR("Edit", "编辑");
    case OVM_EXPORT: return TR("Export", "导出");
    case OVM_FG_IMPORT:
    case OVM_IMPORT: return TR("Import", "导入");
    case OVM_EXTERNAL_SIZE:
    case OVM_AUDIO: return TR("Select", "选择");
    default: return NULL;
    }
}
static const char *ovm_mode(int i) { return i ? TR("Docked", "底座") : TR("Handheld", "掌机"); }
static const char *ovm_pad(int i) { return i ? TR("Label", "标签") : TR("Position", "位置"); }   // a controller's face buttons (front_android.c pad_labels)
static const char *ovm_target(int i) { return i ? TR("No limit", "不限帧") : "60 FPS"; }
static const char *ovm_zone(int i) { return i ? TR("Half", "半屏") : TR("Circle", "圆圈"); }   // the sticks' touch area (dm_overlay_stick_zone); "Half screen" was the widest row, and the widest row sets every label's size (ov_menu_panel)
static const char *ovm_display(int i) { return i == OV_STRETCH ? TR("Stretch", "拉伸") : i == OV_FILL ? TR("Fill", "填充") : TR("Fit", "适应"); }   // (overlay_layout.h ov_fit)
static const char *ovm_menu_btn(int i) { return i ? TR("Auto-hide", "自动隐藏") : TR("Shown", "显示"); }   // the on-screen menu button in play (front_android.c dm_menu_btn_autohide)
static const char *ovm_seg(int it, int i) { return it == OVM_FG_TARGET ? ovm_target(i) : it == OVM_DISPLAY ? ovm_display(i) : it == OVM_MODE ? ovm_mode(i) : it == OVM_PAD ? ovm_pad(i) : it == OVM_ZONE ? ovm_zone(i) : ovm_menu_btn(i); }   // a segmented row's names
static int ovm_segs(int it) { return it == OVM_DISPLAY ? OV_DISPLAY_N : it == OVM_MODE || it == OVM_PAD || it == OVM_ZONE || it == OVM_MENU_BTN || it == OVM_FG_TARGET ? 2 : 0; }   // its segments (0: not a segmented row)
static float ovm_seg_w(int it, int is) { float w = 0; for (int k = 0; k < ovm_segs(it); k++) w = fmaxf(w, cv_text_w(ovm_seg(it, k), is)); return w; }   // the widest one's text
static int ov_val_n(int it) { return it == OVM_POS ? FPSO_POS_N : it == OVM_COLOUR ? FPSO_COLOUR_N : it == OVM_OUTLINE ? FPSO_OUTLINE_N : it == OVM_SIZE ? FPSO_SIZE_N : 0; }   // the choice rows' values
static const char *ov_val_name(int it, int v) {
    return it == OVM_POS ? FPSO_POS_NAMES[v] : it == OVM_COLOUR ? FPSO_COLOUR_NAMES[v] : it == OVM_OUTLINE ? FPSO_OUTLINE_NAMES[v] : FPSO_SIZE_NAMES[v];
}
static int ov_val_cur(int it, int o) { return it == OVM_POS ? fpso_pos(o) : it == OVM_COLOUR ? fpso_colour(o) : it == OVM_OUTLINE ? fpso_outline(o) : fpso_size(o); }
static float ov_val_w(int it, int is) {   // the widest value's width
    float w = 0; for (int v = 0; v < ov_val_n(it); v++) w = fmaxf(w, cv_text_w(ov_val_name(it, v), is)); return w;
}
static int ovm_bit(int it) { return it == OVM_OVERLAY ? 0 : it == OVM_RUMBLE ? 1 : it == OVM_SR ? 23 : it == OVM_FRAMEGEN ? OVM_FRAMEGEN_BIT : 3; }   // the switch's bit in dm_menu_state (overlay_layout.h)
static void ov_menu_panel(const ov_canvas *cv, int st, int position) {
    float p[4] = {0, 0, (float)cv->w, (float)cv->h}, r[4]; ov_menu_rowrect(p, 0, r);
    float rh = r[3], rw = r[2], gap = rh * 0.35f, sh = rh * 0.40f, sw = sh * 1.85f;
    int tab = (st >> 8 & 1) | (st >> 19 & 1) << 1, sel = (st >> 4 & 15) - 1, op = OV_OPACITY_MIN + 5 * (st >> 9 & 15), fo = dm_fps_opts();   // (bits 9..12: the opacity step, 13..15: the sharpness step)
    float offset = fmaxf(0, fminf(ov_menu_scroll_rows(position), ov_menu_scroll_limit(tab)));
    int is = (int)fmaxf(1, roundf(rh * 0.30f / PF_CAP));
    for (; is > 1; is--) {   // the widest row: its label, a gap and its control
        float need = 0;
        for (int i = 0; i < OVM_RESUME; i++) {
            float lw = cv_text_w(ovm_label(i), is); const char *btn = ovm_button(i);
            float cw = ov_val_n(i) ? ov_val_w(i, is) + 2 * sh
                     : ovm_segs(i) ? ovm_segs(i) * (ovm_seg_w(i, is) + sh)
                     : btn ? cv_text_w(btn, is) + 2 * sh
                     : sw + gap + fmaxf(cv_text_w(TR("ON", "开"), is), cv_text_w(TR("OFF", "关"), is));
            if (i == OVM_FG_TARGET) cw = 2 * ov_menu_fg_choice_width(r);
            need = fmaxf(need, i == OVM_OPACITY ? fmaxf(lw / 0.38f, cv_text_w("80%", is) / 0.14f)
                              : i == OVM_SHARP   ? fmaxf(lw / 0.38f, cv_text_w("100%", is) / 0.14f)
                              : lw + gap + cw + rh * 0.3f);
        }
        if (need <= rw) break;
    }
    cv_rrect(cv, 0, 0, p[2], p[3], rh * 0.18f, C_BG);
    float first[4], last[4]; ov_menu_rowrect(p, 1, first); ov_menu_rowrect(p, OVM_VIEW_ROWS - 1, last);
    uint32_t top = (uint32_t)ceilf(first[1]), bottom = (uint32_t)floorf(last[1]);
    ov_canvas body = *cv; body.y0 += top; body.h = bottom > top ? bottom - top : 0;
    for (int row = 0; row < OVM_ROWS; row++) {
        if (!ov_menu_scroll_rowrect(p, tab, offset, row, r)) continue;
        int it = ov_menu_item(tab, row), in_body = row > 0 && row < OVM_ROWS - 1;
        const ov_canvas *target = in_body ? &body : cv;
        float shift = in_body ? top : 0, slot = ov_menu_scroll_slot(tab, offset, row), paint_p[4] = {p[0], p[1] - shift, p[2], p[3]};
        r[1] -= shift; float cy = r[1] + rh / 2, x1 = r[0] + rw - rh * 0.15f;
        if (it < 0) continue;
        if (row == sel) cv_rrect(target, r[0], r[1] + rh * 0.08f, r[0] + rw, r[1] + rh * 0.92f, rh * 0.14f, C_HI);
        if (it == OVM_TAB) {   // the tabs: a segmented bar, the open one filled
            float th = rh * 0.62f, tw = rw / OVM_TABS;
            cv_rrect(target, r[0], cy - th / 2, r[0] + rw, cy + th / 2, th / 2, C_OFF);
            cv_rrect(target, r[0] + tab * tw, cy - th / 2, r[0] + (tab + 1) * tw, cy + th / 2, th / 2, C_ACCENT);
            int ts = is;
            for (int k = 0; k < OVM_TABS; k++)
                while (ts > 1 && cv_text_w(OVM_TAB_NAMES[k], ts) > tw - sh) ts--;
            for (int k = 0; k < OVM_TABS; k++) cv_text(target, r[0] + k * tw + (tw - cv_text_w(OVM_TAB_NAMES[k], ts)) / 2, cy, OVM_TAB_NAMES[k], ts, k == tab ? C_WHITE : C_DIM);
            cv_rrect(target, r[0], r[1] + rh - 1, r[0] + rw, r[1] + rh, 0.5f, C_LINE);
            continue;
        }
        if (it == OVM_RESUME) { const char *w = ovm_label(OVM_RESUME); cv_rrect(target, r[0], r[1], r[0] + rw, r[1] + 1, 0.5f, C_LINE); cv_text(target, r[0] + (rw - cv_text_w(w, is)) / 2, cy, w, is, C_ACCENT); continue; }
        const char *lbl = ovm_label(it), *btn = ovm_button(it);
        cv_text(target, r[0] + rh * 0.15f, cy, lbl, is, row == sel ? C_WHITE : C_DIM);
        if (it == OVM_OPACITY || it == OVM_SHARP) {   // a slider: its track, filled to the value, the knob and the percent
            int val = it == OVM_OPACITY ? op : (st >> 13 & 7) * 25;
            float span = it == OVM_OPACITY ? (float)(OV_OPACITY_MAX - OV_OPACITY_MIN) : 100.0f, lvl = it == OVM_OPACITY ? (float)(op - OV_OPACITY_MIN) : (float)val;
            float t[3]; ov_menu_track(paint_p, slot, t); float f = lvl / span, th = fmaxf(2, rh * 0.08f), kr = rh * 0.20f;
            f = f < 0 ? 0 : f > 1 ? 1 : f;
            cv_rrect(target, t[0], t[1] - th / 2, t[0] + t[2], t[1] + th / 2, th / 2, C_OFF);
            cv_rrect(target, t[0], t[1] - th / 2, t[0] + f * t[2], t[1] + th / 2, th / 2, C_ACCENT);
            cv_disc(target, t[0] + f * t[2], t[1], kr, C_WHITE);
            char v[8]; snprintf(v, sizeof v, "%d%%", val); cv_text(target, x1 - cv_text_w(v, is), cy, v, is, C_WHITE);
        } else if (it == OVM_EXPORT && (st >> 20 & 7) != OVX_IDLE) {   // the export's outcome in place of its button: its name, or why there is none
            char nm[64], v[80]; int x = dm_save_note(nm, sizeof nm), vs = is;
            snprintf(v, sizeof v, "%s", x == OVX_BUSY ? TR("Exporting...", "导出中...") : x == OVX_DONE ? nm : x == OVX_NOSAVE ? TR("No save yet", "还没有存档") : TR("Failed", "失败"));
            while (vs > 1 && cv_text_w(v, vs) > rw - cv_text_w(lbl, is) - gap - rh * 0.3f) vs--;
            cv_text(target, x1 - cv_text_w(v, vs), cy, v, vs, x == OVX_FAILED ? C_ACCENT : C_WHITE);
        } else if (ov_val_n(it)) {   // the counter's corner, colour, outline and size: the value in a pill
            int cur = ov_val_cur(it, fo); const char *nm = ov_val_name(it, cur); float pw = ov_val_w(it, is) + 2 * sh, hh = rh * 0.46f;
            cv_rrect(target, x1 - pw, cy - hh / 2, x1, cy + hh / 2, hh / 2, C_OFF);
            const uint8_t *tc = C_WHITE, rgb[4] = {FPSO_RGB[fpso_colour(fo)][0], FPSO_RGB[fpso_colour(fo)][1], FPSO_RGB[fpso_colour(fo)][2], 255};
            cv_text(target, x1 - pw + (pw - cv_text_w(nm, is)) / 2, cy, nm, is, it == OVM_COLOUR ? rgb : tc);
        } else if (btn) {   // a button
            float bw = cv_text_w(btn, is) + 2 * sh, b[4] = {x1 - bw, cy - rh * 0.30f, bw, rh * 0.60f}; cv_button(target, b, btn, 0, 0);
        } else if (ovm_segs(it)) {   // segments, the current one filled: handheld (performance) | docked (resolution); by position | by label; circle | half screen; fit | fill | stretch; shown | auto-hide
            int n = ovm_segs(it), cur = it == OVM_FG_TARGET ? st >> OVM_FG_UNCAPPED_BIT & 1 : it == OVM_DISPLAY ? dm_overlay_display() % OV_DISPLAY_N : it == OVM_MODE ? st >> 2 & 1 : it == OVM_PAD ? st >> 28 & 1 : it == OVM_ZONE ? dm_overlay_stick_zone() != 0 : dm_menu_btn_autohide() != 0;
            float hh = rh * 0.46f, segw = it == OVM_FG_TARGET ? ov_menu_fg_choice_width(r) : ovm_seg_w(it, is) + sh, x0 = x1 - n * segw;
            cv_rrect(target, x0, cy - hh / 2, x1, cy + hh / 2, hh / 2, C_OFF);
            cv_rrect(target, x0 + cur * segw, cy - hh / 2, x0 + (cur + 1) * segw, cy + hh / 2, hh / 2, C_ACCENT);
            int ts = is; while (ts > 1 && ovm_seg_w(it, ts) > segw - sh) ts--;
            for (int k = 0; k < n; k++) cv_text(target, x0 + k * segw + (segw - cv_text_w(ovm_seg(it, k), ts)) / 2, cy, ovm_seg(it, k), ts, k == cur ? C_WHITE : C_DIM);
        } else {   // a switch
            int disabled = it == OVM_FRAMEGEN && !(st >> OVM_FG_AVAILABLE_BIT & 1);
            int on = it == OVM_TOUCH ? dm_touch_passthrough() : it >= OVM_ROW_FPS && it <= OVM_ROW_GRAPH ? fpso_rows(fo) >> (it - OVM_ROW_FPS) & 1 : !disabled && (st >> ovm_bit(it) & 1); float sx0 = x1 - sw;
            cv_rrect(target, sx0, cy - sh / 2, x1, cy + sh / 2, sh / 2, on ? C_ACCENT : C_OFF);
            cv_disc(target, on ? x1 - sh / 2 : sx0 + sh / 2, cy, sh / 2 - fmaxf(2, sh * 0.1f), on ? C_WHITE : disabled ? C_DIM : C_KNOB_OFF);
            const char *word = disabled ? TR("Unavailable", "不可用") : on ? TR("ON", "开") : TR("OFF", "关");
            int ws = is;
            while (ws > 1 && cv_text_w(word, ws) > sx0 - 2 * gap - r[0] - cv_text_w(lbl, is)) ws--;
            cv_text(target, sx0 - gap - cv_text_w(word, ws), cy, word, ws, on ? C_WHITE : C_DIM);
        }
    }
    int count = ov_menu_body_count(tab), limit = ov_menu_scroll_limit(tab);
    if (limit) {
        float a[4]; ov_menu_rowrect(p, 1, a);
        float height = body.h, thumb = height * OVM_VISIBLE / count, x = p[2] - (p[2] - a[0] - a[2]) * 0.5f, width = fmaxf(2, rh * 0.035f);
        float thumb_top = (height - thumb) * fminf(offset, limit) / limit;
        cv_rrect(&body, x - width / 2, 0, x + width / 2, height, width / 2, C_OFF);
        cv_rrect(&body, x - width / 2, thumb_top, x + width / 2, thumb_top + thumb, width / 2, C_DIM);
    }
}
// The layout editor's toolbar and prompt (overlay_layout.h ov_ed_*), at half the window's scale in the raster's panel rectangle: the toolbar at its top, the
// prompt under it (gfx_vk_present.c ov_render draws each where overlay_layout.h puts it)
static void ov_ed_rects_for(float W, float H, float pw, float ph, float tb[4], float pr[4]) {
    float a[4], b[4]; ov_ed_rect(W, H, a); ov_ed_prompt_rect(W, H, b);
    tb[0] = 0; tb[1] = 0; tb[2] = fminf(a[2] / 2, pw); tb[3] = a[3] / 2;
    pr[0] = 0; pr[1] = tb[3] + 2; pr[2] = fminf(b[2] / 2, pw); pr[3] = fminf(b[3] / 2, ph - pr[1]);
}
static void ov_ed_rects(float tb[4], float pr[4]) { ov_ed_rects_for((float)g_sext.width, (float)g_sext.height, (float)g_ov.pw, (float)g_ov.ph, tb, pr); }
static const char *ov_ctl_name(const ov_ctl *c) {
    return c->kind == OV_STICK_L ? TR("Left stick", "左摇杆") : c->kind == OV_STICK_R ? TR("Right stick", "右摇杆")
         : c->kind == OV_DPAD ? TR("D-pad", "十字键") : c->kind == OV_MENU ? TR("Menu button", "菜单键")
         : !strcmp(c->label, "-") ? TR("Minus", "减号键") : !strcmp(c->label, "+") ? TR("Plus", "加号键") : c->label;
}
static const char *ov_ed_word(int i) {
    switch (i) {
    case OVE_SMALLER: return "-";
    case OVE_BIGGER: return "+";
    case OVE_RESET: return TR("Reset", "重置");
    case OVE_CANCEL: return TR("Cancel", "取消");
    case OVE_SAVE: return TR("Save", "保存");
    case OVE_GRID: return TR("Snap to grid: Off", "吸附网格：关");
    case OVE_HIDE: return TR("Hide", "隐藏");
    case OVE_DISCARD: return TR("Discard", "放弃");
    case OVE_KEEP: return TR("Keep editing", "继续编辑");
    default: return "";
    }
}
static void ov_edit_panel(const ov_canvas *cv, int st, float W, float H) {
    float tb[4], pr[4]; ov_ed_rects_for(W, H, (float)cv->w, (float)cv->h, tb, pr);
    int held = (st >> 4 & 15) - 1, sel = (st >> 8 & 255) - 1;
    cv_rrect(cv, tb[0], tb[1], tb[0] + tb[2], tb[1] + tb[3], tb[3] * 0.14f, C_BG);
    char hint[96]; int hid = (st & OVE_SEL_HIDDEN) != 0, can_hide = sel >= 0 && sel < OV_N && OV_CTLS[sel].kind != OV_MENU;
    if (sel >= 0 && sel < OV_N && hid) snprintf(hint, sizeof hint, "%s%s", ov_ctl_name(&OV_CTLS[sel]), TR(": hidden, Show", "：已隐藏，点击显示"));
    else if (sel >= 0 && sel < OV_N) snprintf(hint, sizeof hint, "%s%s", ov_ctl_name(&OV_CTLS[sel]), TR(": drag, pinch, - +", "：拖动、双指缩放、- +"));   // (short: 2x-scale letters on a phone)
    else snprintf(hint, sizeof hint, "%s", TR("Drag to move, pinch to resize", "拖动移动，双指缩放"));
    int hs = (int)fmaxf(1, roundf(tb[3] * 0.11f / PF_CAP)); while (hs > 1 && cv_text_w(hint, hs) > tb[2] * 0.94f) hs--;
    cv_text(cv, tb[0] + (tb[2] - cv_text_w(hint, hs)) / 2, tb[1] + tb[3] * 0.14f, hint, hs, sel >= 0 ? C_WHITE : C_DIM);
    for (int i = 0; i < OVE_N; i++) { float b[4]; ov_ed_button(i, tb, b); int grid = i == OVE_GRID && (st & OVE_GRID_ON);
        if (i == OVE_HIDE && !can_hide) { const char *hw = ov_ed_word(i); cv_rrect(cv, b[0], b[1], b[0] + b[2], b[1] + b[3], b[3] * 0.3f, C_OFF); int ws = (int)fmaxf(1, roundf(b[3] * 0.45f / 7));
            while (ws > 1 && cv_text_w(hw, ws) > b[2] * 0.9f) ws--; cv_text(cv, b[0] + (b[2] - cv_text_w(hw, ws)) / 2, b[1] + b[3] / 2, hw, ws, C_DIM); continue; }   // nothing to hide
        cv_button(cv, b, i == OVE_HIDE && hid ? TR("Show", "显示") : grid ? TR("Snap to grid: On", "吸附网格：开") : ov_ed_word(i), i == OVE_SAVE || grid || (i == OVE_HIDE && hid), i == held); }
    if (!(st & 1)) return;
    cv_rrect(cv, pr[0], pr[1], pr[0] + pr[2], pr[1] + pr[3], pr[3] * 0.10f, C_BG);
    const char *q = TR("Discard your changes?", "放弃更改？"); int qs = (int)fmaxf(1, roundf(pr[3] * 0.13f / PF_CAP)); while (qs > 1 && cv_text_w(q, qs) > pr[2] * 0.9f) qs--;
    cv_text(cv, pr[0] + (pr[2] - cv_text_w(q, qs)) / 2, pr[1] + pr[3] * 0.27f, q, qs, C_WHITE);
    for (int i = OVE_DISCARD; i <= OVE_KEEP; i++) { float b[4]; ov_ed_button(i, pr, b); cv_button(cv, b, ov_ed_word(i), i == OVE_DISCARD, i == held); }
}
// The save picker (overlay_layout.h OVS_*): the menu panel's rows, as front_android.c fills them (dm_save_rows); letters as the menu's (notes a little smaller),
// each kind of row at one size: the largest at which all its rows' two texts fit
static void ov_save_panel(const ov_canvas *cv, int st) {
    ov_srow rows[OVM_VIEW_ROWS]; if (!dm_save_rows(rows)) return;
    float p[4] = {0, 0, (float)cv->w, (float)cv->h}, r[4]; ov_menu_rowrect(p, 0, r);
    float rh = r[3], rw = r[2], gap = rh * 0.35f, room = rw - rh * 0.3f; int sel = (st >> 4 & 15) - 1, is0 = (int)fmaxf(1, roundf(rh * 0.30f / PF_CAP)), size[OVS_BACK + 1];
    for (int k = 0; k <= OVS_BACK; k++) size[k] = k == OVS_NOTE ? (int)fmaxf(1, roundf(is0 * 0.8f)) : is0;
    for (int row = 0; row < OVM_VIEW_ROWS; row++) { const ov_srow *q = &rows[row]; int *s = &size[q->style];
        while (*s > 1 && cv_text_w(q->left, *s) + (q->right[0] ? gap + cv_text_w(q->right, *s) : 0) > room) --*s; }
    cv_rrect(cv, 0, 0, p[2], p[3], rh * 0.18f, C_BG);
    for (int row = 0; row < OVM_VIEW_ROWS; row++) {
        const ov_srow *q = &rows[row]; ov_menu_rowrect(p, row, r); float cy = r[1] + rh / 2, x0 = r[0] + rh * 0.15f, x1 = r[0] + rw - rh * 0.15f;
        if (q->style == OVS_EMPTY) continue;
        int is = size[q->style];
        if (row == sel) cv_rrect(cv, r[0], r[1] + rh * 0.08f, r[0] + rw, r[1] + rh * 0.92f, rh * 0.14f, C_HI);
        if (q->style == OVS_BACK) { cv_rrect(cv, r[0], r[1], r[0] + rw, r[1] + 1, 0.5f, C_LINE); cv_text(cv, r[0] + (rw - cv_text_w(q->left, is)) / 2, cy, q->left, is, C_ACCENT); continue; }
        if (q->style == OVS_BUTTON) { float bw = fminf(rw, cv_text_w(q->left, is) + 4 * gap), b[4] = {r[0] + (rw - bw) / 2, cy - rh * 0.34f, bw, rh * 0.68f}; cv_button(cv, b, q->left, 1, row == sel); continue; }
        cv_text(cv, x0, cy, q->left, is, q->style == OVS_TITLE || row == sel ? C_WHITE : C_DIM);
        if (q->right[0]) cv_text(cv, x1 - cv_text_w(q->right, is), cy, q->right, is, C_DIM);
        if (q->style == OVS_TITLE) cv_rrect(cv, r[0], r[1] + rh - 1, r[0] + rw, r[1] + rh, 0.5f, C_LINE);
    }
}
static void ov_panel(int st, int position) {   // the pause menu, the text entry or the layout editor, for menu state st (dm_menu_state), into the panel's rows of the upload buffer
    ov_canvas cv = {g_ov.px, g_ov.w, 0, g_ov.h + g_ov.sh, g_ov.pw, g_ov.ph};
    for (uint32_t y = 0; y < g_ov.ph; y++) memset(g_ov.px + 4 * ((size_t)(cv.y0 + y) * g_ov.w), 0, (size_t)g_ov.pw * 4);
    if (st & OVT_ST) ov_text_panel(&cv);   // a text entry is open (dm_menu_state)
    else if (st & OVE_ST) ov_edit_panel(&cv, st, (float)g_sext.width, (float)g_sext.height);
    else if (st & OVS_ST) ov_save_panel(&cv, st);
    else ov_menu_panel(&cv, st, position);
}
// The phone window uses the same menu raster as Vulkan, independently of the external swapchain.
JNIEXPORT jint JNICALL Java_org_nx2a_ExternalActivity_externalMenuState(JNIEnv *env, jclass cls) { (void)env; (void)cls; return dm_menu_state(); }
JNIEXPORT jint JNICALL Java_org_nx2a_ExternalActivity_externalMenuScroll(JNIEnv *env, jclass cls) { (void)env; (void)cls; return dm_menu_scroll_position(); }
JNIEXPORT jintArray JNICALL Java_org_nx2a_ExternalActivity_externalMenuPixels(JNIEnv *env, jclass cls, jint W, jint H, jint st) {
    (void)cls;
    if (W <= 0 || H <= 0 || W > 8192 || H > 8192 || st < 0) return NULL;
    float r[4]; ov_menu_rect((float)W, (float)H, r);
    uint32_t w = (uint32_t)(r[2] / 2) + 1, h = (uint32_t)(r[3] / 2) + 1, maxw = (uint32_t)W / 2;
    if (w > maxw) w = maxw;
    if (!w || !h || (size_t)w * h > 16 * 1024 * 1024) return NULL;
    uint8_t *pixels = calloc((size_t)w * h, 4); if (!pixels) return NULL;
    ov_canvas cv = {pixels, w, 0, 0, w, h};
    if (st & 0x10000) ov_text_panel(&cv);
    else if (st & OVE_ST) ov_edit_panel(&cv, st, (float)W, (float)H);
    else if (st & OVS_ST) ov_save_panel(&cv, st);
    else ov_menu_panel(&cv, st, dm_menu_scroll_position());
    size_t count = (size_t)w * h; jint *argb = malloc((count + 2) * sizeof *argb);
    if (!argb) { free(pixels); return NULL; }
    argb[0] = (jint)w; argb[1] = (jint)h;
    for (size_t i = 0; i < count; i++) { uint8_t *p = pixels + i * 4; argb[i + 2] = (jint)((uint32_t)p[3] << 24 | (uint32_t)p[0] << 16 | (uint32_t)p[1] << 8 | p[2]); }
    jintArray out = (*env)->NewIntArray(env, (jsize)(count + 2));
    if (out) (*env)->SetIntArrayRegion(env, out, 0, (jsize)(count + 2), argb);
    free(argb); free(pixels); return out;
}
static void ov_raster(uint8_t *px, uint32_t w, uint32_t h, uint32_t sh) {
    memset(px, 0, (size_t)w * (h + sh) * 4);
    int ts = h > 600 ? 3 : 2;
    for (int i = 0; i < OV_N && g_tt[g_ov.lay].ready != 1; i++) {   // (with a theme the controls are its sprites: the static layer stays empty)
        const ov_ctl *c = &OV_CTLS[i]; float b[4]; ov_box(c, (float)w, (float)h, b);
        if (c->kind == OV_MENU || ov_off(c)) continue;   // a sprite only; hidden by the player (the editor's open and close rasterize again)
        if (c->kind == OV_DPAD) {
            for (int k = 0; k < 4; k++) { float ox, oy, dr; ov_dpad_dir(k, &ox, &oy, &dr); ov_circle(px, w, h, b[0] + ox * b[2], b[1] + oy * b[2], dr * b[2], 2.5f); }
            continue;
        }
        if (ov_round(c)) ov_circle(px, w, h, b[0], b[1], b[2], c->kind == OV_BUTTON ? 2.5f : 3.0f);
        else ov_box_ring(px, w, h, c, b, 2.5f);
        int ls = ts; while (ls > 1 && PF_CAP * ls > fminf(b[2], b[3])) ls--;   // smaller on a small button (-, +)
        if (c->label[0]) ov_text(px, w, h, b[0], b[1], c->label, ls);
    }
    ov_canvas strip = {px, w, 0, 0, w, h + sh};
    for (int i = 0; i < SP_N; i++) {   // the sprites (the knobs are drawn only as sprites, where the finger has them)
        float x = g_ov.sp[i][0], y = g_ov.sp[i][1], r = g_ov.sp[i][2], b[4] = {x, y, r, g_ov.sp[i][3]}; if (!r) continue;
        if (i == SP_DISC) cv_disc(&strip, x, y, r, C_WHITE);
        else if (i >= SP_GREEN && i <= SP_GREY) { static const uint8_t k[4][4] = {{80, 220, 100, 255}, {255, 210, 40, 255}, {240, 70, 60, 255}, {120, 140, 160, 255}}; cv_rrect(&strip, x - r, y - r, x + r, y + r, 0, k[i - SP_GREEN]); }
        else if (i == SP_BLACK || i == SP_WHITE || i == SP_ACCENT) { static const uint8_t k[4] = {0, 0, 0, 255}; cv_rrect(&strip, x - r, y - r, x + r, y + r, 0, i == SP_BLACK ? k : i == SP_WHITE ? C_WHITE : C_ACCENT); }
        else if (OV_CTLS[i].kind == OV_MENU) ov_menu_icon(&strip, &OV_CTLS[i], b);
        else if (OV_CTLS[i].kind == OV_BUTTON) cv_box(&strip, &OV_CTLS[i], b, fminf(b[2], b[3]) * 0.07f, C_WHITE);   // inset as the disc's 0.93
        else ov_circle(px, w, h + sh, x, y, r, 2.5f);
    }
}
typedef struct { float pos[4], uv[4], alpha; } ov_quad;
static void ov_draw(VkCommandBuffer cb, const ov_quad *q) { vkCmdPushConstants(cb, g_ov.layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof *q, q); vkCmdDraw(cb, 6, 1, 0, 0); }
static void ov_rect(VkCommandBuffer cb, float x0, float y0, float x1, float y1, float u0, float v0, float u1, float v1, float alpha) {   // screen pixels, texels
    float W = (float)g_sext.width, H = (float)g_sext.height, tw = (float)g_ov.w, th = (float)(g_ov.h + g_ov.sh + g_ov.ph + g_ov.gh);
    ov_quad q = {{x0 / W * 2 - 1, y0 / H * 2 - 1, x1 / W * 2 - 1, y1 / H * 2 - 1}, {u0 / tw, v0 / th, u1 / tw, v1 / th}, alpha}; ov_draw(cb, &q);
}
static void ov_sprite(VkCommandBuffer cb, int i, float sx, float sy, float r, float alpha) {   // sprite i centred on screen pixel (sx, sy), r screen pixels in half width
    float k = r / g_ov.sp[i][2], hx = g_ov.sp[i][2] + 3, hy = g_ov.sp[i][3] + 3;
    ov_rect(cb, sx - hx * k, sy - hy * k, sx + hx * k, sy + hy * k, g_ov.sp[i][0] - hx, g_ov.sp[i][1] - hy, g_ov.sp[i][0] + hx, g_ov.sp[i][1] + hy, alpha);
}
// The theme's sprites (overlay_layout.h ov_tsprite): the design's CSS pixels scaled by the window's height over the design's (and dm_overlay_scale), each at its
// offset from its control's centre. Decorations first, then each control in the table's order: a held button, d-pad direction or stick in its held sprite,
// a stick's knob where the finger has it (as far as the design lets it travel); the menu button last (ov_theme_menu), over everything
static void ov_tsp(VkCommandBuffer cb, const ov_theme *t, const ov_tsprite *s, float cx, float cy, float k, float alpha) {
    float W = (float)g_sext.width, H = (float)g_sext.height, x0 = cx + s->ox * k, y0 = cy + s->oy * k, x1 = x0 + s->w / t->scale * k, y1 = y0 + s->h / t->scale * k;
    ov_quad q = {{x0 / W * 2 - 1, y0 / H * 2 - 1, x1 / W * 2 - 1, y1 / H * 2 - 1}, {s->u / t->w, s->v / t->h, (s->u + s->w) / t->w, (s->v + s->h) / t->h}, alpha}; ov_draw(cb, &q);
}
static float ov_glow(int64_t t, int64_t now) {   // a held button's glow: bright at the press, fading to a steady one
    if (!t) return 0;
    float f = (float)(now - t) / OV_FLASH_NS; return f >= 1 ? 0.22f : 0.22f + 0.48f * (1 - f) * (1 - f);
}
// The frame rate counter: the game's frames shown per second, measured over half a second, with the chip's and the battery's temperature and the Vulkan driver
// in use, in a corner of the window (the pause menu's Counter and Style tabs, overlay_layout.h fpso_*: the rows, the corner, the colour, the outline or a dark block
// behind, the letters' size). The rows are put together from the characters of OV_FPS_CHARS on every present, so a changing number needs no upload. The characters are
// rasterized in the current size: three sets (the colour, red for a temperature too hot, black for the outline), wrapped into rows of the atlas
static struct {
    uint32_t code;
    char text[5];
    int advance;
} fps_glyph[sizeof OV_FPS_CHARS];
static int fps_glyph_count, fps_widest, fps_digit_width;

static void ov_fps_init_glyphs(void) {
    if (fps_glyph_count) return;
    const char *s = OV_FPS_CHARS;
    while (*s) {
        const char *start = s;
        int i = fps_glyph_count++;
        fps_glyph[i].code = pf_next(&s);
        memcpy(fps_glyph[i].text, start, s - start);
        int width = pf_width(dm_overlay_font(), fps_glyph[i].text);
        fps_glyph[i].advance = width;
        if (width > fps_widest) fps_widest = width;
        if (fps_glyph[i].code >= '0' && fps_glyph[i].code <= '9' && width > fps_digit_width) fps_digit_width = width;
    }
}
static int ov_fps_index(uint32_t code) {
    for (int i = 0; i < fps_glyph_count; i++) if (fps_glyph[i].code == code) return i;
    return -1;
}
static float ov_fps_cell(void) { return (float)fps_widest * g_ov.gs + 2 + 2 * g_ov.pad; }
static float ov_fps_adv(int i) {
    if (i < 0) return 0;
    uint32_t code = fps_glyph[i].code;
    int width = (code >= '0' && code <= '9') || code == ' ' ? fps_digit_width : fps_glyph[i].advance;
    return (float)width * g_ov.gs + 2;
}
static int ov_fps_key(int o) { int ol = fpso_outline(o); return fpso_colour(o) << 8 | fpso_size(o) << 4 | (ol >= FPSO_THIN ? ol : 0); }   // what the atlas holds (a change rasterizes it again: overlay_ready)
static void ov_fps_dims(uint32_t w, uint32_t h, int o) {   // the letters' scale for the size chosen, the outline's room and the atlas rows (g_ov.gs, pad, gl, cpr, gh)
    ov_fps_init_glyphs();
    int n = fps_glyph_count, base = (int)fmaxf(2, roundf(h * 0.022f / PF_CAP)), s = fpso_scale(base, fpso_size(o)), ol = fpso_outline(o);
    for (;; s--) {
        g_ov.gs = (uint32_t)s; g_ov.pad = ol >= FPSO_THIN ? (uint32_t)((ol - FPSO_NONE) * s) : 0; g_ov.cpr = (uint32_t)(w / ov_fps_cell());
        if (g_ov.cpr >= 1 || s <= 1) break;   // (a window too narrow for a single character: not seen)
    }
    if (!g_ov.cpr) g_ov.cpr = 1;
    g_ov.gl = (PF_CAP + 3) * g_ov.gs + 4 + 2 * g_ov.pad; g_ov.gh = g_ov.gl * ((3 * n + g_ov.cpr - 1) / g_ov.cpr);
}
static void ov_fps_glyphs(int o) {   // the characters into the rows under the panel
    ov_canvas cv = {g_ov.px, g_ov.w, 0, g_ov.h + g_ov.sh + g_ov.ph, g_ov.w, g_ov.gh};
    int n = fps_glyph_count, c = fpso_colour(o), pad = (int)g_ov.pad, gs = (int)g_ov.gs;
    const uint8_t ink[4] = {FPSO_RGB[c][0], FPSO_RGB[c][1], FPSO_RGB[c][2], 255}, black[4] = {0, 0, 0, 255};
    for (int id = 0; id < 3 * n; id++) {   // the colour, then the same characters in red (a temperature too hot: ov_fps), then in black
        const char *one = fps_glyph[id % n].text;
        float x = (id % (int)g_ov.cpr) * ov_fps_cell() + pad + 1 + g_ov.gs * 0.5f, cy = (id / (int)g_ov.cpr) * (float)g_ov.gl + g_ov.gl / 2.0f;
        if (id < 2 * n) cv_text(&cv, x, cy, one, (int)g_ov.gs, id < n ? ink : C_HOT);
        else for (int dy = -pad; dy <= pad; dy += gs) for (int dx = -pad; dx <= pad; dx += gs) cv_text(&cv, x + dx, cy + dy, one, gs, black);   // the glyph's shape grown by pad texels every way: a glyph is a union of gs x gs blocks on the gs grid and pad a multiple of gs, so steps of gs give the same shape (7 x 7 draws for Thick, not (6 gs + 1)^2)
    }
}
__attribute__((weak)) void dm_android_temps(int *soc, int *bat) { (void)soc; (void)bat; }   // (front_android.c; absent in other builds)
static float ov_fps_len(const char *s, float k) { float w = 0; while (*s) w += ov_fps_adv(ov_fps_index(pf_next(&s))) * k; return w; }
static void ov_fps_text(VkCommandBuffer cb, int set, const char *s, float x, float y, float k) {   // a row's characters from the atlas' set (0 colour, 1 red, 2 black); (x, y): its top left
    int n = fps_glyph_count; float gy = (float)(g_ov.h + g_ov.sh + g_ov.ph), pd = (float)g_ov.pad * k;
    while (*s) {
        uint32_t code = pf_next(&s);
        int i = ov_fps_index(code);
        if (i < 0) continue;
        float left = x - pd;
        x += ov_fps_adv(i) * k;
        if (code == ' ') continue;
        int id = set * n + i; float u = (float)(id % (int)g_ov.cpr) * ov_fps_cell(), v = gy + (float)(id / (int)g_ov.cpr) * (float)g_ov.gl;
        ov_rect(cb, left, y - pd, left + ov_fps_cell() * k, y - pd + g_ov.gl * k, u, v, u + ov_fps_cell(), v + g_ov.gl, 1);
    }
}
__attribute__((weak)) double dm_perf_period_ms(void) { return 0; }   // perf_android.c: the present period in force (the game's, or the adaptive step's when longer)
static int64_t g_fg_menu;   // the last time the pause menu was drawn (the game is held while it is open): an interval across it is no frame drop
static int fg_intervals(float *ms) {   // the graph's samples, newest first: the intervals (ms) between shown presents, at most FG_N; 0 when fewer than two presents
    uint64_t h = atomic_load_explicit(&g_fg_head, memory_order_acquire), ts[FG_N + 1]; int m = h > FG_N + 1 ? FG_N + 1 : (int)h, c = 0;
    for (int j = 0; j < m; j++) ts[j] = atomic_load_explicit(&g_fg_ts[(h - (uint64_t)m + (uint64_t)j) & 127], memory_order_relaxed);
    for (int j = m - 1; j >= 1 && c < FG_N; j--) {
        if (ts[j] <= ts[j - 1]) continue;
        uint64_t d = ts[j] - ts[j - 1]; if (d > 2000000000ull) break;   // a pause (the background, a long load): the history before it is not drawn
        if (g_fg_menu && ts[j - 1] <= (uint64_t)g_fg_menu && (uint64_t)g_fg_menu < ts[j]) continue;   // the interval the menu held the game in
        ms[c++] = (float)d / 1e6f;
    }
    return c;
}
static void ov_fps_blk(VkCommandBuffer cb, int sp, float x0, float y0, float x1, float y1, float alpha) { float bx = g_ov.sp[sp][0], by = g_ov.sp[sp][1]; ov_rect(cb, x0, y0, x1, y1, bx - 2, by - 2, bx + 2, by + 2, alpha); }
static void ov_fps_graph(VkCommandBuffer cb, float x0, float x1, float y0, float y1) {   // the bars (newest on the right, from the bottom up) over the target line; the area is y0..y1
    float ms[FG_N], tg = (float)dm_perf_period_ms(); int c = fg_intervals(ms);
    if (!(tg >= 4 && tg <= 100)) tg = 16.667f;
    float sw = (x1 - x0) / FG_N, gh = y1 - y0;
    for (int i = 0; i < c; i++) {
        float hh = fmaxf(1, fminf(ms[i], 3 * tg) / (3 * tg) * gh);
        ov_fps_blk(cb, ms[i] <= tg * 1.15f ? SP_GREEN : ms[i] <= tg * 1.6f ? SP_AMBER : SP_RED, x1 - (i + 1) * sw, y1 - hh, x1 - i * sw, y1, 0.95f);
    }
    ov_fps_blk(cb, SP_GREY, x0, y1 - 1, x1, y1, 0.35f);   // (a baseline: the graph's extent shows before it has filled)
    float t = fmaxf(1, gh * 0.025f), ly = y1 - gh / 3;   // (the target at a third of the height: the tallest bar is 3 x the target)
    ov_fps_blk(cb, SP_GREY, x0, ly - t / 2, x1, ly + t / 2, 0.85f);
}
static void ov_fps(VkCommandBuffer cb, int64_t now) {   // one value a row: FPS, then the chip's and the battery's temperature where the device gives them, the driver
    static uint64_t n0, displayed0;
    static int64_t t0;
    static int fps = -1, display_fps = -1, was_measured = -1;
    uint64_t n = atomic_load(&g_fps_frames);
    int measured = framegen_display_clock();
    if (measured != was_measured) { t0 = 0; was_measured = measured; }
    uint64_t displayed = measured ? g_real_displayed + g_generated_displayed : g_real_presented + g_generated_presented;
    if (!t0 || now - t0 >= 500000000ll) {
        double seconds = (now - t0) / 1e9;
        if (!t0 || seconds > 2) fps = display_fps = -1;
        else {
            fps = (int)((n - n0) / seconds + 0.5);
            display_fps = displayed > displayed0 ? (int)((displayed - displayed0) / seconds + 0.5) : -1;
        }
        t0 = now; n0 = n; displayed0 = displayed;
    }
    int o = dm_fps_opts(), want = fpso_rows(o);
    char rows[5][32]; int nr = 0, hot[5] = {0};
    if (want & FPSO_FPS) {
        if (dm_framegen_enabled()) {
            const char *render = TR("RENDER", "渲染");
            const char *output = measured ? TR("DISPLAY", "显示") : TR("PRESENT", "提交");
            if (fps < 0) snprintf(rows[nr++], 32, "%s --", render); else snprintf(rows[nr++], 32, "%s %d", render, fps);
            if (display_fps < 0) snprintf(rows[nr++], 32, "%s --", output); else snprintf(rows[nr++], 32, "%s %d", output, display_fps);
        } else if (fps < 0) snprintf(rows[nr++], 32, "FPS --");
        else snprintf(rows[nr++], 32, "FPS %d", fps > 999 ? 999 : fps);
    }
    int soc = -1000, bat = -1000; if (want & (FPSO_SOC | FPSO_BAT)) dm_android_temps(&soc, &bat);   // front_android.c: the chip's hottest CPU / GPU zone and the battery, whole degrees C (-1000: not known)
    // red from where it is dangerously hot: the chip at 80 C (phones throttle hard in the high 80s), the battery at 45 C (Android's warnings and charging limits)
    if ((want & FPSO_SOC) && soc > -100 && soc < 1000) { hot[nr] = soc >= 80; snprintf(rows[nr++], 32, "SOC %dC", soc); }
    if ((want & FPSO_BAT) && bat > -100 && bat < 1000) { hot[nr] = bat >= 45; snprintf(rows[nr++], 32, "BAT %dC", bat); }
    if (want & FPSO_DRV) snprintf(rows[nr++], 32, "%s", g_vk_driver);
    int gr = (want & FPSO_GRAPH) != 0;   // the frame-time graph under the rows: as wide as the block, at least 24 digits, 2.5 text lines high
    if (!nr && !gr) return;
    float W = (float)g_sext.width, H = (float)g_sext.height, k = W / g_ov.w, ch = (float)(g_ov.gl - 2 * g_ov.pad) * k, m = H * 0.02f, pad = ch * 0.2f, lh = ch * 1.1f;
    float bx = g_ov.sp[SP_BLACK][0], by = g_ov.sp[SP_BLACK][1], wmax = 0;
    for (int r = 0; r < nr; r++) wmax = fmaxf(wmax, ov_fps_len(rows[r], k));
    float bw = ch * 0.5f + wmax, bh_t = nr ? 2 * pad + ch + (nr - 1) * lh : pad, gh = 0, gw = 0;
    if (gr) {   // the graph: 24 digits wide, but at most a quarter of the window (the letters of a large size grow, the graph does not), its height in proportion (2.5 text lines at 24 digits)
        float full = 24 * ov_fps_adv(ov_fps_index('0')) * k, f = fminf(1, W * 0.25f / full); gw = full * f; gh = 2.5f * lh * f;
        bw = fmaxf(bw, ch * 0.5f + gw);
    }
    float bh = bh_t + (gr ? gh + pad : 0), left = fpso_pos(o) & 1 ? W - m - bw : m, top = fpso_pos(o) & 2 ? H - m - bh : m;   // the block, in its corner
    int ol = fpso_outline(o);
    if (ol == FPSO_BOX) ov_rect(cb, left, top, left + bw, top + bh, bx - 2, by - 2, bx + 2, by + 2, 0.45f);
    float gx0 = fpso_pos(o) & 1 ? left + bw - ch * 0.25f - gw : left + ch * 0.25f, gx1 = gx0 + gw;   // (the graph in the block's corner side)
    if (ol != FPSO_BOX && gr) ov_rect(cb, gx0, top + bh_t, gx1, top + bh_t + gh, bx - 2, by - 2, bx + 2, by + 2, 0.45f);   // (without the block: a backdrop for the bars alone)
    for (int pass = ol >= FPSO_THIN ? 0 : 1; pass < 2; pass++)   // the outline (the black set: the glyphs grown by 1, 2 or 3 font texels) under the colour
        for (int r = 0; r < nr; r++) {
            float x = fpso_pos(o) & 1 ? left + bw - ch * 0.25f - ov_fps_len(rows[r], k) : left + ch * 0.25f, y = top + pad + r * lh;   // (the right corners: the rows end at the block's right edge)
            ov_fps_text(cb, pass ? (hot[r] ? 1 : 0) : 2, rows[r], x, y, k);
        }
    if (gr) ov_fps_graph(cb, gx0, gx1, top + bh_t, top + bh_t + gh);
}
static float ov_band_h(float W, float H) { float y0, bh; return ov_band(W, H, &y0, &bh) ? bh : H; }   // the gamepad's window height (overlay_layout.h ov_band)
static void ov_theme_draw(VkCommandBuffer cb, const ov_theme *t, float alpha) {   // (alpha: the player's opacity; each control at its own size factor)
    float W = (float)g_sext.width, H = (float)g_sext.height, k = ov_band_h(W, H) / t->dh * dm_overlay_scale(), b[4]; const ov_ctl *L = OV_LAYOUTS[t->layout];
    for (int j = 0; j < t->n; j++) if (t->sp[j].state == OVT_DECOR) { const ov_ctl *c = &L[t->sp[j].ctl]; if (ov_off(c)) continue; ov_box(c, W, H, b); ov_tsp(cb, t, &t->sp[j], b[0], b[1], k * ov_cscale(c), alpha); }
    for (int i = 0; i < OV_N; i++) {
        const ov_ctl *c = &L[i]; if (c->kind == OV_MENU || ov_off(c)) continue;
        ov_box(c, W, H, b); float kc = k * ov_cscale(c); int stick = c->kind == OV_STICK_L || c->kind == OV_STICK_R, held = c->kind != OV_DPAD && dm_overlay_pressed(i, 0) != 0;
        float kx = 0, ky = 0; if (stick) { dm_overlay_knob(c->kind == OV_STICK_R, &kx, &ky); kx *= t->travel * kc; ky *= t->travel * kc; dm_overlay_stick_at(c->kind == OV_STICK_R, W, H, b); }   // (Stick area half screen: base and knob where the finger went down)
        for (int j = 0; j < t->n; j++) {
            const ov_tsprite *s = &t->sp[j]; if (s->ctl != i || s->state == OVT_DECOR) continue;
            if (s->state == OVT_KNOB) { ov_tsp(cb, t, s, b[0] + kx, b[1] + ky, kc, alpha); continue; }
            int on = c->kind == OV_DPAD ? s->dir >= 0 && dm_overlay_pressed(i, OV_DPAD_BITS[s->dir]) != 0 : held;
            if (s->state == (on ? OVT_HELD : OVT_IDLE)) ov_tsp(cb, t, s, b[0], b[1], kc, alpha);
        }
    }
}
static void ov_theme_menu(VkCommandBuffer cb, const ov_theme *t, int i, float alpha) {
    const ov_ctl *c = &OV_LAYOUTS[t->layout][i]; float W = (float)g_sext.width, H = (float)g_sext.height, b[4]; ov_box(c, W, H, b);
    int held = dm_overlay_pressed(i, 0) != 0;
    for (int j = 0; j < t->n; j++) if (t->sp[j].ctl == i && t->sp[j].state == (held ? OVT_HELD : OVT_IDLE)) ov_tsp(cb, t, &t->sp[j], b[0], b[1], ov_band_h(W, H) / t->dh * dm_overlay_scale() * ov_cscale(c), alpha);
}
static void ov_block(VkCommandBuffer cb, int sp, float x0, float y0, float x1, float y1, float alpha) {   // a solid rectangle in a block sprite's colour
    float bx = g_ov.sp[sp][0], by = g_ov.sp[sp][1]; ov_rect(cb, x0, y0, x1, y1, bx - 2, by - 2, bx + 2, by + 2, alpha);
}
static void ov_frame(VkCommandBuffer cb, int sp, const float b[4], float t, float alpha) {   // a rectangle's outline around a control's box (b: ov_box), t pixels thick
    float x0 = b[0] - b[2] - t, x1 = b[0] + b[2] + t, y0 = b[1] - b[3] - t, y1 = b[1] + b[3] + t;
    ov_block(cb, sp, x0, y0, x1, y0 + t, alpha); ov_block(cb, sp, x0, y1 - t, x1, y1, alpha); ov_block(cb, sp, x0, y0 + t, x0 + t, y1 - t, alpha); ov_block(cb, sp, x1 - t, y0 + t, x1, y1 - t, alpha);
}
static void ov_render(VkCommandBuffer cb, int mode, int menu, int fps) {   // mode (dm_overlay_visible): 0 nothing, 1 the gamepad, 2 and 3 the menu button alone
    float W = (float)g_sext.width, H = (float)g_sext.height, op = dm_overlay_opacity();
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); int64_t now = (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
    int edit = menu >= 0 && !(menu & OVT_ST) && (menu & OVE_ST);   // the layout editor: the gamepad over the held frame, every control (shown or not)
    if (edit) mode = 1;
    float bx = g_ov.sp[SP_BLACK][0], by = g_ov.sp[SP_BLACK][1];
    if (menu >= 0) g_fg_menu = now;   // (the counter's graph skips the interval across the menu)
    if (menu >= 0 && !edit) {   // paused: the frame dimmed, the panel, and the menu button (which closes it)
        ov_rect(cb, 0, 0, W, H, bx - 2, by - 2, bx + 2, by + 2, 0.55f);
        if (fps && !(menu & OVT_ST)) ov_fps(cb, now);   // (the counter's preview on the Counter and Style tabs: under the panel, which stays readable; not over a game's text entry, OVT_ST)
        float r[4]; ov_menu_rect(W, H, r);
        ov_rect(cb, r[0], r[1], r[0] + r[2], r[1] + r[3], 0, (float)(g_ov.h + g_ov.sh), (float)g_ov.pw, (float)(g_ov.h + g_ov.sh + g_ov.ph), 1);
    } else if (edit) {
        ov_rect(cb, 0, 0, W, H, bx - 2, by - 2, bx + 2, by + 2, 0.30f);
        if (menu & OVE_GRID_ON) {
            float y0 = 0, bh = H; ov_band(W, H, &y0, &bh);   // (the snap grid of ov_drag_place: over the band under the picture, if any)
            float step = bh / OVE_GRID_ROWS, t = fmaxf(1, H * 0.001f);
            for (int i = 1; i * step < W; i++) { float x = i * step; ov_block(cb, SP_WHITE, x - t / 2, y0, x + t / 2, H, 0.20f); }
            for (int i = 1; i < OVE_GRID_ROWS; i++) { float y = y0 + i * step; ov_block(cb, SP_WHITE, 0, y - t / 2, W, y + t / 2, 0.20f); }
        }
    }
    const ov_theme *th = g_tt[g_ov.lay].ready == 1 ? g_tt[g_ov.lay].t : NULL; int tbound = 0;   // (the theme's texture bound)
    if ((menu < 0 || edit) && mode == 1 && th) {
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_ov.layout, 0, 1, &g_tt[g_ov.lay].set, 0, NULL); tbound = 1;
        ov_theme_draw(cb, th, op);
    } else if ((menu < 0 || edit) && mode == 1) {   // without a theme: the outlines (their opacity: 60% looks as they always did), the knobs and the glows
        float fo = fminf(1, op / 0.6f);
        ov_rect(cb, 0, 0, W, H, 0, 0, (float)g_ov.w, (float)g_ov.h, fo);
        for (int i = 0; i < OV_N; i++) { const ov_ctl *c = &OV_CTLS[i]; float b[4]; ov_box(c, W, H, b); if (ov_off(c)) continue;
            if (c->kind == OV_STICK_L || c->kind == OV_STICK_R) {
                float dx, dy; dm_overlay_knob(c->kind == OV_STICK_R, &dx, &dy); float travel = b[2] * (1 - OV_KNOB);   // the knob's edge reaches the ring
                // Stick area half screen: the ring is in the raster at the stick's place, so a stick held elsewhere gets a faint disc there under its knob
                if (dm_overlay_stick_at(c->kind == OV_STICK_R, W, H, b)) ov_sprite(cb, SP_DISC, b[0], b[1], b[2], 0.25f * fo);
                ov_sprite(cb, i, b[0] + dx * travel, b[1] + dy * travel, b[2] * OV_KNOB, fo);
            } else if (c->kind == OV_BUTTON) { float g = ov_glow(dm_overlay_pressed(i, 0), now); if (g <= 0) continue;
                if (!ov_round(c)) ov_sprite(cb, i, b[0], b[1], b[2], g); else ov_sprite(cb, SP_DISC, b[0], b[1], b[2] * 0.93f, g); }
            else if (c->kind == OV_DPAD) for (int k = 0; k < 4; k++) {
                float g = ov_glow(dm_overlay_pressed(i, OV_DPAD_BITS[k]), now), ox, oy, dr; if (g <= 0) continue;
                ov_dpad_dir(k, &ox, &oy, &dr); ov_sprite(cb, SP_DISC, b[0] + ox * b[2], b[1] + oy * b[2], dr * b[2] * 0.93f, g);
            }
        }
    }
    for (int i = 0; i < OV_N; i++) if (OV_CTLS[i].kind == OV_MENU && mode && !ov_off(&OV_CTLS[i])) {   // the menu button, on top of the controls, where the player put it (not with DM_MENU_BUTTON=0; fades out in Auto-hide mode)
        float ma = (mode == 1 && (menu < 0 || edit) ? fmaxf(op, 0.5f) : OV_MENU_ALPHA) * dm_menu_btn_fade(now);
        if (ma <= 0.001f) continue;
        if (th) { if (!tbound) { vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_ov.layout, 0, 1, &g_tt[g_ov.lay].set, 0, NULL); tbound = 1; }
                  ov_theme_menu(cb, th, i, ma); continue; }
        const ov_ctl *c = &OV_CTLS[i]; float b[4], g = ov_glow(dm_overlay_pressed(i, 0), now); ov_box(c, W, H, b);
        ov_sprite(cb, i, b[0], b[1], b[2], ma);
        if (g > 0) ov_sprite(cb, i, b[0], b[1], b[2], g);
    }
    if (tbound) vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_ov.layout, 0, 1, &g_ov.set, 0, NULL);   // the rest is the procedural texture's
    if (edit) {   // every control's box faintly, the chosen one in the accent colour; the toolbar; the prompt over a darker frame
        int sel = (menu >> 8 & 255) - 1; float t = fmaxf(2, H * 0.003f);
        for (int i = 0; i < OV_N; i++) { float b[4]; ov_box(&OV_CTLS[i], W, H, b);
            if (dm_overlay_hidden(dm_overlay_layout(), i)) ov_block(cb, SP_BLACK, b[0] - b[2], b[1] - b[3], b[0] + b[2], b[1] + b[3], 0.60f);   // hidden in play: darkened here
            if (i == sel) ov_frame(cb, SP_ACCENT, b, 2 * t, 1); else ov_frame(cb, SP_WHITE, b, t, 0.35f); }
        float tb[4], pr[4], a[4], p[4], y0 = (float)(g_ov.h + g_ov.sh); ov_ed_rects(tb, pr); ov_ed_rect(W, H, a); ov_ed_prompt_rect(W, H, p);
        ov_rect(cb, a[0], a[1], a[0] + a[2], a[1] + a[3], tb[0], y0 + tb[1], tb[0] + tb[2], y0 + tb[1] + tb[3], 1);
        if (menu & 1) {
            ov_rect(cb, 0, 0, W, H, bx - 2, by - 2, bx + 2, by + 2, 0.45f);
            ov_rect(cb, p[0], p[1], p[0] + p[2], p[1] + p[3], pr[0], y0 + pr[1], pr[0] + pr[2], y0 + pr[1] + pr[3], 1);
        }
    }
    if (fps && menu < 0) ov_fps(cb, now);
}
// the theme's atlas for a layout into its texture, once (overlay_theme.c reads it at the first present that shows the gamepad in that layout): copied in this
// present's command buffer; its staging buffer goes at a later present, once the copy has run (its slot's fence signalled, or the slot came round again)
static void ov_theme_upload(VkCommandBuffer cb, uint32_t k, int lay) {
    typeof(g_tt[0]) *T = &g_tt[lay];
    if (T->up && (k == T->upk || vkWaitForFences(V.dev, 1, &g_pfence[T->upk], 1, 0) == VK_SUCCESS)) { vkDestroyBuffer(V.dev, T->up, NULL); vkFreeMemory(V.dev, T->upm, NULL); T->up = VK_NULL_HANDLE; }
    if (T->ready) return;
    const ov_theme *t = dm_overlay_theme(lay); T->ready = -1;
    if (!t || !t->px) return;
    VkImageCreateInfo ic = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, {(uint32_t)t->w, (uint32_t)t->h, 1}, 1, 1, VK_SAMPLE_COUNT_1_BIT,
        VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED};
    VKCHK(vkCreateImage(V.dev, &ic, NULL, &T->img)); VkMemoryRequirements rq; vkGetImageMemoryRequirements(V.dev, T->img, &rq);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, rq.size, vk_mem_type(rq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)};
    VKCHK(vkAllocateMemory(V.dev, &ai, NULL, &T->mem)); VKCHK(vkBindImageMemory(V.dev, T->img, T->mem, 0));
    VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, T->img, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, {0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VKCHK(vkCreateImageView(V.dev, &vi, NULL, &T->view));
    VkDeviceSize n = (VkDeviceSize)t->w * t->h * 4;
    VkBufferCreateInfo bc = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, n, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_SHARING_MODE_EXCLUSIVE};
    VKCHK(vkCreateBuffer(V.dev, &bc, NULL, &T->up)); VkMemoryRequirements bq; vkGetBufferMemoryRequirements(V.dev, T->up, &bq);
    VkMemoryAllocateInfo bi = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, bq.size, vk_mem_type(bq.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0)};
    VKCHK(vkAllocateMemory(V.dev, &bi, NULL, &T->upm)); VKCHK(vkBindBufferMemory(V.dev, T->up, T->upm, 0));
    void *px; VKCHK(vkMapMemory(V.dev, T->upm, 0, VK_WHOLE_SIZE, 0, &px)); memcpy(px, t->px, (size_t)n);   // (freeing the memory unmaps it)
    dm_overlay_theme_done(t);
    VkDescriptorSetAllocateInfo da = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, g_ov.pool, 1, &g_ov.dsl};
    if (vkAllocateDescriptorSets(V.dev, &da, &T->set)) { VKRED_ONCE(95, "overlay theme descriptor set failed: the gamepad is drawn without its theme"); return; }
    VkDescriptorImageInfo ii = {g_ov.samp, T->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet wr = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, T->set, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii};
    vkUpdateDescriptorSets(V.dev, 1, &wr, 0, NULL);
    VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, T->img, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    VkBufferImageCopy c = {0, (uint32_t)t->w, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {(uint32_t)t->w, (uint32_t)t->h, 1}};
    vkCmdCopyBufferToImage(cb, T->up, T->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT; b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    T->t = t; T->upk = k; T->ready = 1;
}
static int overlay_ready(VkCommandBuffer cb, uint32_t k, int menu) {   // k: this present's slot (its fence is not signalled yet)
    uint32_t w = g_sext.width / 2, h = g_sext.height / 2; int lay = dm_overlay_layout();
    if (!g_ov.dsl) {
        VkDescriptorSetLayoutBinding b = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
        VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 1, &b}; VKCHK(vkCreateDescriptorSetLayout(V.dev, &li, NULL, &g_ov.dsl));
        VkPushConstantRange pr = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(ov_quad)};
        VkPipelineLayoutCreateInfo pl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &g_ov.dsl, 1, &pr}; VKCHK(vkCreatePipelineLayout(V.dev, &pl, NULL, &g_ov.layout));
        VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 3}; VkDescriptorPoolCreateInfo pi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, 3, 1, &ps};   // the procedural texture, a theme atlas per layout
        VKCHK(vkCreateDescriptorPool(V.dev, &pi, NULL, &g_ov.pool));
        VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, g_ov.pool, 1, &g_ov.dsl}; VKCHK(vkAllocateDescriptorSets(V.dev, &ai, &g_ov.set));
        VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, NULL, 0, VK_FILTER_LINEAR, VK_FILTER_LINEAR, VK_SAMPLER_MIPMAP_MODE_NEAREST,
            VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
        VKCHK(vkCreateSampler(V.dev, &si, NULL, &g_ov.samp));
    }
    if (g_ov.pfmt != g_sfmt) {   // the pipeline renders into the swapchain's format (the last format's goes: swap_destroy waited for the device on every path that changes g_sfmt)
        if (g_ov.pipe) { vkDestroyPipeline(V.dev, g_ov.pipe, NULL); g_ov.pipe = VK_NULL_HANDLE; }
        VkShaderModule vm, fm;
        VkShaderModuleCreateInfo vc = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof overlay_vert_spv, overlay_vert_spv}; VKCHK(vkCreateShaderModule(V.dev, &vc, NULL, &vm));
        VkShaderModuleCreateInfo fc = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof overlay_frag_spv, overlay_frag_spv}; VKCHK(vkCreateShaderModule(V.dev, &fc, NULL, &fm));
        VkPipelineShaderStageCreateInfo ss[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, vm, "main", NULL},
                                                {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fm, "main", NULL}};
        VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, 0};
        VkPipelineViewportStateCreateInfo vs = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, NULL, 1, NULL};
        VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, NULL, 0, 0, 0, VK_POLYGON_MODE_FILL, VK_CULL_MODE_NONE, VK_FRONT_FACE_COUNTER_CLOCKWISE, 0, 0, 0, 0, 1};
        VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0, VK_SAMPLE_COUNT_1_BIT};
        VkPipelineColorBlendAttachmentState ba = {1, VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_OP_ADD, VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_OP_ADD, 0xf};
        VkPipelineColorBlendStateCreateInfo cbs = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0, 0, 0, 1, &ba};
        VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR}; VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0, 2, dyn};
        VkPipelineRenderingCreateInfo rci = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, NULL, 0, 1, &g_sfmt};
        if (!V.has_dynrender && g_ov.rp) { ov_fb_drop(); vkDestroyRenderPass(V.dev, g_ov.rp, NULL); g_ov.rp = VK_NULL_HANDLE; }   // the pass follows the swapchain's format, as the pipeline does
        VkRenderPass orp = V.has_dynrender ? VK_NULL_HANDLE : ov_rp();
        if (!V.has_dynrender && !orp) { vkDestroyShaderModule(V.dev, vm, NULL); vkDestroyShaderModule(V.dev, fm, NULL); return 0; }
        VkGraphicsPipelineCreateInfo ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, orp ? NULL : &rci, 0, 2, ss, &vi, &ia, NULL, &vs, &rs, &ms, NULL, &cbs, &dy, g_ov.layout, orp};
        VkResult r = vkCreateGraphicsPipelines(V.dev, V.pcache, 1, &ci, NULL, &g_ov.pipe);
        vk_pipeline_cache_changed();
        vkDestroyShaderModule(V.dev, vm, NULL); vkDestroyShaderModule(V.dev, fm, NULL);
        if (r) { VKRED_ONCE(92, "overlay pipeline failed: %d", r); return 0; }
        g_ov.pfmt = g_sfmt;
    }
    ov_theme_upload(cb, k, lay);
    int fo = dm_fps_opts();   // (read once: a menu press between the reads below would leave the atlas at the old size under the new key)
    if (g_ov.w != w || g_ov.h != h || g_ov.lay != lay || g_ov.fk != ov_fps_key(fo) || (g_tt[lay].ready != 1 && g_ov.cver != dm_overlay_custom_ver())) {   // (re)rasterize for this window size and layout
        g_ov.cver = dm_overlay_custom_ver();   // (and, without a theme, the player's own layout: the outlines are in the static layer)
        vkDeviceWaitIdle(V.dev);
        if (g_ov.view) { vkDestroyImageView(V.dev, g_ov.view, NULL); vkDestroyImage(V.dev, g_ov.img, NULL); vkFreeMemory(V.dev, g_ov.mem, NULL); vkDestroyBuffer(V.dev, g_ov.up, NULL); vkFreeMemory(V.dev, g_ov.upm, NULL); if (g_ov.px && g_ov.px != g_ov.map) free(g_ov.px); g_ov.px = NULL; g_ov.map = NULL; }
        g_ov.lay = lay; uint32_t sh = ov_layout_sprites(w, h); float mr[4]; ov_menu_rect((float)g_sext.width, (float)g_sext.height, mr);
        g_ov.pw = (uint32_t)(mr[2] / 2) + 1; g_ov.ph = (uint32_t)(mr[3] / 2) + 1; if (g_ov.pw > w) g_ov.pw = w;
        ov_fps_dims(w, h, fo); g_ov.fk = ov_fps_key(fo);   // the counter's characters: 2.2% of the window's height, at the size chosen
        uint32_t th = h + sh + g_ov.ph + g_ov.gh;
        VkImageCreateInfo ic = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, {w, th, 1}, 1, 1, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL,
            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED};
        VKCHK(vkCreateImage(V.dev, &ic, NULL, &g_ov.img)); VkMemoryRequirements rq; vkGetImageMemoryRequirements(V.dev, g_ov.img, &rq);
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, rq.size, vk_mem_type(rq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)};
        VKCHK(vkAllocateMemory(V.dev, &ai, NULL, &g_ov.mem)); VKCHK(vkBindImageMemory(V.dev, g_ov.img, g_ov.mem, 0));
        VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, g_ov.img, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, {0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        VKCHK(vkCreateImageView(V.dev, &vi, NULL, &g_ov.view));
        VkBufferCreateInfo bc = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, (VkDeviceSize)w * th * 4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_SHARING_MODE_EXCLUSIVE};
        VKCHK(vkCreateBuffer(V.dev, &bc, NULL, &g_ov.up)); VkMemoryRequirements bq; vkGetBufferMemoryRequirements(V.dev, g_ov.up, &bq);
        VkMemoryAllocateInfo bi = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, bq.size, vk_mem_type(bq.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0)};
        VKCHK(vkAllocateMemory(V.dev, &bi, NULL, &g_ov.upm)); VKCHK(vkBindBufferMemory(V.dev, g_ov.up, g_ov.upm, 0));
        void *px; VKCHK(vkMapMemory(V.dev, g_ov.upm, 0, VK_WHOLE_SIZE, 0, &px)); g_ov.map = px;
        // The raster goes into a cacheable copy, and only a copy out of it (below) touches the mapped, write-combined buffer: rasterizing into that one cost 550 ms
        // a frame on an OPPO Pad (Android 15) when the pause menu was dragged, 4-6 ms in cacheable memory. Without the malloc the raster falls back to the mapped one
        g_ov.px = malloc((size_t)w * th * 4); if (!g_ov.px) g_ov.px = px;

        g_ov.w = w; g_ov.h = h; g_ov.sh = sh; ov_raster(g_ov.px, w, h, sh); memset(g_ov.px + (size_t)w * (h + sh) * 4, 0, (size_t)w * (g_ov.ph + g_ov.gh) * 4); ov_fps_glyphs(fo);
        VkDescriptorImageInfo ii = {g_ov.samp, g_ov.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet wr = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, g_ov.set, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii};
        vkUpdateDescriptorSets(V.dev, 1, &wr, 0, NULL);
        g_ov.uploaded = 0; g_ov.panel = -1;
    }
    uint32_t y0 = 0, rows = g_ov.h + g_ov.sh + g_ov.ph + g_ov.gh;   // the rows to upload
    // A fence this device's kgsl holds for half a second would freeze the whole menu: wait one frame's worth, and when the copy out of the buffer has not run yet keep
    // the panel as it was this frame: the next redraw, 33 ms on, tries again and the change lands then
    int panel_ok = 1;
    int position = dm_menu_scroll_position(); uint64_t panel_key = ov_menu_raster_key(menu, position);
    if (g_ov.uploaded && menu >= 0 && panel_key != g_ov.panel) {   // only the panel, after the last copy out of the buffer has run
        VkFence f[8]; uint32_t n = 0; for (uint32_t i = 0; i < 8; i++) if (i != k) f[n++] = g_pfence[i];
        if (vkWaitForFences(V.dev, n, f, 1, 20000000ull) == VK_TIMEOUT) panel_ok = 0;
        else { y0 = g_ov.h + g_ov.sh; rows = g_ov.ph; g_ov.uploaded = 0; }
    }
    if (panel_ok && menu >= 0 && panel_key != g_ov.panel) { ov_panel(menu, position); g_ov.panel = panel_key; }
    if (!g_ov.uploaded) {
        if (g_ov.px != g_ov.map) memcpy(g_ov.map + (size_t)y0 * g_ov.w * 4, g_ov.px + (size_t)y0 * g_ov.w * 4, (size_t)rows * g_ov.w * 4);   // the raster, into the mapped buffer, only when a copy is recorded
        VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, y0 ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, g_ov.img, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
        VkBufferImageCopy c = {(VkDeviceSize)y0 * g_ov.w * 4, g_ov.w, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, (int32_t)y0, 0}, {g_ov.w, rows, 1}};
        vkCmdCopyBufferToImage(cb, g_ov.up, g_ov.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
        b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT; b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
        g_ov.uploaded = 1;
    }
    return 1;
}
// ---- frame pacing on the display (VK_GOOGLE_display_timing) ----
// Without a time of its own a frame goes on screen at the first vsync after it is latched. Mario vs. Donkey Kong at 60 fps on the Legion Y700's 120 Hz panel was ready about
// 4.6 ms before that latch (SurfaceFlinger's latency: 12.9 ms from ready to shown, GPU 9.5-10.5 ms a frame), and about one frame in ten missed it by a millisecond or so: shown
// for three vsyncs, the next one for one (11 of 125 frames each way, a visible stutter; Hades II's title, ready far earlier, showed every frame for two). Each frame now gets a
// desired present time: the last one's plus the game's period, on the display's vsync grid (anchored at a past frame's actual present time), half a vsync before that vsync so
// it cannot go out early. A frame that would not be ready in time moves the cadence to the first vsync it can make (a "resync": one longer frame, and from then on a vsync of
// slack). The pause menu's redraws carry no time. DM_VK_PACE=0 (live) presents without times
// The pull-in (issue #147, input lag). The cadence used to move only later: a resync put it a little past the earliest vsync of a late frame, and when the frames came back
// to their own phase (the game's pacer, nvn_pace.h, keeps its phase after a frame late by less than a period, and after one late by more the next frame, its texture long
// free, comes at once), that lead stayed for good. Fire Emblem: Three Houses' title on the Y700 (60 fps, GPU 1.5 ms, 6 resyncs) showed each frame 46.5 ms after its present
// call, 15.3 ms without desired times, 29 ms with what follows. Now, when every frame of a window (hold: 60 frames to start) had 1.5 vsyncs or more beyond what the resync test needs, the cadence
// moves earlier by as many vsyncs as leave that least slack at half a vsync, one vsync a frame: its frames then still have half a vsync beyond it, what a resync leaves, so the
// two cannot take turns; each such frame shows a vsync shorter. Blasphemous 2's menu, where one 22 ms present-thread stall put 22 ms on every frame, came back one vsync each
// 2 s window at first (one vsync a window, 120 frames to start), so a game with a hitch every few seconds kept most of it. Where the
// frames come every vsync (60 fps on a 60 Hz panel) two cannot share one, so instead one frame is not shown (pace_cad.drop) and the next takes its vsync. A resync or a frame
// shown late within 4 windows of such a step doubles the window (up to 3,600 frames), and a late one takes the step back. DM_VK_PACE_PULL=0 (live) leaves the cadence as it was
typedef struct { uint64_t ideal, target, n, win_min, pend_min, last_step, step, hold, slips, per, pulls, drops; uint32_t win_n, pend, pull_k; int drop; } pace_cad;
static pace_cad g_cad;
static uint64_t g_refresh_ns, g_pace_target, g_pace_ideal, g_pace_anchor, g_pace_n, g_pace_resync, g_pace_slip; static uint32_t g_pace_id; static int g_pace_on = 1;
static uint64_t g_fg_cpu_present_ns;
__attribute__((weak)) uint64_t dm_display_refresh_ns(void) { return 0; }
enum framegen_outcome {
    FG_PAIR, FG_NO_REFRESH, FG_PACE_OFF, FG_HELD, FG_MOVIE, FG_QUEUED, FG_MODE_CHANGE,
    FG_WARMUP, FG_STALL, FG_BUNCHED, FG_REFRESH_LIMIT, FG_TARGET_LIMIT, FG_NO_HISTORY, FG_SETUP_FAILED, FG_PRESENT_FAILED, FG_OUTCOMES
};
typedef struct {
    uint64_t last_ns, short_start_ns;
    unsigned short_count;
    double interval_ns;
    double target_credit;
    unsigned stable;
    unsigned queued_frames;
    enum framegen_outcome outcome;
} framegen_cadence;

// Base the midpoint on measured render intervals. A 50 ms input interval
// can fit two presents on a 60 Hz display by alternating one and two refreshes.
static double framegen_step(framegen_cadence *cadence, uint64_t ready_ns, uint64_t refresh_ns) {
    uint64_t last = cadence->last_ns;
    uint64_t elapsed = ready_ns > last ? ready_ns - last : 0;
    int bunched = elapsed < cadence->interval_ns * 0.5;
    // Engage at 45 fps: the second short interval used to discard history and restart warmup.
    // Judge a short burst against the settled rate; its own samples must not lower that threshold.
    if (refresh_ns && elapsed && elapsed <= 100000000 && bunched &&
        cadence->stable == 4 && cadence->short_count < 2) {
        if (!cadence->short_count) cadence->short_start_ns = last;
        ++cadence->short_count;
        cadence->last_ns = ready_ns;
        cadence->outcome = FG_BUNCHED;
        return 0;
    }
    if (!last || !elapsed || elapsed > 100000000 || bunched) {
        enum framegen_outcome outcome = !last || !elapsed ? FG_WARMUP : elapsed > 100000000 ? FG_STALL : FG_BUNCHED;
        *cadence = (framegen_cadence){.last_ns = ready_ns, .outcome = outcome};
        return 0;
    }

    cadence->last_ns = ready_ns;
    // Include all intervals exactly once when the burst ends, including the recovery interval.
    double sample_ns = elapsed;
    if (cadence->short_count) {
        sample_ns = (double)(ready_ns - cadence->short_start_ns) / (cadence->short_count + 1);
        cadence->short_count = 0;
    }
    if (cadence->interval_ns) cadence->interval_ns += (sample_ns - cadence->interval_ns) * 0.25;
    else cadence->interval_ns = sample_ns;

    double half_ns = cadence->interval_ns * 0.5;
    // Preserve history when only some intervals have room for a midpoint.
    // The pair budget below distributes those spare refresh slots across frames.
    if (!refresh_ns || cadence->interval_ns <= refresh_ns * 1.02) {
        cadence->stable = 0;
        cadence->target_credit = 0;
        cadence->outcome = refresh_ns ? FG_REFRESH_LIMIT : FG_NO_REFRESH;
        return 0;
    }
    if (cadence->stable < 4) ++cadence->stable;
    cadence->outcome = cadence->stable == 4 ? FG_PAIR : FG_WARMUP;
    return cadence->stable == 4 ? fmax(half_ns, (double)refresh_ns) / 1e9 : 0;
}

static double framegen_frame_step(framegen_cadence *cadence, uint64_t ready_ns, uint64_t refresh_ns, int queued) {
    unsigned queued_frames = ready_ns && queued ? cadence->queued_frames + 1 : 0;
    // A short backlog still gives us consecutive producer timestamps. Keep the
    // cadence but skip midpoints while draining. Reset on sustained backlog.
    if (queued_frames >= 3) {
        *cadence = (framegen_cadence){.queued_frames = 3, .outcome = FG_QUEUED};
        return 0;
    }
    double step = framegen_step(cadence, ready_ns, refresh_ns);
    cadence->queued_frames = queued_frames;
    return queued ? 0 : step;
}

static int framegen_output_rate(int target, uint64_t refresh_ns) {
    if (!refresh_ns) return 0;
    int refresh_fps = (int)((1000000000ull + refresh_ns / 2) / refresh_ns);
    return target && target < refresh_fps ? target : refresh_fps;
}

// A pair uses one additional frame. When a game supplies more than half of
// the desired display fps on its own, generate only the share still needed.
static int framegen_pair_budget(framegen_cadence *cadence, int fps) {
    if (!fps) return 1;
    double extra = cadence->interval_ns * fps / 1e9 - 1;
    if (extra <= 0.02) { cadence->target_credit = 0; return -1; }
    // Bank at most one spare slot across timing jitter near the full-pair boundary.
    // A slightly long interval can then cover a slightly short one.
    if (extra >= 0.98) {
        cadence->target_credit = fmin(1.0, cadence->target_credit + fmax(0.0, extra - 1.0));
        return 1;
    }
    cadence->target_credit += extra;
    if (cadence->target_credit < 1.0) return 0;
    cadence->target_credit -= 1.0;
    return 1;
}

static uint64_t framegen_followup_deadline(uint64_t first_present_ns, double half_period) {
    if (!first_present_ns || !(half_period > 0 && half_period <= 0.05)) return 0;
    return first_present_ns + (uint64_t)(half_period * 1e9);
}

static framegen_cadence g_fg_cadence;
static uint64_t mono_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static int framegen_display_clock(void) { return V.has_dtiming && g_pace_anchor && g_refresh_ns; }
static void framegen_wait_followup(double half_period) {
    uint64_t deadline = framegen_followup_deadline(g_fg_cpu_present_ns, half_period);
    g_fg_cpu_present_ns = 0;
    // Drivers without usable GOOGLE display times still get two paced FIFO presents. Never sleep with the Vulkan queue locked.
    while (deadline > mono_ns() && dm_framegen_enabled() && !dm_game_held() && dm_menu_state() < 0) {
        struct timespec t = {(time_t)(deadline / 1000000000ull), (long)(deadline % 1000000000ull)};
        if (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, NULL) != EINTR) break;
    }
}
static void pace_reset(void) {
    g_cad = (pace_cad){0};
    g_pace_target = g_pace_ideal = g_pace_anchor = g_refresh_ns = 0;
    g_fg_cadence = (framegen_cadence){0};
    g_fg_cpu_present_ns = 0;
}
static uint64_t pace_snap(uint64_t t, uint64_t a, uint64_t r) {   // the first vsync at or after t on the grid of period r through the anchor a
    if (t <= a) return a - (a - t) / r * r;
    return a + (t - a + r - 1) / r * r;
}
// A frame's vsync for a present call at now (0: the frame is not shown, see drop). per: the game's period; r: the refresh; a: the anchor; gpu: what the frame needs
// before the latch besides a vsync; slips: frames shown late so far; pull: DM_VK_PACE_PULL. *resync: the cadence restarted later
static uint64_t pace_cadence(pace_cad *c, uint64_t now, uint64_t per, uint64_t r, uint64_t a, uint64_t gpu, uint64_t slips, int pull, int *resync) {
    // The cadence advances unsnapped (ideal) and only the frame's vsync is snapped: snapping each target and adding the period to it lost the fraction, so a period
    // that is not a whole number of vsyncs always rounded up (40 fps on a 60 Hz panel: 25 ms came out as 2 vsyncs every frame, 30 fps, on a Retroid Pocket 5)
    uint64_t t = 0, need = now + gpu + r, prev = c->target; int rs = 0, slipped = slips != c->slips;
    c->n++; c->slips = slips; if (!c->hold) c->hold = 60;
    if (prev) { c->ideal += per; t = pace_snap(c->ideal - r / 2, a, r); }
    if (t < need) { rs = prev != 0; t = pace_snap(now + gpu + r * 3 / 2, a, r); c->ideal = t; }
    *resync = rs;
    if (rs || slipped || !prev || per != c->per) {   // the window starts again
        if (c->last_step && c->n - c->last_step < 4 * c->hold && (rs || slipped)) {   // the last step was one too many
            c->hold = c->hold * 2 > 3600 ? 3600 : c->hold * 2;
            if (slipped && !rs) { c->ideal += c->step; t = pace_snap(c->ideal - r / 2, a, r); }
            c->last_step = 0;
        } else if (rs) c->hold = c->hold / 2 < 60 ? 60 : c->hold / 2;   // a resync of the game's own: the window shortens again only slowly (a game whose frames jitter keeps a longer one)
        c->win_min = UINT64_MAX; c->win_n = 0; c->pend = 0; c->per = per;
    } else if (pull) {
        uint64_t slack = t - need; if (slack < c->win_min) c->win_min = slack;
        if (++c->win_n >= c->hold) {   // as many vsyncs as leave the window's least slack at half a vsync, what a resync leaves
            if (c->win_min >= r * 3 / 2) { c->pend = 4; c->pend_min = c->win_min; c->pull_k = (uint32_t)((c->win_min - r / 2) / r); }
            c->win_min = UINT64_MAX; c->win_n = 0;
        }
        if (c->pend) {   // a vsync earlier at each frame that keeps a vsync of its own after the last one's, else (every frame a vsync) a frame left out
            if (t >= prev + 2 * r) { c->ideal -= r; t -= r; c->last_step = c->n; c->step = r; c->pulls++; c->pend = --c->pull_k ? 4 : 0; }
            else if (!--c->pend && c->pend_min >= per + r / 2) { c->drop = 1; c->last_step = c->n; c->step = per; c->drops++; c->pull_k = 0; }
        }
    } else { c->win_min = UINT64_MAX; c->win_n = 0; c->pend = 0; }
    c->target = t;
    return t;
}
// Preview the same refresh the frame-generation pacer will request, without advancing it.
static uint64_t pace_fg_slot(uint64_t now, uint64_t period, uint64_t lead, int after_midpoint, uint64_t *ideal, int *resync) {
    uint64_t r = g_refresh_ns, max_lead = (g_nsimg + 1) * r;
    // Advance the unsnapped ideal so fractional refresh periods retain their phase.
    *ideal = g_pace_ideal + period;
    uint64_t t = g_pace_target ? pace_snap(*ideal - r / 2, g_pace_anchor, r) : 0;
    *resync = t < now + lead || (!after_midpoint && t > now + max_lead + r * 3 / 2);
    if (*resync) t = *ideal = pace_snap(now + lead + r / 2, g_pace_anchor, r);
    return t;
}

static uint64_t pace_fg_lead(void) {
    double vk_gpu_ms_recent(void);
    // Include the blit and compositor latch, bounded by the FIFO image count for outlying GPU samples.
    return (uint64_t)fmin((g_nsimg + 1) * g_refresh_ns, (fmax(vk_gpu_ms_recent(), 4) + 3) * 1e6 + g_refresh_ns);
}

// A short producer interval can still leave an unoccupied refresh before the original's normal slot.
// Check after acquiring the image and preparing LSFG: either operation may have consumed that time.
static uint64_t pace_early_midpoint(uint64_t now) {
    uint64_t r = g_refresh_ns;
    if (!framegen_display_clock() || !g_pace_target || g_pace_anchor > now || now - g_pace_anchor > 100000000) return 0;
    uint64_t ideal, lead = pace_fg_lead();
    if (lead > 2 * r) return 0;  // GPU work already exceeds the normal pair lead
    int resync;
    uint64_t original = pace_fg_slot(now, r, lead, 0, &ideal, &resync);
    uint64_t midpoint = original - r;
    if (midpoint < now + lead || midpoint <= g_pace_target + r / 2) return 0;
    return midpoint;
}

static uint64_t pace_desired(double period, int generated, int after_midpoint, uint64_t early_slot) {
    if (!V.has_dtiming || !g_swap) return 0;
    if (g_pace_n % 30 == 0) { const char *e = getenv("DM_VK_PACE"); g_pace_on = !(e && !atoi(e)); }
    if (!g_refresh_ns || g_pace_n % 120 == 0) {
        VkRefreshCycleDurationGOOGLE rc; uint64_t was = g_refresh_ns;
        if (vkGetRefreshCycleDurationGOOGLE(V.dev, g_swap, &rc) == VK_SUCCESS && rc.refreshDuration > 1000000) g_refresh_ns = rc.refreshDuration;
        // A new period restarts the cadence (a resync: one frame a vsync late). The Legion Y700 (2025) reports its 120 Hz period a few ns differently at each read, so
        // the cadence restarted every 120 presents: one frame shown for three vsyncs every 2 s in every game (Fire Emblem: Three Houses' idle title, 2.4 ms of GPU, dropped
        // 2-4 frames of 300). Under 2% the period is taken without a restart; a real mode change (60 / 90 / 120 / 144 Hz, 20% apart or more) still restarts it.
        // 2%, not 1%: the AYN Thor's 120 Hz panel reads 8.333 ms and ~8.44 ms at alternate reads (1.25% apart; it shows 60 fps frames for 16.9 ms, so ~8.44 is real),
        // and at 1% Z-A restarted 39 times in 6,300 frames; the anchor is the last actual present time, so taking either period is off ~0.1 ms a vsync at most
        uint64_t dif = g_refresh_ns > was ? g_refresh_ns - was : was - g_refresh_ns;
        if (g_refresh_ns && g_refresh_ns != was && (!was || dif * 50 >= was)) { VKLOG("[perf] display timing: refresh %.3f ms", g_refresh_ns / 1e6); g_pace_target = g_cad.target = 0; }
    }
    // DM_VK_PACE_LOG=1 (live): per 600 frames, the measured lead (each frame's earliest possible present time after its present call) and the driver's present margin,
    // and each resync with the predicted shortfall
    static uint64_t call_ns[64]; static uint32_t call_id[64]; static double lead_min = 1e9, lead_max, marg_min = 1e9, lead_sum; static int lead_n;
    int plog = 0; { const char *e = getenv("DM_VK_PACE_LOG"); plog = e && atoi(e); }
    VkPastPresentationTimingGOOGLE pt[16]; uint32_t np = 16;
    if (vkGetPastPresentationTimingGOOGLE(V.dev, g_swap, &np, pt) >= 0)
        for (uint32_t i = 0; i < np; i++) {
            if (plog && call_id[pt[i].presentID % 64] == pt[i].presentID && pt[i].earliestPresentTime) {
                double l = ((double)pt[i].earliestPresentTime - (double)call_ns[pt[i].presentID % 64]) / 1e6, m = pt[i].presentMargin / 1e6;
                if (l < lead_min) lead_min = l; if (l > lead_max) lead_max = l; if (m < marg_min) marg_min = m; lead_sum += l; lead_n++;
            }
            present_time_record(pt[i].presentID, pt[i].actualPresentTime);
            if (pt[i].actualPresentTime > g_pace_anchor) g_pace_anchor = pt[i].actualPresentTime;
            if (pt[i].desiredPresentTime && pt[i].actualPresentTime > pt[i].desiredPresentTime + g_refresh_ns) g_pace_slip++;   // went out a vsync or more after its own
        }
    g_pace_n++;
    if (plog && g_pace_n % 600 == 0 && lead_n) {
        VKLOG("[perf] pace log: lead from the present call to the earliest present min %.2f / mean %.2f / max %.2f ms, present margin min %.2f ms (%d frames); refresh %.3f ms",
              lead_min, lead_sum / lead_n, lead_max, marg_min, lead_n, g_refresh_ns / 1e6);
        lead_min = marg_min = 1e9; lead_max = lead_sum = 0; lead_n = 0;
    }
    call_ns[g_pace_id % 64] = mono_ns(); call_id[g_pace_id % 64] = g_pace_id;   // this frame's present ID (the caller takes it first)
    if (g_pace_n % 600 == 0) VKLOG("[perf] display timing: %llu frames, %llu resyncs, %llu shown a vsync or more after their time, %llu pulled a vsync earlier, %llu left out (cumulative)%s",
                                   (unsigned long long)g_pace_n, (unsigned long long)g_pace_resync, (unsigned long long)g_pace_slip, (unsigned long long)g_cad.pulls,
                                   (unsigned long long)g_cad.drops, g_pace_on ? "" : "; off (DM_VK_PACE=0)");
    if (!g_pace_on || !g_refresh_ns || !g_pace_anchor || period <= 0) { g_pace_target = g_cad.target = 0; g_cad.drop = 0; return 0; }
    if (generated || after_midpoint || dm_framegen_enabled()) {
        g_cad.target = 0; g_cad.drop = 0;
        // An admitted early pair takes the unused refresh; its real frame advances by one refresh as usual.
        // If the swapchain clock changed while recording, use the current clock for both frames.
        uint64_t now = mono_ns();
        if (early_slot > now && g_pace_target && fabs(period * 1e9 - g_refresh_ns) < g_refresh_ns * 0.02) {
            uint64_t slot = pace_snap(early_slot - g_refresh_ns / 2, g_pace_anchor, g_refresh_ns);
            if (slot > now && slot > g_pace_target + g_refresh_ns / 2) {
                g_pace_ideal = g_pace_target = slot;
                return slot - g_refresh_ns / 2;
            }
        }
        uint64_t lead = after_midpoint ? 0 : pace_fg_lead();
        if (generated && lead > 2 * g_refresh_ns) lead = 2 * g_refresh_ns;
        int resync;
        uint64_t ideal, t = pace_fg_slot(now, (uint64_t)(period * 1e9), lead, after_midpoint, &ideal, &resync);
        if (resync && g_pace_target) {
            g_pace_resync++;
            if (plog) VKLOG("[perf] pace log: resync, new target %.2f ms from present call", (double)(t - now) / 1e6);
        }
        g_pace_ideal = ideal;
        g_pace_target = t;
        return t - g_refresh_ns / 2;
    }
    g_pace_target = 0;
    // The earliest vsync this frame can make: its GPU work (submitted just before), the blit, then the latch a vsync before it is shown. When the cadence's next vsync is
    // earlier, the cadence restarts half a vsync further out than that, so the next frames have room for the jitter: restarting at the earliest itself made 31 long frames
    // in 4,200 (5 shown late), and going on until the target was under a vsync away made 54 in 3,600 go out late
    double vk_gpu_ms_recent(void); double g = vk_gpu_ms_recent(); uint64_t gpu = (uint64_t)((g > 4 ? g : 4) * 1e6) + 3000000;
    // Limit outlying GPU timestamps to the images the FIFO can actually hold.
    if (gpu > g_nsimg * g_refresh_ns) gpu = g_nsimg * g_refresh_ns;
    static int pull = 1; if (g_pace_n % 30 == 1) { const char *e = getenv("DM_VK_PACE_PULL"); pull = !(e && !atoi(e)); }
    uint64_t now = mono_ns(), r = g_refresh_ns, per = (uint64_t)(period * 1e9), was = g_cad.target ? pace_snap(g_cad.ideal + per - r / 2, g_pace_anchor, r) : 0; int rs;
    if (was > now + (g_nsimg + 1) * r + r * 3 / 2) g_cad.target = 0;   // an old outlier must not keep ordinary frames seconds ahead either
    uint64_t t = pace_cadence(&g_cad, now, per, r, g_pace_anchor, gpu, g_pace_slip, pull, &rs);
    if (rs) { g_pace_resync++; if (plog) VKLOG("[perf] pace log: resync, predicted %.2f ms short (GPU estimate %.2f ms)", ((double)(now + gpu + r) - (double)was) / 1e6, gpu / 1e6); }
    if (plog && g_cad.last_step == g_cad.n) VKLOG("[perf] pace log: %s (slack %.2f ms or more in each of the last %llu frames)", g_cad.drop ? "the next frame left out" : "a vsync earlier",
                                                  g_cad.pend_min / 1e6, (unsigned long long)g_cad.hold);
    return t - r / 2;
}
// pace_cadence asked to leave one frame out (60 fps on a 60 Hz panel): present_window takes it before acquiring an image
static int pace_drop_take(void) { if (!g_cad.drop) return 0; g_cad.drop = 0; return 1; }
// ---- super resolution (the pause menu's Super resolution, settings.txt sr): the game's picture goes into the window's larger picture rectangle through
// SGSR 1.0's edge-direction filter (dm/android/shaders/sr.frag: one pass, its 12 taps as four textureGather reads, upscale and sharpening together)
// instead of the hardware blit, which only bilinearly enlarges. It is one draw in the present's own submission, into the swapchain image (or the
// pre-rotated copy) and with no intermediate image: nothing of the game's picture is written to memory and read back. The overlay draws in the same
// rendering scope after it. The output goes through the tap filter in linear light for an sRGB window texture. At Sharpness 0 the final sharpening
// step stays inside the texels' own range (minY..maxY), so a bright edge has no halo in either encoding; higher Sharpness raises its multiplier
// (2.0 to 8.0) and lets it pass that range by up to 35 percent ----
static struct { VkDescriptorSetLayout dsl; VkPipelineLayout layout; VkDescriptorPool pool; VkDescriptorSet set[8]; VkSampler samp; VkPipeline pipe; VkFormat pfmt; } g_sr;
static int g_sr_dead;   // a device that refused the objects once is not asked again: the blit presents every frame
typedef struct { float vp[4], dst[4], uv[4], flip, sharp; } sr_push;   // sr.vert, sr.frag: the image's texel size and size, the picture rectangle in clip space, its rectangle in the image (fractions), the image's row order
static int sr_on(void) {
    static int env = -2;
    if (env == -2) { const char *e = getenv("DM_VK_SR"); env = e ? atoi(e) != 0 : -1; }   // DM_VK_SR=0/1: over the menu, for a device loop (read once)
    return env < 0 ? dm_overlay_sr() : env;
}
static int sr_sharp(void) {   // the pause menu's Sharpness, percent (settings.txt sharpness=); DM_VK_SR_SHARP overrides it for a run
    const char *e = getenv("DM_VK_SR_SHARP");
    int v = e ? atoi(e) : dm_overlay_sharp();
    return v < 0 ? 0 : v > 100 ? 100 : v;
}
static int sr_ready(uint32_t k, vkimg_t *im, VkImageView midpoint_view) {   // the pipeline and present slot k's descriptor set; 0: the blit draws this frame instead
    if (g_sr_dead) return 0;
    if (!g_sr.dsl) {
        VkDescriptorSetLayoutBinding b = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, NULL};
        VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, 1, &b};
        VkPushConstantRange pr = {VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(sr_push)};
        // LINEAR with CLAMP_TO_EDGE: the base sample sits on the four texels its coordinate snaps to (a light prefilter, and never a mid-texel
        // sample), and the edge taps repeat the picture's last row or column at its border
        VkSamplerCreateInfo si = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, NULL, 0, VK_FILTER_LINEAR, VK_FILTER_LINEAR, VK_SAMPLER_MIPMAP_MODE_NEAREST,
            VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE};
        VkDescriptorPoolSize ps = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8};
        VkDescriptorPoolCreateInfo pi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, 8, 1, &ps};
        VkResult r = vkCreateDescriptorSetLayout(V.dev, &li, NULL, &g_sr.dsl);
        if (!r) { VkPipelineLayoutCreateInfo pl = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, 1, &g_sr.dsl, 1, &pr}; r = vkCreatePipelineLayout(V.dev, &pl, NULL, &g_sr.layout); }
        if (!r) r = vkCreateSampler(V.dev, &si, NULL, &g_sr.samp);
        if (!r) r = vkCreateDescriptorPool(V.dev, &pi, NULL, &g_sr.pool);
        if (!r) { VkDescriptorSetLayout l[8] = {g_sr.dsl, g_sr.dsl, g_sr.dsl, g_sr.dsl, g_sr.dsl, g_sr.dsl, g_sr.dsl, g_sr.dsl};
                  VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, g_sr.pool, 8, l}; r = vkAllocateDescriptorSets(V.dev, &ai, g_sr.set); }
        if (r) { g_sr_dead = 1; VKRED_ONCE(113, "super resolution: descriptor set, layout, sampler or pool: %d; the blit scales the picture", r); return 0; }
    }
    if (g_sr.pfmt != g_sfmt) {   // the pipeline renders into the swapchain's (or the rotated copy's) format
        if (g_sr.pipe) { vkDestroyPipeline(V.dev, g_sr.pipe, NULL); g_sr.pipe = VK_NULL_HANDLE; }
        VkShaderModule vm = VK_NULL_HANDLE, fm = VK_NULL_HANDLE;
        VkShaderModuleCreateInfo vc = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof sr_vert_spv, sr_vert_spv};
        VkShaderModuleCreateInfo fc = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, sizeof sr_frag_spv, sr_frag_spv};
        VkResult r = vkCreateShaderModule(V.dev, &vc, NULL, &vm); if (!r) r = vkCreateShaderModule(V.dev, &fc, NULL, &fm);
        VkPipelineShaderStageCreateInfo ss[2] = {{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_VERTEX_BIT, vm, "main", NULL},
                                                {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, NULL, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fm, "main", NULL}};
        VkPipelineVertexInputStateCreateInfo vi = {VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        VkPipelineInputAssemblyStateCreateInfo ia = {VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, NULL, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, 0};
        VkPipelineViewportStateCreateInfo vs = {VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, NULL, 0, 1, NULL, 1, NULL};
        VkPipelineRasterizationStateCreateInfo rs = {VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, NULL, 0, 0, 0, VK_POLYGON_MODE_FILL, VK_CULL_MODE_NONE, VK_FRONT_FACE_COUNTER_CLOCKWISE, 0, 0, 0, 0, 1};
        VkPipelineMultisampleStateCreateInfo ms = {VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, NULL, 0, VK_SAMPLE_COUNT_1_BIT};
        VkPipelineColorBlendAttachmentState ba = {0, 0, 0, 0, 0, 0, 0, 0xf};   // opaque: the cleared borders stay, the picture replaces its rectangle
        VkPipelineColorBlendStateCreateInfo cbs = {VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, NULL, 0, 0, 0, 1, &ba};
        VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR}; VkPipelineDynamicStateCreateInfo dy = {VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, NULL, 0, 2, dyn};
        VkPipelineRenderingCreateInfo rci = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, NULL, 0, 1, &g_sfmt};
        VkGraphicsPipelineCreateInfo ci = {VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &rci, 0, 2, ss, &vi, &ia, NULL, &vs, &rs, &ms, NULL, &cbs, &dy, g_sr.layout, VK_NULL_HANDLE};
        if (!r) r = vkCreateGraphicsPipelines(V.dev, V.pcache, 1, &ci, NULL, &g_sr.pipe);
        vk_pipeline_cache_changed();
        if (vm) vkDestroyShaderModule(V.dev, vm, NULL); if (fm) vkDestroyShaderModule(V.dev, fm, NULL);
        if (r) { g_sr_dead = 1; g_sr.pipe = VK_NULL_HANDLE; VKRED_ONCE(114, "super resolution: pipeline for format %d: %d; the blit scales the picture", g_sfmt, r); return 0; }
        g_sr.pfmt = g_sfmt;
    }
    // the view lives with the image (img_drop frees it), so a recycled window texture's handle can never be sampled through an older image's view
    if (!im->full) {
        VkImageViewCreateInfo vi = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, NULL, 0, im->img, VK_IMAGE_VIEW_TYPE_2D, im->fmt, {0}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, im->levels, 0, 1}};
        if (vkCreateImageView(V.dev, &vi, NULL, &im->full)) { im->full = VK_NULL_HANDLE; VKRED_ONCE(115, "super resolution: a view of the %ux%u picture: the blit scales it", im->w, im->h); return 0; }
    }
    VkDescriptorImageInfo ii = {g_sr.samp, midpoint_view ? midpoint_view : im->full, VK_IMAGE_LAYOUT_GENERAL};   // version 1 keeps every image in GENERAL
    VkWriteDescriptorSet wr = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, NULL, g_sr.set[k], 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii};
    vkUpdateDescriptorSets(V.dev, 1, &wr, 0, NULL);   // this slot's fence was just waited, so its previous descriptor is no longer in use
    return 1;
}
// DM_PRESENT_ASPECT (porter --aspect W:H): the picture's aspect when a mod makes the game draw a wider scene into its 16:9 frame (an ultrawide mod squeezes 21:9 into
// it, as the Switch's display would show it); 0: the frame's own. Read once (start-up)
static double present_aspect(void) {
    static double ar = -1;
    if (ar < 0) {
        const char *e = getenv("DM_PRESENT_ASPECT"); double w, h; char tail; ar = 0;
        if (e && *e && sscanf(e, "%lf:%lf%c", &w, &h, &tail) == 2 && w > 0 && h > 0 && w / h >= 0.125 && w / h <= 8) { ar = w / h; VKLOG("the picture's aspect: %s (DM_PRESENT_ASPECT)", e); }
        else if (e && *e) VKLOG("[RED] DM_PRESENT_ASPECT=%s is not W:H: the frame's own aspect", e);
    }
    return ar;
}
// DM_LAT_PROBE=1 (live, read every 30 presents; issue #147): input to photon, measured on the frames themselves. While it is on, the present's command buffer
// also copies each game frame scaled down to LP_W x LP_H into a host buffer of its slot, read back once the slot's fence has signalled. A controller press
// (front_android.c dm_lat_probe_input: a key down, or a stick or hat leaving its centre) starts a probe: the frame last presented before it is the base, and
// once 30 frames after it are read back, one line "[perf] input to screen" gives each frame's present call and on-screen time after the event's own time
// stamp (CLOCK_MONOTONIC, as the display times), and how many of its pixels changed against the frame before. The first frame after the base whose count is 16 or
// more and half again the most of the frames up to the base is the answer (an idle animation changed ~450 of Blasphemous 2's character box a frame, a step ~1,000). DM_LAT_PROBE=2 also writes the small frames as latprobe_<probe>_<frame>.ppm;
// DM_LAT_PROBE_BOX=x,y,w,h (live) copies only that part of the frame (the character, so its animation is not lost at 192x108)
enum { LP_W = 192, LP_H = 108, LP_RING = 64, LP_AFTER = 30 };
static struct { _Atomic int on; int init, bad; VkImage img; VkDeviceMemory imem, bmem; VkBuffer buf; uint8_t *map; uint64_t slot[8]; uint8_t *ring; uint64_t ring_t[LP_RING];
                _Atomic uint64_t ev_ns; uint64_t ev_base, ev_n; int ev_on; } g_lp;
void dm_lat_probe_input(int64_t event_ns) {   // the input thread
    uint64_t z = 0; if (g_lp.on && event_ns > 0) atomic_compare_exchange_strong(&g_lp.ev_ns, &z, (uint64_t)event_ns);   // (one probe at a time)
}
static void lp_env(uint64_t n) { if (n % 30 == 1) { const char *e = getenv("DM_LAT_PROBE"); atomic_store(&g_lp.on, e ? atoi(e) : 0); } }   // live
static int lp_ready(void) {
    if (g_lp.init) return !g_lp.bad;
    g_lp.init = 1; g_lp.bad = 1;
    VkImageCreateInfo ic = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, {LP_W, LP_H, 1}, 1, 1, VK_SAMPLE_COUNT_1_BIT,
                            VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED};
    if (vkCreateImage(V.dev, &ic, NULL, &g_lp.img)) return 0;
    VkMemoryRequirements rq; vkGetImageMemoryRequirements(V.dev, g_lp.img, &rq);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, rq.size, vk_mem_type(rq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0)};
    if (vkAllocateMemory(V.dev, &ai, NULL, &g_lp.imem) || vkBindImageMemory(V.dev, g_lp.img, g_lp.imem, 0)) return 0;
    VkBufferCreateInfo bc = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, (VkDeviceSize)LP_W * LP_H * 4 * 8, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL};
    if (vkCreateBuffer(V.dev, &bc, NULL, &g_lp.buf)) return 0;
    VkMemoryRequirements bq; vkGetBufferMemoryRequirements(V.dev, g_lp.buf, &bq);
    VkMemoryAllocateInfo bi = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, bq.size, vk_mem_type(bq.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0)};
    if (vkAllocateMemory(V.dev, &bi, NULL, &g_lp.bmem) || vkBindBufferMemory(V.dev, g_lp.buf, g_lp.bmem, 0) || vkMapMemory(V.dev, g_lp.bmem, 0, VK_WHOLE_SIZE, 0, (void **)&g_lp.map)) return 0;
    if (!(g_lp.ring = malloc((size_t)LP_W * LP_H * 4 * LP_RING))) return 0;
    g_lp.bad = 0; VKLOG("latency probe: on (%dx%d copies of each frame; a controller press starts a probe)", LP_W, LP_H);
    return 1;
}
static void lp_copy(VkCommandBuffer cb, uint32_t k, vkimg_t *im, int cx, int cy, int cw, int ch, uint64_t ticket) {   // after the frame's blit, in its command buffer
    g_lp.slot[k] = 0;
    if (!g_lp.on || !ticket || !lp_ready()) return;
    { static char was[64]; static int bx[4]; const char *e = getenv("DM_LAT_PROBE_BOX");   // x,y,w,h of the frame: only that part (a character, a cursor) is copied
      if (!e) bx[2] = 0; else if (strncmp(e, was, sizeof was - 1)) { snprintf(was, sizeof was, "%s", e); if (sscanf(e, "%d,%d,%d,%d", &bx[0], &bx[1], &bx[2], &bx[3]) != 4) bx[2] = 0; }
      if (bx[2] > 0 && bx[3] > 0 && bx[0] >= 0 && bx[1] >= 0 && bx[0] + bx[2] <= cw && bx[1] + bx[3] <= ch) { cx += bx[0]; cy += bx[1]; cw = bx[2]; ch = bx[3]; } }
    barrier(cb, g_lp.img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageBlit b = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{cx, cy, 0}, {cx + cw, cy + ch, 1}}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{0, 0, 0}, {LP_W, LP_H, 1}}};
    if (vk_window_bottom_up()) { b.srcOffsets[0].y = cy + ch; b.srcOffsets[1].y = cy; }
    vkCmdBlitImage(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, g_lp.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, VK_FILTER_LINEAR);
    barrier(cb, g_lp.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkBufferImageCopy c = {(VkDeviceSize)LP_W * LP_H * 4 * k, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {LP_W, LP_H, 1}};
    vkCmdCopyImageToBuffer(cb, g_lp.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, g_lp.buf, 1, &c);
    VkBufferMemoryBarrier hb = {VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, g_lp.buf, c.bufferOffset, (VkDeviceSize)LP_W * LP_H * 4};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, NULL, 1, &hb, 0, NULL);
    g_lp.slot[k] = ticket;
}
static int lp_change(const uint8_t *a, const uint8_t *b) {   // pixels whose R + G + B moved by 60 or more: an idle animation moves fewer than a response does
    int n = 0;
    for (int i = 0; i < LP_W * LP_H; i++, a += 4, b += 4) n += abs(a[0] - b[0]) + abs(a[1] - b[1]) + abs(a[2] - b[2]) >= 60;
    return n;
}
typedef struct { int n, rel[LP_AFTER + 5]; uint64_t probe; uint8_t px[]; } lp_dl;
static void *lp_dump(void *arg) {
    lp_dl *d = arg; const char *dir = getenv("DM_ROOT"); uint8_t *row = malloc((size_t)LP_W * LP_H * 3);
    for (int j = 0; row && j < d->n; j++) {
        char path[1024]; snprintf(path, sizeof path, "%s/latprobe_%03llu_%+03d.ppm", dir ? dir : ".", (unsigned long long)d->probe, d->rel[j]);
        const uint8_t *px = d->px + (size_t)j * LP_W * LP_H * 4; for (int i = 0; i < LP_W * LP_H; i++) memcpy(row + 3 * i, px + 4 * i, 3);
        FILE *f = fopen(path, "wb"); if (f) { fprintf(f, "P6\n%d %d\n255\n", LP_W, LP_H); fwrite(row, 1, (size_t)LP_W * LP_H * 3, f); fclose(f); }
    }
    free(row); free(d); return NULL;
}
static void lp_take(uint32_t k) {   // the slot's fence has signalled: its copy is in the buffer
    uint64_t t = g_lp.slot[k]; g_lp.slot[k] = 0;
    if (!t || !g_lp.map) return;
    memcpy(g_lp.ring + (size_t)(t % LP_RING) * LP_W * LP_H * 4, g_lp.map + (size_t)LP_W * LP_H * 4 * k, (size_t)LP_W * LP_H * 4); g_lp.ring_t[t % LP_RING] = t;
    uint64_t ev = atomic_load(&g_lp.ev_ns);
    if (ev && !g_lp.ev_on) { g_lp.ev_on = 1; g_lp.ev_base = 0; }
    if (!g_lp.ev_on) return;
    if (!g_lp.ev_base) {   // the base: the last frame whose present call came before the event (it was made before it)
        pthread_mutex_lock(&g_pres_mu);
        uint64_t top = g_presents;   // (frames after t are presented but not read back yet)
        for (uint64_t u = top; u + PRES_TIMES > top && u > 0; u--) { typeof(g_lat[0]) *l = &g_lat[u % PRES_TIMES]; if (l->ticket == u && l->call && l->call <= ev) { g_lp.ev_base = u; break; } }
        pthread_mutex_unlock(&g_pres_mu);
        if (!g_lp.ev_base) { atomic_store(&g_lp.ev_ns, 0); g_lp.ev_on = 0; return; }
    }
    if (t < g_lp.ev_base + LP_AFTER) return;
    uint64_t b0 = g_lp.ev_base; g_lp.ev_n++;
    lp_dl *dl = g_lp.on >= 2 ? malloc(sizeof *dl + (size_t)(LP_AFTER + 5) * LP_W * LP_H * 4) : NULL; if (dl) { dl->n = 0; dl->probe = g_lp.ev_n; }
    char line[4096]; size_t o = 0; int before = 0, first = -1; double first_ms = 0;
    o += (size_t)snprintf(line + o, sizeof line - o, "[perf] input to screen, probe %llu (frame: call / on screen ms after the event, pixels changed):", (unsigned long long)g_lp.ev_n);
    for (uint64_t u = b0 - 4; u <= b0 + LP_AFTER && u <= t; u++) {
        if (g_lp.ring_t[u % LP_RING] != u || g_lp.ring_t[(u - 1) % LP_RING] != u - 1) continue;
        const uint8_t *cur = g_lp.ring + (size_t)(u % LP_RING) * LP_W * LP_H * 4, *prv = g_lp.ring + (size_t)((u - 1) % LP_RING) * LP_W * LP_H * 4;
        int ch = lp_change(cur, prv);
        pthread_mutex_lock(&g_pres_mu); typeof(g_lat[0]) *l = &g_lat[u % PRES_TIMES]; uint64_t call = l->ticket == u ? l->call : 0; pthread_mutex_unlock(&g_pres_mu);
        double shown = present_time_get(u) * 1e9;
        double cm = call ? ((double)call - (double)ev) / 1e6 : 0, sm = shown > 0 ? (shown - (double)ev) / 1e6 : 0;
        if (u <= b0) { if (ch > before) before = ch; }
        else if (first < 0 && ch >= 16 && 2 * ch > 3 * before) { first = (int)(u - b0); first_ms = sm; }
        if (o < sizeof line - 64) o += (size_t)snprintf(line + o, sizeof line - o, " %+d: %.1f / %.1f, %d;", (int)((int64_t)u - (int64_t)b0), cm, sm, ch);
        if (dl && dl->n < LP_AFTER + 5) { dl->rel[dl->n] = (int)((int64_t)u - (int64_t)b0); memcpy(dl->px + (size_t)dl->n * LP_W * LP_H * 4, cur, (size_t)LP_W * LP_H * 4); dl->n++; }
    }
    if (dl) { pthread_t th; if (pthread_create(&th, NULL, lp_dump, dl)) free(dl); else pthread_detach(th); }   // (the files on a thread of its own: a stall of the present thread is a late frame)
    VKLOG("%s", line);
    if (first > 0) VKLOG("[perf] input to screen, probe %llu: the first changed frame is +%d, on screen %.1f ms after the event (pixels changed a frame before it at most %d)", (unsigned long long)g_lp.ev_n, first, first_ms, before);
    else VKLOG("[perf] input to screen, probe %llu: no frame stood out of the change before the event (%d pixels a frame)", (unsigned long long)g_lp.ev_n, before);
    g_lp.ev_on = 0; g_lp.ev_base = 0; atomic_store(&g_lp.ev_ns, 0);
}
// The caller submits the real frame separately after a successful midpoint.
// A redraw never feeds frame history.
enum { PRESENT_REAL, PRESENT_CAPTURE, PRESENT_AFTER_MIDPOINT, PRESENT_HISTORY, PRESENT_EARLY, PRESENT_QUEUED_HISTORY };
enum present_result { PRESENT_FAILED, PRESENT_SUBMITTED, PRESENT_GENERATED, PRESENT_NO_HISTORY, PRESENT_SETUP_FAILED };
static enum present_result present_window(vkimg_t *im, const int crop[4], double period, uint64_t ticket, int mode) {
    if (mode == PRESENT_AFTER_MIDPOINT && !framegen_display_clock()) framegen_wait_followup(period);
    if (period >= 0 && pace_drop_take() && mode == PRESENT_REAL && !dm_framegen_enabled()) return PRESENT_SUBMITTED;
    uint32_t k = g_pi++ % 8;
    if (mode != PRESENT_AFTER_MIDPOINT) lat_mark(ticket, 1);
    // A redraw is not worth a freeze: this device's kgsl or compositor can hold a fence or a buffer for half a second, and waiting it out stalls the whole menu. Wait
    // 30 ms at most and give the frame up; the next redraw, 33 ms on, tries again with the newest state. Game frames still wait without a bound
    uint64_t wt = period < 0 ? 30000000ull : UINT64_MAX;
    if (vkWaitForFences(V.dev, 1, &g_pfence[k], 1, wt) == VK_TIMEOUT) return PRESENT_FAILED;
    lp_take(k);
    VkFormat want = im->fmt == VK_FORMAT_R8G8B8A8_SRGB || im->fmt == VK_FORMAT_B8G8R8A8_SRGB || im->fmt == VK_FORMAT_A8B8G8R8_SRGB_PACK32 ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM;
    if (want != g_want) { g_want = want; swap_destroy(); if (!swap_make()) return 0; }
    uint32_t idx; VkResult r = vkAcquireNextImageKHR(V.dev, g_swap, wt, g_acq[k], VK_NULL_HANDLE, &idx);
    if (r == VK_ERROR_OUT_OF_DATE_KHR) { swap_destroy(); if (!swap_make()) return 0; r = vkAcquireNextImageKHR(V.dev, g_swap, wt, g_acq[k], VK_NULL_HANDLE, &idx); }
    if (r == VK_TIMEOUT || r == VK_NOT_READY) return PRESENT_FAILED;
    if (r < 0) { vk_lsfg_forget(); VKRED_ONCE(90, "vkAcquireNextImageKHR: %d", r); return 0; }
    lat_mark(ticket, 2);
    int cx = crop ? crop[0] : 0, cy = crop ? crop[1] : 0, cw = crop && crop[2] ? crop[2] : (int)im->w, ch = crop && crop[3] ? crop[3] : (int)im->h;
    // the picture's area: the window, or the band above the gamepad's (ov_band: never on an external display, whose gamepad stays on the phone); Display places it there
    int ah = (int)g_sext.height; { float y0, bh; if (dm_overlay_visible() == 1 && ov_band((float)g_sext.width, (float)g_sext.height, &y0, &bh)) ah = (int)y0; }
    int pic[4], dr[4], sp[4]; ov_fit(dm_overlay_display(), present_aspect(), cw, ch, (int)g_sext.width, ah, pic, dr, sp);
    int dx = dr[0], dy = dr[1], dw = dr[2], dh = dr[3];
    // the part of the frame shown (all of it but with Fill): its rows from the top as shown, which a bottom-up window image (gfx_vk_exec.c) stores from its bottom
    cy = vk_window_bottom_up() ? cy + ch - sp[1] - sp[3] : cy + sp[1]; cx += sp[0]; cw = sp[2]; ch = sp[3];
    vk_pic_set((float)pic[0] / g_sext.width, (float)pic[1] / g_sext.height, (float)pic[2] / g_sext.width, (float)pic[3] / g_sext.height);
    VkOffset3D offsets[2] = {{cx, cy, 0}, {cx + cw, cy + ch, 1}};
    if (vk_window_bottom_up()) { offsets[0].y = cy + ch; offsets[1].y = cy; }   // the window image is stored bottom-up (gfx_vk_exec.c)
    int queued_history = mode == PRESENT_QUEUED_HISTORY;
    int wants_history = mode == PRESENT_CAPTURE || mode == PRESENT_HISTORY || mode == PRESENT_EARLY || queued_history;
    int capture = wants_history && vk_lsfg_prepare((VkExtent2D){(uint32_t)cw, (uint32_t)ch}, offsets, !queued_history);
    if (queued_history && !capture) vk_lsfg_forget();
    int has_history = capture && vk_lsfg_has_history();
    uint64_t early_slot = mode == PRESENT_EARLY && has_history ? pace_early_midpoint(mono_ns()) : 0;
    int generated = (mode == PRESENT_CAPTURE && has_history) || early_slot;
    vkResetFences(V.dev, 1, &g_pfence[k]);
    int turned = g_pre != VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;   // composed into g_rot.img, then copied turned into the swapchain image
    VkImage tgt = turned ? g_rot.img : g_simg[idx]; VkImageView tview = turned ? g_rot.view : g_sview[idx];
    VkCommandBuffer cb = g_pcb[k];
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT}; vkBeginCommandBuffer(cb, &bi);
    vk_img_barrier_all(cb);   // after everything submitted before on this queue
    if (im->layout == VK_IMAGE_LAYOUT_UNDEFINED) { barrier(cb, im->img, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL); im->layout = VK_IMAGE_LAYOUT_GENERAL; }   // an imported frame buffer, first shown (gl_android.c)
    VkImage source = im->img;
    VkImageView midpoint_view = VK_NULL_HANDLE;
    if (capture) {
        VkImage midpoint = vk_lsfg_record(cb, source, generated, &midpoint_view);
        if (generated) {
            source = midpoint;
            offsets[0] = (VkOffset3D){0, 0, 0};
            offsets[1] = (VkOffset3D){cw, ch, 1};
            if (!early_slot) period *= 0.5;
            ticket = 0;   // only the original frame feeds the game's pacing statistics
        }
    }
    int external = dm_external_active();
    int ovm = external ? 0 : dm_overlay_visible(), menu = external ? -1 : dm_menu_state(), fps = dm_overlay_fps();
    atomic_store_explicit(&g_fg_on, fps && (fpso_rows(dm_fps_opts()) & FPSO_GRAPH), memory_order_relaxed);
    // the panel's raster is uploaded before the target's rendering scope starts, so the overlay can draw inside it
    int ovon = (ovm || menu >= 0 || fps) && overlay_ready(cb, k, menu) && (V.has_dynrender || ov_fb(idx));
    // a picture that grows by at least a sixteenth goes through SGSR 1.0; one that shrinks or fits stays with the blit (the same cost, no filter)
    int sr = sr_on() && dw * 16 >= cw * 17 && V.has_dynrender && im->samples == 1 && im->layers == 1 && im->d == 1 && sr_ready(k, im, midpoint_view);
    static int sr_was = -1, sr_ws = -1, sr_lw, sr_lh, sr_ldw, sr_ldh;   // the log follows the switch, a new picture size and a new sharpness, not every frame
    int sh = sr ? sr_sharp() : 0;
    if (sr && (sr_was != 1 || sr_lw != cw || sr_lh != ch || sr_ldw != dw || sr_ldh != dh || sr_ws != sh))
        VKLOG("[perf] super resolution on: SGSR 1.0 (edge direction) %dx%d into %dx%d, sharpness %d%%", cw, ch, dw, dh, sh);
    else if (!sr && sr_was == 1) VKLOG("[perf] super resolution off: the blit scales the picture");
    sr_was = sr; sr_lw = cw; sr_lh = ch; sr_ldw = dw; sr_ldh = dh; sr_ws = sh;
    VkImageLayout lay;
    if (sr) {
        // One rendering scope for the upscale and the overlay: dynamic rendering needs no render pass, and the game's picture is read (12 taps) and
        // written once. The clear makes the letterbox black before the picture's rectangle is drawn over it
        VkClearValue black = {{{0, 0, 0, 1}}};
        VkRenderingAttachmentInfo ca = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, NULL, tview, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED,
                                        VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE, black};
        VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, NULL, 0, {{0, 0}, g_sext}, 1, 0, 1, &ca, NULL, NULL};
        barrier(cb, tgt, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        vkCmdBeginRendering(cb, &ri);
        VkViewport vp = {0, 0, (float)g_sext.width, (float)g_sext.height, 0, 1}; VkRect2D sc = {{0, 0}, g_sext};
        vkCmdSetViewport(cb, 0, 1, &vp); vkCmdSetScissor(cb, 0, 1, &sc);
        // LSFG has already cropped and oriented the midpoint during capture.
        float src_w = generated ? (float)cw : (float)im->w;
        float src_h = generated ? (float)ch : (float)im->h;
        int src_x = generated ? 0 : cx, src_y = generated ? 0 : cy;
        sr_push pc = {{1.0f / src_w, 1.0f / src_h, src_w, src_h},
                      {(float)dx * 2 / g_sext.width - 1, (float)dy * 2 / g_sext.height - 1, (float)(dx + dw) * 2 / g_sext.width - 1, (float)(dy + dh) * 2 / g_sext.height - 1},
                      {src_x / src_w, src_y / src_h, (src_x + cw) / src_w, (src_y + ch) / src_h},
                      offsets[0].y > offsets[1].y ? 1.0f : 0.0f, (float)sh / 100.0f};
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_sr.pipe);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_sr.layout, 0, 1, &g_sr.set[k], 0, NULL);
        vkCmdPushConstants(cb, g_sr.layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
        vkCmdDraw(cb, 6, 1, 0, 0);   // the picture's two triangles (sr.vert)
        if (ovon) {
            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_ov.pipe);
            vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_ov.layout, 0, 1, &g_ov.set, 0, NULL);
            ov_render(cb, ovm, menu, fps);
        }
        vkCmdEndRendering(cb);
        lay = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    } else {
        barrier(cb, tgt, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        VkClearColorValue black = {{0, 0, 0, 1}}; VkImageSubresourceRange rg = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(cb, tgt, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &rg);
        // TRANSFER_WRITE -> TRANSFER_WRITE: Vulkan does not order two transfer writes to the same image;
        // a driver free to reorder them (observed on Mali-G68) can run the clear after the blit and present black.
        { VkImageMemoryBarrier cb_waw = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, tgt, rg};
          vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &cb_waw); }
        VkImageBlit b = {{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {offsets[0], offsets[1]}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {{dx, dy, 0}, {dx + dw, dy + dh, 1}}};
        vkCmdBlitImage(cb, source, VK_IMAGE_LAYOUT_GENERAL, tgt, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, VK_FILTER_LINEAR);
        lay = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        if (ovon) {
            barrier(cb, tgt, lay, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL); lay = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            VkRenderingAttachmentInfo ca = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, NULL, tview, lay, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED, VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_STORE_OP_STORE};
            VkRenderingInfo ri = {VK_STRUCTURE_TYPE_RENDERING_INFO, NULL, 0, {{0, 0}, g_sext}, 1, 0, 1, &ca, NULL, NULL};
            VkFramebuffer ofb = V.has_dynrender ? VK_NULL_HANDLE : ov_fb(idx);
            if (V.has_dynrender) vkCmdBeginRendering(cb, &ri);
            else { VkRenderPassBeginInfo rbi = {VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, NULL, g_ov.rp, ofb, {{0, 0}, g_sext}, 0, NULL};
                   vkCmdBeginRenderPass(cb, &rbi, VK_SUBPASS_CONTENTS_INLINE); }
            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_ov.pipe);
            vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_ov.layout, 0, 1, &g_ov.set, 0, NULL);
            VkViewport vp = {0, 0, (float)g_sext.width, (float)g_sext.height, 0, 1}; VkRect2D sc = {{0, 0}, g_sext};
            vkCmdSetViewport(cb, 0, 1, &vp); vkCmdSetScissor(cb, 0, 1, &sc);
            ov_render(cb, ovm, menu, fps);
            if (V.has_dynrender) vkCmdEndRendering(cb); else vkCmdEndRenderPass(cb);
        }
    }
    if (turned) {
        barrier(cb, g_rot.img, lay, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        barrier(cb, g_simg[idx], VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        VkRenderingAttachmentInfo ra = {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, NULL, g_sview[idx], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED,
                                        VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_STORE};
        VkRenderingInfo rri = {VK_STRUCTURE_TYPE_RENDERING_INFO, NULL, 0, {{0, 0}, g_next}, 1, 0, 1, &ra, NULL, NULL};
        vkCmdBeginRendering(cb, &rri);
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_rot.pipe);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, g_rot.layout, 0, 1, &g_rot.set, 0, NULL);
        VkViewport vp = {0, 0, (float)g_next.width, (float)g_next.height, 0, 1}; VkRect2D sc = {{0, 0}, g_next};
        vkCmdSetViewport(cb, 0, 1, &vp); vkCmdSetScissor(cb, 0, 1, &sc);
        // Where each point (u, v) of the panel's image reads the window's picture: the turn the compositor would have made, a quarter turn clockwise for
        // ROTATE_90 (u, v) -> (v, 1 - u), anticlockwise for ROTATE_270 (u, v) -> (1 - v, u)
        static const float cw[6] = {0, 1, -1, 0, 0, 1}, ccw[6] = {0, -1, 1, 0, 1, 0};
        vkCmdPushConstants(cb, g_rot.layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof cw, g_pre == VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR ? cw : ccw);
        vkCmdDraw(cb, 3, 1, 0, 0);
        vkCmdEndRendering(cb);
        barrier(cb, g_simg[idx], VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    } else barrier(cb, g_simg[idx], lay, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    lp_copy(cb, k, im, cx, cy, cw, ch, period >= 0 ? ticket : 0);
    vkEndCommandBuffer(cb);
    // Wait at ALL_COMMANDS_BIT so the acquire semaphore gates the UNDEFINED -> dst layout transition
    // (barrier() uses ALL_COMMANDS_BIT) as well as transfer (blit path) and color-attachment output (SR / pre-rotation paths).
    VkPipelineStageFlags ws = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 1, &g_acq[k], &ws, 1, &cb, 1, &g_done_sem[idx]};
    extern pthread_mutex_t g_vk_queue_mu;
    pthread_mutex_lock(&g_vk_queue_mu);
    r = vkQueueSubmit(V.q, 1, &si, g_pfence[k]);
    if (r) { pthread_mutex_unlock(&g_vk_queue_mu); vk_lsfg_forget(); VKRED_ONCE(91, "present submit failed (%d)", r); return 0; }
    if (capture) vk_lsfg_submitted();
    VkPresentInfoKHR pi = {VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, NULL, 1, &g_done_sem[idx], 1, &g_swap, &idx, NULL};
    uint32_t pid = ++g_pace_id;
    VkPresentTimeGOOGLE ptm = {pid, period >= 0 ? pace_desired(period, generated, mode == PRESENT_AFTER_MIDPOINT, early_slot) : 0};
    VkPresentTimesInfoGOOGLE pti = {VK_STRUCTURE_TYPE_PRESENT_TIMES_INFO_GOOGLE, NULL, 1, &ptm};
    if (V.has_dtiming) pi.pNext = &pti;
    r = vkQueuePresentKHR(V.q, &pi);
    if (V.has_dtiming && r >= 0) present_time_map(ptm.presentID, ticket, generated);
    pthread_mutex_unlock(&g_vk_queue_mu);
    lat_mark(ticket, 3);
    if (r >= 0) {
        if (generated) ++g_generated_presented; else if (ticket) ++g_real_presented;
        if (generated && !framegen_display_clock()) g_fg_cpu_present_ns = mono_ns();
    }
    if (r < 0) {
        vk_lsfg_forget();
        if (generated) { g_pace_target = 0; g_pace_ideal = 0; }
    }
    if (r == VK_ERROR_OUT_OF_DATE_KHR) swap_destroy();
    else if (r == VK_SUBOPTIMAL_KHR && g_pre != VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) {   // the device turned over (ROTATE_90 <-> ROTATE_270): a swapchain for the new turn
        VkSurfaceCapabilitiesKHR c; vkGetPhysicalDeviceSurfaceCapabilitiesKHR(V.pd, g_surf, &c);
        if ((c.currentTransform & (VK_SURFACE_TRANSFORM_ROTATE_90_BIT_KHR | VK_SURFACE_TRANSFORM_ROTATE_270_BIT_KHR)) != (VkSurfaceTransformFlagsKHR)g_pre) swap_destroy();
    }
    if (r < 0) return PRESENT_FAILED;
    if (generated) return PRESENT_GENERATED;
    if (wants_history && !capture && !queued_history) return PRESENT_SETUP_FAILED;
    if (mode == PRESENT_CAPTURE) return PRESENT_NO_HISTORY;
    return PRESENT_SUBMITTED;
}
// headless frame shots
static int shot_wanted(uint64_t n) {
    static uint64_t until; const char *k = getenv("DM_VK_SHOTS");   // a DM_CTL "env DM_VK_SHOTS=N" line: each of the next N presents (a transition caught frame by frame)
    if (k && atoi(k) > 0) { until = n + (uint64_t)atoi(k); setenv("DM_VK_SHOTS", "0", 1); VKLOG("frame shots: presents %llu to %llu", (unsigned long long)n, (unsigned long long)until - 1); }
    if (n < until) return 1;
    static const char *e; static int init; if (!init) { init = 1; e = getenv("DM_VK_SHOT"); }
    if (!e) return 0;
    for (const char *p = e; *p;) { char *end; unsigned long long v = strtoull(p, &end, 10); if (end == p) break; if (v == n) return 1; p = *end == ',' ? end + 1 : end; }
    return 0;
}
// crop: only that part of the image (x, y, w, h), as it is shown; NULL for all of it (a GL game's 1920x1080 slot holds a 1280x720 frame in handheld mode)
static void shot(vkimg_t *im, const int crop[4], uint64_t n) {
    void mtl_sub_begin(void); uint64_t mtl_sub_commit(void); int mtl_wait(uint64_t, uint64_t);
    uint32_t x0 = 0, y0 = 0, w = im->w, h = im->h; VkBuffer sb; VkDeviceSize so;
    if (crop && crop[2] > 0 && crop[3] > 0 && crop[0] >= 0 && crop[1] >= 0 && crop[0] + crop[2] <= (int)im->w && crop[1] + crop[3] <= (int)im->h) {
        x0 = (uint32_t)crop[0]; y0 = (uint32_t)crop[1]; w = (uint32_t)crop[2]; h = (uint32_t)crop[3];
    }
    mtl_sub_begin();
    uint8_t *p = vk_scratch((VkDeviceSize)w * h * 4, 16, &sb, &so);
    VkCommandBuffer cb = vk_cmd(); vk_img_barrier_all(cb);
    VkBufferImageCopy c = {so, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {(int32_t)x0, (int32_t)y0, 0}, {w, h, 1}};
    vkCmdCopyImageToBuffer(cb, im->img, VK_IMAGE_LAYOUT_GENERAL, sb, 1, &c);
    mtl_wait(mtl_sub_commit(), ~0ull);
    const char *dir = getenv("DM_VK_SHOT_DIR"); if (!dir) dir = getenv("DM_ROOT"); if (!dir) dir = ".";
    char path[1024]; snprintf(path, sizeof path, "%s/frame_%06llu.ppm", dir, (unsigned long long)n);
    FILE *f = fopen(path, "wb");
    if (!f) { VKLOG("[RED] cannot write %s", path); return; }
    fprintf(f, "P6\n%u %u\n255\n", w, h);
    int bgra = im->fmt == VK_FORMAT_B8G8R8A8_UNORM || im->fmt == VK_FORMAT_B8G8R8A8_SRGB;
    uint8_t *row = malloc((size_t)w * 3);
    for (uint32_t y = 0; y < h; y++) { const uint8_t *s = p + (size_t)y * w * 4; for (uint32_t x = 0; x < w; x++) { row[3 * x] = s[4 * x + (bgra ? 2 : 0)]; row[3 * x + 1] = s[4 * x + 1]; row[3 * x + 2] = s[4 * x + (bgra ? 0 : 2)]; } fwrite(row, 1, (size_t)w * 3, f); }
    free(row); fclose(f);
    VKLOG("frame %llu written to %s (%ux%u)", (unsigned long long)n, path, w, h);
}
static pthread_mutex_t g_present_mu = PTHREAD_MUTEX_INITIALIZER;   // the swapchain against the window going away (vk_window_lost, on the main thread)
void vk_window_lost(void) { pthread_mutex_lock(&g_present_mu); swap_destroy(); g_win = NULL; dm_perf_framegen_rate(0); pthread_mutex_unlock(&g_present_mu); }

// Vote for a shorter display period immediately. Wait for a longer one to hold
// for 60 frames to avoid switching the display mode on a transient slowdown.
static void window_rate(double period, uint64_t ticket) {
    static ANativeWindow *window;
    static double rate, wanted;
    static uint64_t since;
    if (!g_win) return;
    if (period != wanted) { wanted = period; since = ticket; }
    if (g_win != window || (period != rate && (period < rate || ticket - since >= 60))) {
        window = g_win;
        rate = period;
        dm_perf_window(window, 1.0 / period);
    }
}

static void log_framegen_rate(uint64_t now, enum framegen_outcome outcome, uint64_t refresh_ns, uint64_t pair_ns) {
    static int was_measured = -1;
    static unsigned count[FG_OUTCOMES], early_pairs, double_short, short_resets;
    static uint64_t submitted0, late0, pair_total, pair_max;
    int measured = framegen_display_clock();
    if (measured != was_measured) { g_fg_sample_ns = 0; was_measured = measured; }
    uint64_t real_now = measured ? g_real_displayed : g_real_presented;
    uint64_t generated_now = measured ? g_generated_displayed : g_generated_presented;
    if (g_fg_sample_ns) {
        ++count[outcome];
        if (g_fg_cadence.outcome == FG_BUNCHED) {
            if (g_fg_cadence.short_count == 2) ++double_short;
            if (!g_fg_cadence.stable) ++short_resets;
        }
        if (outcome == FG_PAIR) {
            if (g_fg_cadence.outcome == FG_BUNCHED) ++early_pairs;
            pair_total += pair_ns;
            if (pair_ns > pair_max) pair_max = pair_ns;
        }
        if (now - g_fg_sample_ns < 5000000000ull) return;
        uint64_t real = real_now - g_fg_sample_real, generated = generated_now - g_fg_sample_generated;
        double seconds = (now - g_fg_sample_ns) / 1e9;
        VKLOG("frame generation: %.1f real and %.1f total fps %s (%llu generated in %.1fs, Lossless Scaling)",
              real / seconds, (real + generated) / seconds, measured ? "on display" : "submitted (no display feedback)",
              (unsigned long long)generated, seconds);
        VKLOG("[fg] refresh %.2f Hz, input %.2f ms, pairs %u, generated submitted %llu, late presents %llu, pair wall avg/max %.2f/%.2f ms; "
              "skipped refresh_limit=%u target_limit=%u queued=%u bunched=%u stall=%u warmup=%u history=%u no_refresh=%u mode_change=%u movie=%u held=%u pace_off=%u setup=%u present=%u; early pairs=%u, double_short=%u short_resets=%u",
              refresh_ns ? 1e9 / refresh_ns : 0, g_fg_cadence.interval_ns / 1e6, count[FG_PAIR],
              (unsigned long long)(g_generated_presented - submitted0), (unsigned long long)(g_pace_slip - late0),
              count[FG_PAIR] ? pair_total / (1e6 * count[FG_PAIR]) : 0, pair_max / 1e6,
              count[FG_REFRESH_LIMIT], count[FG_TARGET_LIMIT], count[FG_QUEUED], count[FG_BUNCHED], count[FG_STALL], count[FG_WARMUP], count[FG_NO_HISTORY],
              count[FG_NO_REFRESH], count[FG_MODE_CHANGE], count[FG_MOVIE], count[FG_HELD], count[FG_PACE_OFF], count[FG_SETUP_FAILED], count[FG_PRESENT_FAILED], early_pairs, double_short, short_resets);
        if (measured && g_real_latency.samples)
            VKLOG("[fg] real display latency: ready-to-display avg/max %.2f/%.2f ms (%u samples)",
                  g_real_latency.total_ns / (1e6 * g_real_latency.samples), g_real_latency.max_ns / 1e6, g_real_latency.samples);
    }
    g_fg_sample_ns = now;
    g_fg_sample_real = real_now;
    g_fg_sample_generated = generated_now;
    submitted0 = g_generated_presented;
    late0 = g_pace_slip;
    pair_total = pair_max = 0;
    early_pairs = double_short = short_resets = 0;
    memset(count, 0, sizeof count);
    memset(&g_real_latency, 0, sizeof g_real_latency);
}

// Both regular presents and pause-menu redraws observe DLL availability and menu changes.
static int poll_framegen(uint64_t now_ns) {
    static int was_uncapped;
    int changed = vk_lsfg_poll(now_ns);
    int uncapped = dm_framegen_enabled() && dm_framegen_target() == 0;
    if (uncapped != was_uncapped) {
        dm_framegen_window_mode(uncapped);
        was_uncapped = uncapped;
    }
    return changed;
}

static void present_game_frame(vkimg_t *im, const int crop[4], double period, uint64_t ticket, uint64_t ready_ns, int queued) {
    static int was_docked;
    extern uint8_t *dm_fps_state;
    int dm_opmode(void);
    int docked = dm_opmode();
    int movie = dm_fps_state && __atomic_load_n((uint32_t *)(dm_fps_state + 4), __ATOMIC_RELAXED);
    uint64_t poll_ns = mono_ns();
    if (poll_framegen(poll_ns)) g_fg_sample_ns = 0;
    const char *pace = getenv("DM_VK_PACE"); g_pace_on = !(pace && !atoi(pace));
    int enabled = dm_framegen_enabled(), goal = enabled ? dm_framegen_target() : 0;
    int held = dm_game_held() || dm_menu_state() >= 0;
    int wants_fg = ready_ns && g_pace_on && enabled && !movie && !held;
    uint64_t refresh_ns = framegen_display_clock() ? g_refresh_ns :
                          (wants_fg && !dm_external_active() ? dm_display_refresh_ns() : 0);
    int output_fps = wants_fg ? framegen_output_rate(goal, refresh_ns) : 0;
    static int last_goal, last_output, setup_errors;
    static uint64_t retry_at;
    if (goal != last_goal || output_fps != last_output) {
        VKLOG("[fg] display target %d fps, usable %d fps", goal, output_fps);
        g_fg_cadence = (framegen_cadence){0};
        last_goal = goal;
        last_output = output_fps;
        retry_at = 0;
        setup_errors = 0;
    }
    int retry_pending = vk_lsfg_retry_pending(poll_ns);
    int eligible = wants_fg && refresh_ns && ticket >= retry_at && !retry_pending;
    // A title with a patched frame step manages its own game clock in whole
    // guest vsyncs. Pace the display and interpolate its frames as they arrive.
    dm_perf_framegen_rate(eligible && goal && !dm_fps_state ? output_fps : 0);
    if (ready_ns) {
        double vote = period > 0 ? period : 1.0 / 60;
        static int game_rate = -1; static uint64_t game_rate_at;
        if (game_rate < 0 || ticket - game_rate_at >= 60) { game_rate = dm_pacing_window_game_rate(); game_rate_at = ticket; }
        if (game_rate) { int nvn_game_fps(void); int gf = nvn_game_fps(); if (gf > 0 && 1.0 / gf < vote) vote = 1.0 / gf; }
        // A 60 fps game needs a 120 Hz mode for midpoints; voting only 60 Hz left interpolation permanently ineligible.
        window_rate(wants_fg && goal ? 1.0 / goal : eligible ? fmin(vote * 0.5, 1.0 / 60) : vote, ticket);
    }
    uint64_t sample = eligible && docked == was_docked ? ready_ns : 0;
    double preceding_interval = g_fg_cadence.interval_ns;
    double step = framegen_frame_step(&g_fg_cadence, sample, refresh_ns, queued);
    enum framegen_outcome outcome = g_fg_cadence.outcome;
    if (!g_pace_on) outcome = FG_PACE_OFF;
    else if (movie) outcome = FG_MOVIE;
    else if (held) outcome = FG_HELD;
    else if (retry_pending) outcome = FG_SETUP_FAILED;
    else if (!refresh_ns) outcome = FG_NO_REFRESH;
    else if (docked != was_docked) outcome = FG_MODE_CHANGE;
    else if (queued) outcome = FG_QUEUED;
    was_docked = docked;
    int mode = step ? PRESENT_CAPTURE : PRESENT_REAL;
    // On X9U each isolated queued frame in Engage also cost two subsequent history frames.
    // Keep the queued original in the history ring while the producer cadence is still settled.
    if (outcome == FG_QUEUED && g_fg_cadence.stable == 4) mode = PRESENT_QUEUED_HISTORY;
    if (outcome == FG_BUNCHED && g_fg_cadence.stable == 4) {
        // Only reclaim full-rate pairs. Fractional targets keep their existing output budget.
        int full_rate = output_fps == framegen_output_rate(0, refresh_ns) && preceding_interval * output_fps >= 1.98e9;
        mode = framegen_display_clock() && full_rate && g_fg_cadence.short_count == 1 ? PRESENT_EARLY : PRESENT_HISTORY;
        period = refresh_ns / 1e9;   // one output slot, preserving the display cadence
    }
    if (step) {
        int budget = framegen_pair_budget(&g_fg_cadence, output_fps);
        if (budget <= 0) {
            mode = budget == 0 ? PRESENT_HISTORY : PRESENT_REAL;
            // In a refresh-limited mix a history-only real frame occupies one slot.
            if (budget == 0 && g_fg_cadence.interval_ns < 2.0 * refresh_ns) period = refresh_ns / 1e9;
            outcome = FG_TARGET_LIMIT;
            step = 0;
        }
    }
    if (mode == PRESENT_REAL) { vk_lsfg_forget(); g_fg_cpu_present_ns = 0; }

    uint64_t start = step || mode == PRESENT_EARLY ? mono_ns() : 0;
    // When draining a frame-generation backlog, submit the real frame at the
    // first available FIFO refresh instead of reserving a later display slot.
    if (queued && sample) period = 0;
    enum present_result result = present_window(im, crop, step ? step * 2 : period, ticket, mode);
    if (result == PRESENT_GENERATED) {
        setup_errors = 0;
        outcome = FG_PAIR;
        if (!swap_make() || present_window(im, crop, step ? step : period, ticket, PRESENT_AFTER_MIDPOINT) == PRESENT_FAILED)
            outcome = FG_PRESENT_FAILED;
    } else if (result == PRESENT_SETUP_FAILED) {
        outcome = FG_SETUP_FAILED;
        if (!dm_framegen_enabled() || vk_lsfg_retry_pending(poll_ns)) {
            setup_errors = 0;
            dm_perf_framegen_rate(0);
        } else if (++setup_errors >= 8 && output_fps) {
            retry_at = ticket + 120;
            setup_errors = 0;
            dm_perf_framegen_rate(0);
        }
    } else if (step || ((mode == PRESENT_EARLY || mode == PRESENT_QUEUED_HISTORY) && result == PRESENT_FAILED)) {
        if (mode == PRESENT_QUEUED_HISTORY) vk_lsfg_forget();
        setup_errors = 0;
        outcome = result == PRESENT_NO_HISTORY ? FG_NO_HISTORY : FG_PRESENT_FAILED;
    } else if (mode == PRESENT_HISTORY || mode == PRESENT_EARLY || mode == PRESENT_QUEUED_HISTORY) {
        setup_errors = 0;
    }
    if (enabled) {
        uint64_t now = mono_ns();
        log_framegen_rate(now, outcome, refresh_ns, start ? now - start : 0);
    }
    else g_fg_sample_ns = 0;
}

// The present thread: mtl_present only queues the frame and returns (as on Apple), so the game thread never waits in vkAcquireNextImageKHR or on the
// swapchain's fences (a FIFO swapchain blocks there until a vsync); the window texture is not drawn again before its blit, because NVN's acquire waits for
// its ticket (mtl_present_wait), and the blit's submission comes after the frame's own on the one queue. DM_VK_SYNC_PRESENT=1 presents on the game thread.
#define PQ_N 4
static struct { vkimg_t *im; int crop[4], has_crop; uint64_t n, ready_ns; double period; } g_pq[PQ_N];
static uint64_t g_pq_head, g_pq_tail, g_pq_done;   // queued [tail, head), presents up to ticket g_pq_done are blitted
static pthread_mutex_t g_pq_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_pq_cv = PTHREAD_COND_INITIALIZER;
// While the game is held (the pause menu) no frame comes: dm_overlay_redraw presents the last one again with what the overlay now shows.
static _Atomic int g_redraw;
void dm_overlay_redraw(void) { atomic_store(&g_redraw, 1); pthread_mutex_lock(&g_pq_mu); pthread_cond_broadcast(&g_pq_cv); pthread_mutex_unlock(&g_pq_mu); }
static void *present_thread(void *arg) {
    (void)arg; pthread_setname_np(pthread_self(), "vk present");
    typeof(g_pq[0]) last = {0};
    for (;;) {
        pthread_mutex_lock(&g_pq_mu);
        while (g_pq_tail == g_pq_head && !atomic_load(&g_redraw)) {
            // With the pause menu open the game sends no frame, so nothing would be presented between two touches and a dragged slider would only move on the next
            // touch event. Present the last frame again at 30 Hz instead (a 33 ms timer, not the panel's vsync), which is what makes the menu follow the finger
            if (dm_menu_state() >= 0) {
                struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts);   // (the condvar's clock: pthread_cond_timedwait takes an absolute time on it)
                ts.tv_nsec += 33333333; if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
                if (pthread_cond_timedwait(&g_pq_cv, &g_pq_mu, &ts)) break;   // (timed out: a redraw; a state change that came in lands here too)
            } else pthread_cond_wait(&g_pq_cv, &g_pq_mu);
        }
        atomic_store(&g_redraw, 0);
        if (g_pq_tail == g_pq_head) {   // a redraw, no new frame
            pthread_mutex_unlock(&g_pq_mu);
            if (last.im) {
                pthread_mutex_lock(&g_present_mu);
                poll_framegen(mono_ns());
                if (dm_game_held() || !dm_framegen_enabled()) {
                    g_fg_cadence = (framegen_cadence){0};
                    g_fg_sample_ns = 0;
                    vk_lsfg_forget();
                    dm_perf_framegen_rate(0);
                }
                if (swap_make()) present_window(last.im, last.has_crop ? last.crop : NULL, -1, 0, PRESENT_REAL);
                pthread_mutex_unlock(&g_present_mu);
            }
            continue;
        }
        typeof(g_pq[0]) e = g_pq[g_pq_tail % PQ_N];
        int queued = g_pq_head - g_pq_tail > 1;
        pthread_mutex_unlock(&g_pq_mu);
        pthread_mutex_lock(&g_present_mu);
        if (e.im && swap_make()) {
            last = e;
            present_game_frame(e.im, e.has_crop ? e.crop : NULL, e.period, e.n, e.ready_ns, queued);
        } else { vk_lsfg_forget(); dm_perf_framegen_rate(0); }
        pthread_mutex_unlock(&g_present_mu);
        pthread_mutex_lock(&g_pq_mu); g_pq_tail++; g_pq_done = e.n; pthread_cond_broadcast(&g_pq_cv); pthread_mutex_unlock(&g_pq_mu);
    }
    return NULL;
}
static void present_thread_start(void) { pthread_t t; pthread_create(&t, NULL, present_thread, NULL); pthread_detach(t); }
static uint64_t present_enqueue(vkimg_t *im, const int crop[4], uint64_t n, double period, uint64_t ready_ns) {   // im NULL: still complete its ticket in order
    static int sync = -1; static pthread_once_t once = PTHREAD_ONCE_INIT;
    if (sync < 0) sync = getenv("DM_VK_SYNC_PRESENT") != NULL;
    if (sync || !dm_front_window()) {   // headless: nothing to show; or presenting on this thread
        if (sync && im) {
            pthread_mutex_lock(&g_present_mu);
            if (swap_make()) {
                if (ready_ns) window_rate(period > 0 ? period : 1.0 / 60, n);
                present_window(im, crop, period, n, PRESENT_REAL);
            }
            pthread_mutex_unlock(&g_present_mu);
        }
        pthread_mutex_lock(&g_pq_mu); if (g_pq_tail == g_pq_head) g_pq_done = n; pthread_mutex_unlock(&g_pq_mu);   // done at once (after any queued ones)
        return n;
    }
    pthread_once(&once, present_thread_start);
    pthread_mutex_lock(&g_pq_mu);
    while (g_pq_head - g_pq_tail >= PQ_N) pthread_cond_wait(&g_pq_cv, &g_pq_mu);   // never more than PQ_N frames behind
    typeof(g_pq[0]) *e = &g_pq[g_pq_head % PQ_N]; e->im = im; e->n = n; e->period = period; e->ready_ns = ready_ns; e->has_crop = crop != NULL; if (crop) memcpy(e->crop, crop, sizeof e->crop);
    g_pq_head++; pthread_cond_broadcast(&g_pq_cv);
    pthread_mutex_unlock(&g_pq_mu);
    return n;
}
void dm_perf_frame(double period); void dm_perf_frame_cost(int64_t replay_ns, int64_t gpu_ns);   // perf_android.c
uint64_t mtl_present(const tex_t *t, double period, const int crop[4]) {
    vk_init();
    { uint64_t vk_replay_ns(void); double vk_gpu_ms_recent(void);   // what else the frame costs: its replay and its GPU time
      static uint64_t last_exec; uint64_t ex = vk_replay_ns(), rp = ex - last_exec; last_exec = ex; double g = vk_gpu_ms_recent(); int64_t gn = g > 0 ? (int64_t)(g * 1e6) : 0;
      dm_perf_frame_cost((int64_t)rp, gn); }
    dm_perf_frame(period);   // paced to the game's frame period, and its work time reported to ADPF
    uint64_t n = ++g_presents;
    lp_env(n);
    uint64_t ready_ns = mono_ns();
    // without display times (no VK_GOOGLE_display_timing, no window, or none came back) the hand-over time stands in, as before: the governor's late check needs readings
    { int disp = V.has_dtiming && dm_front_window() && (n <= 240 || g_pres_recorded);
      present_time_begin(n, disp ? 0 : ready_ns, ready_ns); }
    vkimg_t *im = vk_tex(t);
    static uint64_t no_img, undrawn, shown;
    if (n == 600) { void crash_handlers_check(const char *when); crash_handlers_check("after 600 presents"); }
    if (n % 600 == 0) {
        extern struct { uint64_t draws, skip_prog, skip_rt, skip_pipe, passes, folded, dispatches, pipes_built, rt_kept, ns_exec, ns_desc, ns_pipe, max_pass_draws; } g_vkst; extern uint64_t g_ubd_landed, g_ubd_superseded, g_ubd_shadows, g_ubd_bytes, g_ns_submit, g_gpu_ns, g_pkg_n, g_pkg_bytes, g_pkg_ns, g_set_hits, g_set_new, g_set_key_bypass, g_ubd_racy, g_ns_set_build, g_ns_set_hash, g_ns_set_new, g_set_memo, g_set_memo_bad, g_vb_calls, g_vb_binds;
        static uint64_t psb, psh, psn, pe, pd, pp, ps, pb, pdr, pg, pkn, pkb, pkt, psm, pvbc, pvbb;
        VKLOG("replay up to present %llu: draws %llu, skipped (no program %llu, no target %llu, no pipeline %llu), passes %llu, clears folded %llu, dispatches %llu, pipelines %llu; presents shown %llu, no image %llu, never drawn %llu; uniform updates landed %llu (superseded %llu, shadows %llu, CPU reads racing a GPU write %llu), same targets kept %llu, most draws in one pass %llu",
              (unsigned long long)n, (unsigned long long)g_vkst.draws, (unsigned long long)g_vkst.skip_prog, (unsigned long long)g_vkst.skip_rt, (unsigned long long)g_vkst.skip_pipe,
              (unsigned long long)g_vkst.passes, (unsigned long long)g_vkst.folded, (unsigned long long)g_vkst.dispatches, (unsigned long long)g_vkst.pipes_built,
              (unsigned long long)shown, (unsigned long long)no_img, (unsigned long long)undrawn, (unsigned long long)g_ubd_landed, (unsigned long long)g_ubd_superseded, (unsigned long long)g_ubd_shadows, (unsigned long long)g_ubd_racy, (unsigned long long)g_vkst.rt_kept, (unsigned long long)g_vkst.max_pass_draws);
        double nd = g_vkst.draws > pdr ? (double)(g_vkst.draws - pdr) / 600 : 0;
        VKLOG("replay per frame (last 600): %.0f draws, replay %.2f ms (descriptor sets %.2f, pipeline keys %.2f), queue submit %.2f ms, uniform shadows %.0f KB; GPU busy %.2f ms; texture uploads %.1f (%.2f MB, %.2f ms); descriptor sets reused %llu, new %llu, key arena bypasses %llu (collecting %.2f ms, hashing %.2f, new ones %.2f), kept per stage %.0f a frame (memo differences %llu); vertex buffer binds %.0f of %.0f bindings (DM_VK_VB_COALESCE)",
              nd, (g_vkst.ns_exec - pe) / 6e8, (g_vkst.ns_desc - pd) / 6e8, (g_vkst.ns_pipe - pp) / 6e8, (g_ns_submit - ps) / 6e8, (g_ubd_bytes - pb) / 600.0 / 1024, (g_gpu_ns - pg) / 6e8, (g_pkg_n - pkn) / 600.0, (g_pkg_bytes - pkb) / 600.0 / 1048576, (g_pkg_ns - pkt) / 6e8, (unsigned long long)g_set_hits, (unsigned long long)g_set_new, (unsigned long long)g_set_key_bypass, (g_ns_set_build - psb) / 6e8, (g_ns_set_hash - psh) / 6e8, (g_ns_set_new - psn) / 6e8,
              (g_set_memo - psm) / 600.0, (unsigned long long)g_set_memo_bad, (g_vb_calls - pvbc) / 600.0, (g_vb_binds - pvbb) / 600.0);
        { extern uint64_t g_prune_passes, g_prune_split_color, g_prune_split_clear, g_prune_split_a2c;
          static uint64_t p, c, cl, a;
          if (g_prune_passes) VKLOG("pruned colour passes (last 600): %.2f pruned, %.2f ended by colour writes, %.2f by clears, %.2f by alpha-to-coverage; totals %llu/%llu/%llu/%llu",
              (g_prune_passes - p) / 600.0, (g_prune_split_color - c) / 600.0, (g_prune_split_clear - cl) / 600.0, (g_prune_split_a2c - a) / 600.0,
              (unsigned long long)g_prune_passes, (unsigned long long)g_prune_split_color, (unsigned long long)g_prune_split_clear, (unsigned long long)g_prune_split_a2c);
          p = g_prune_passes; c = g_prune_split_color; cl = g_prune_split_clear; a = g_prune_split_a2c; }
        { extern uint64_t g_order_kept, g_order_ended; static uint64_t pk, pn;   // gfx_vk_exec.c g_order_keep
          if (g_order_kept + g_order_ended > pk + pn) VKLOG("order-only barriers per frame (last 600): %.1f kept inside their pass, %.1f ended it", (g_order_kept - pk) / 600.0, (g_order_ended - pn) / 600.0);
          pk = g_order_kept; pn = g_order_ended; }
        { extern uint64_t g_fb_draws, g_fb_copies; static uint64_t pd, pc;   // gfx_vk_exec_draws.inc fb_copy
          if (g_fb_draws > pd) VKLOG("feedback draws per frame (last 600): %.1f sampled a copy of their pass's attachment, %.1f copies (each ended the pass)", (g_fb_draws - pd) / 600.0, (g_fb_copies - pc) / 600.0);
          pd = g_fb_draws; pc = g_fb_copies; }
        void vk_pass_report(void); vk_pass_report();
        { int vk_oq_stats_line(char *b, size_t n, double frames); char oqb[320];   // samples-passed counting (gfx_vk_occlusion.inc): no line while the game uses no occlusion counter
          if (vk_oq_stats_line(oqb, sizeof oqb, 600) > 0) VKLOG("%s (last 600)", oqb); }
        { static int lf = -1; if (lf < 0) { const char *e = getenv("DM_LOG_FPS"); lf = e && atoi(e) > 0; }   // the descriptor caches (gfx_vk_exec.c), only with DM_LOG_FPS=1
          if (lf) { extern uint64_t g_memo_why[6], g_cbpath[3], g_cbmiss[3], g_rmemo_hit, g_rmemo_put, g_tvc_hit, g_tvc_miss, g_tvc_cold, g_c2_hit, g_c2_put, g_drv_content;
            static uint64_t pw[6], pc[3], pm[3], prh, prp, pth, ptm, ptc, p2h, p2p, pdc;
            VKLOG("descriptor caches per frame (last 600): stage memo kept %.0f, missed for the shader %.0f, a binding %.0f, the tables %.0f, a constant buffer %.0f, "
                  "other %.0f; stage sets found again by their bindings %.0f, stored %.0f; driver segments found by their slots %.0f, built for them %.0f, built by content %.0f; constant buffer descriptors from the pool %.0f, copied across chunks %.0f, "
                  "from deferred updates %.0f; constant buffer misses: another buffer %.0f, another range %.0f, a static buffer's offset %.0f; texture views %.0f found, "
                  "%.0f made (%.0f an earlier submission's)",
                  (g_memo_why[0] - pw[0]) / 600.0, (g_memo_why[1] - pw[1]) / 600.0, (g_memo_why[2] - pw[2]) / 600.0, (g_memo_why[3] - pw[3]) / 600.0,
                  (g_memo_why[4] - pw[4]) / 600.0, (g_memo_why[5] - pw[5]) / 600.0, (g_rmemo_hit - prh) / 600.0, (g_rmemo_put - prp) / 600.0,
                  (g_c2_hit - p2h) / 600.0, (g_c2_put - p2p) / 600.0, (g_drv_content - pdc) / 600.0,
                  (g_cbpath[0] - pc[0]) / 600.0, (g_cbpath[1] - pc[1]) / 600.0, (g_cbpath[2] - pc[2]) / 600.0, (g_cbmiss[0] - pm[0]) / 600.0,
                  (g_cbmiss[1] - pm[1]) / 600.0, (g_cbmiss[2] - pm[2]) / 600.0, (g_tvc_hit - pth) / 600.0, (g_tvc_miss - ptm) / 600.0, (g_tvc_cold - ptc) / 600.0);
            p2h = g_c2_hit; p2p = g_c2_put; pdc = g_drv_content; memcpy(pw, g_memo_why, sizeof pw); memcpy(pc, g_cbpath, sizeof pc); memcpy(pm, g_cbmiss, sizeof pm);
            prh = g_rmemo_hit; prp = g_rmemo_put; pth = g_tvc_hit; ptm = g_tvc_miss; ptc = g_tvc_cold; } }
        void vk_dq_report(void); vk_dq_report();   // gfx_vk_dq.c, with DM_VK_MT_REPLAY
        pe = g_vkst.ns_exec; pd = g_vkst.ns_desc; pp = g_vkst.ns_pipe; ps = g_ns_submit; pb = g_ubd_bytes; pdr = g_vkst.draws; pg = g_gpu_ns; pkn = g_pkg_n; pkb = g_pkg_bytes; pkt = g_pkg_ns; psb = g_ns_set_build; psh = g_ns_set_hash; psn = g_ns_set_new; psm = g_set_memo; pvbc = g_vb_calls; pvbb = g_vb_binds;
    }
    if (!im) { no_img++; return present_enqueue(NULL, NULL, n, period, ready_ns); }
    if (im->layout != VK_IMAGE_LAYOUT_GENERAL) { undrawn++; return present_enqueue(NULL, NULL, n, period, ready_ns); }   // never drawn into: nothing to show yet
    shown++; atomic_fetch_add(&g_fps_frames, 1); fg_note();
    if (shot_wanted(n)) shot(im, NULL, n);
    { void vk_pass_dump_poll(uint64_t done); uint64_t vk_fence_done(void); vk_pass_dump_poll(vk_fence_done()); void vk_pass_frame(void); vk_pass_frame(); void vk_tex_sweep(void); vk_tex_sweep(); }
    if (n % 1800 == 0) {   // every ~30 s: the pipeline cache to disk on a thread of its own (an Android app can be killed without any exit path)
        void vk_pipeline_cache_save(void); pthread_t th; pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
        pthread_create(&th, &a, (void *(*)(void *))(void *)vk_pipeline_cache_save, NULL); pthread_attr_destroy(&a);
    }
    // A game that crops its layer through vi (hle_vi.c) and not through its NVN window: The Legend of Zelda: Link's Awakening in handheld mode keeps a 1920x1080
    // window texture, draws into its 1280x720 corner and calls vi::SetLayerCrop 0,0 1280x720. Without the window's own crop the whole texture was shown and the picture
    // sat at its own size in one corner of the screen. The vi crop stands in only when the window has none and it lies inside the image
    int vcrop[4];
    if (im && !(crop && crop[2] > 0 && crop[3] > 0)) {
        void dm_vi_layer_crop(int c[4]); dm_vi_layer_crop(vcrop);
        if (vcrop[2] > 0 && vcrop[3] > 0 && vcrop[0] + vcrop[2] <= (int)im->w && vcrop[1] + vcrop[3] <= (int)im->h) crop = vcrop;
    }
    return present_enqueue(im, crop, n, period, ready_ns);
}
// OpenGL ES games (gl_android.c): their frames are AHardwareBuffers the device's GL driver drew, imported as images and shown as an NVN window texture is
vkimg_t *vk_image_from_ahb(AHardwareBuffer *ahb, uint32_t w, uint32_t h) {
    vk_init();
    VkAndroidHardwareBufferPropertiesANDROID ap = {VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID};
    if (vkGetAndroidHardwareBufferPropertiesANDROID(V.dev, ahb, &ap)) { VKRED_ONCE(92, "vkGetAndroidHardwareBufferPropertiesANDROID failed for a GL frame buffer"); return NULL; }
    VkExternalMemoryImageCreateInfo ei = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, NULL, VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID};
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &ei, 0, VK_IMAGE_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, {w, h, 1}, 1, 1, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL,
                            VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED};
    vkimg_t *im = calloc(1, sizeof *im);
    if (vkCreateImage(V.dev, &ci, NULL, &im->img)) { VKRED_ONCE(93, "vkCreateImage for a GL frame buffer failed"); free(im); return NULL; }
    VkImportAndroidHardwareBufferInfoANDROID imp = {VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID, NULL, ahb};
    VkMemoryDedicatedAllocateInfo ded = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, &imp, im->img, VK_NULL_HANDLE};
    uint32_t mt = 0; while (mt < 32 && !(ap.memoryTypeBits & (1u << mt))) mt++;
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &ded, ap.allocationSize, mt};
    if (vkAllocateMemory(V.dev, &ai, NULL, &im->mem) || vkBindImageMemory(V.dev, im->img, im->mem, 0)) { VKRED_ONCE(94, "importing a GL frame buffer into Vulkan failed");
        if (im->mem) vkFreeMemory(V.dev, im->mem, NULL); vkDestroyImage(V.dev, im->img, NULL); free(im); return NULL; }   // (tried again at the next frame: nothing of this one stays)
    im->fmt = VK_FORMAT_R8G8B8A8_UNORM; im->w = w; im->h = h; im->d = im->layers = im->levels = im->samples = 1; im->aspect = VK_IMAGE_ASPECT_COLOR_BIT; im->layout = VK_IMAGE_LAYOUT_UNDEFINED;
    VKLOG("GL frame buffer %ux%u imported (memory type %u, %llu bytes)", w, h, mt, (unsigned long long)ap.allocationSize);
    return im;
}
uint64_t vk_present_vkimg(vkimg_t *im, const int crop[4], double period) {   // crop: the part of the image to show (x, y, w, h), NULL for all of it
    vk_init();
    dm_perf_frame(period);
    uint64_t n = ++g_presents;
    lp_env(n);
    { int disp = V.has_dtiming && dm_front_window() && (n <= 240 || g_pres_recorded); struct timespec ts; if (!disp) clock_gettime(CLOCK_MONOTONIC, &ts);
      present_time_begin(n, disp ? 0 : (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec, 0); }
    atomic_fetch_add(&g_fps_frames, 1); fg_note();
    if (shot_wanted(n) && im->layout == VK_IMAGE_LAYOUT_GENERAL) shot(im, crop, n);
    return present_enqueue(im, crop, n, period, 0);
}
void mtl_present_wait(uint64_t tk) {   // NVN acquire: the window texture's last present has been blitted (the game may draw into it again)
    if (!tk) return;
    pthread_mutex_lock(&g_pq_mu);
    struct timespec dl; clock_gettime(CLOCK_REALTIME, &dl); dl.tv_sec += 1;
    while (g_pq_done < tk && pthread_cond_timedwait(&g_pq_cv, &g_pq_mu, &dl) == 0) {}
    pthread_mutex_unlock(&g_pq_mu);
}
double mtl_presented_time(uint64_t n) { return present_time_get(n); }
double vk_refresh_ms(void) { return V.has_dtiming && g_pres_recorded && g_refresh_ns ? g_refresh_ns / 1e6 : 0; }   // perf_android.c's late check: the display's refresh, when display times are what it gets
uint32_t mtl_present_qos(void) { return 0; }
int mtl_link_active(void) { return 0; }
int mtl_link_wait_tick(int vsyncs, uint64_t timeout_ns) { (void)vsyncs; (void)timeout_ns; return 0; }
int mtl_has_window(void) { return dm_front_window() != NULL; }
int mtl_display_hz(void) { return 60; }
int mtl_fps_target(void) { return DM_GAME_FPS_TARGET > 0 ? DM_GAME_FPS_TARGET : 60; }
// The adaptive frame rate's ceiling (perf_android.c fps_cap_step): the profile's fps_ceiling (30, or 0 for none; Cardfight!! Vanguard Dear Days 2 and Pokémon Mystery Dungeon Rescue Team DX set it), which
// DM_FPS_CEILING overrides (porter's --fps60 writes 0). A game whose host frame step is on (the rewriter's state page, loader.c dm_fps_state) gets none whatever the key says:
// its holds are the frame step's (Breath of the Wild's VFR override fixes its step at one vsync, which a 30 fps ceiling would run at half speed)
extern uint8_t *dm_fps_state;
int dm_fps_ceiling(void) {
    static int c = -1;
    if (c < 0) { c = dm_pacing_ceiling(); if (c != 30 || dm_fps_state) c = 0; }   // dm_pacing.c
    return c;
}
void mtl_xv_window_tex(uint64_t serial) { (void)serial; }
void mtl_prog_release(prog_t *p) { (void)p; }
