// GPU driver quirks: one table of the workarounds the Vulkan backend applies for a GPU or driver (gfx_vk_quirks.c), decided once when the device is made.
// A workaround that only one vendor's hardware or one driver needs is a row there, keyed by vendor, driver and version, instead of a check where it is used.
// Each row has a settings registry switch (DM_VK_QUIRK_<NAME>=0/1, nxnative/dm/settings.tsv) that forces it, to test it on another GPU.
#pragma once
// No includes: gfx_vk.h includes this header at its end, after the Vulkan declarations (VK_NO_PROTOTYPES: the entry points are loaded), and test harnesses
// that copy gfx_vk.h bring their own. Include gfx_vk.h, not this header.
#include <stdint.h>

enum vk_quirk {
    VQ_LRZ_TOUCH,    // Adreno LRZ: one-texel depth reads around passes that load depth (gfx_vk_exec_passes.inc lrz_touch); default of DM_VK_LRZ_TOUCH
    VQ_GS_SPLIT,     // geometry-shader split draws (gfx_vk_gs_split.c) run on this GPU when a profile asks (DM_VK_GS_SPLIT=1)
    VQ_ZC_FLUSH,     // zero-copy pools' CPU writes cleaned to memory before each submission (gfx_vk_core.c vk_pools_sync_): CPU-cached hardware buffers not IO-coherent
    VQ_ZC_UNCACHED,  // zero-copy hardware buffers allocated for rare CPU access (gfx_vk_core.c zc_cpu_usage): the gralloc maps them uncached, so CPU writes need no cleaning
    VQ_S2F_MASK,     // float(select(b, -1, 0)) rewritten as a float select at shader load (gfx_vk_shader.c spv_s2f_mask): the driver converts it as +1
    VQ_VB_REBIND,    // every draw binds its vertex buffers again (gfx_vk_exec_draws.inc): the driver loses them between draws that the bind cache sees as unchanged
    VQ_FEEDBACK_COPY,   // a draw that samples an attachment of its own pass samples a copy (gfx_vk_exec_draws.inc fb_mark); default of DM_VK_FEEDBACK_COPY
    VQ_UNORM_TRUNC,     // trunc(texel * 255) and floor(texel * 255) get texel * 255 biased by 0.25 at shader load (gfx_vk_shader.c spv_unorm_trunc): 8-bit texels come back at half precision
    VQ_BIND_SYNC,       // a wait before each graphics pipeline bind (gfx_vk_core.c vk_bind_graphics) runs on this GPU and driver when a profile asks (DM_VK_BIND_SYNC=1)
    VQ_COUNT
};

typedef struct {
    uint32_t vendor, device, version, api;   // VkPhysicalDeviceProperties
    int driver;                              // VkDriverId, 0 when the device does not say (Vulkan 1.1 without VK_KHR_driver_properties); Turnip also by its name (below)
    char name[64];                           // the driver's own name ("Qualcomm Technologies Inc. Adreno Vulkan Driver", "turnip Mesa driver")
    char info[64];                           // the driver's driverInfo ("Mesa 27.0.0-devel (git-2648b2059f)": Turnip's release), empty when it has none
} vk_gpu;

extern unsigned char g_vk_quirks[VQ_COUNT];
extern vk_gpu g_vk_gpu;
void vk_quirks_init(VkPhysicalDevice pd, const VkPhysicalDeviceProperties *p);   // after vkGetPhysicalDeviceProperties: fills both and logs the table
static inline int vk_quirk(enum vk_quirk q) { return g_vk_quirks[q]; }
const char *vk_driver_kind(void);   // "qualcomm", "turnip", "mali", ... or "unknown": for logs and porter's driver choice
