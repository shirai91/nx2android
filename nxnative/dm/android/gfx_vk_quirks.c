// GPU driver quirks (gfx_vk_quirks.h): which GPU and driver the device has, and the table of workarounds for it.
// Add a row when a fix is needed by one vendor's hardware or one driver only; keep it off for the others until a device of theirs shows it is needed.
#include "gfx_vk.h"   // the Vulkan declarations, then gfx_vk_quirks.h
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { VENDOR_QUALCOMM = 0x5143, VENDOR_ARM = 0x13B5, VENDOR_IMG = 0x1010, VENDOR_SAMSUNG = 0x144D };

unsigned char g_vk_quirks[VQ_COUNT];
vk_gpu g_vk_gpu;

static int adreno(const vk_gpu *g) { return g->vendor == VENDOR_QUALCOMM; }   // both drivers: Qualcomm's own and Mesa's Turnip
static int mali(const vk_gpu *g) { return g->vendor == VENDOR_ARM; }
static int powervr(const vk_gpu *g) { return g->vendor == VENDOR_IMG; }
static int turnip_740(const vk_gpu *g) { return g->driver == VK_DRIVER_ID_MESA_TURNIP && g->device >> 8 == 0x43050a; }   // the Adreno 740 (0x43050a01; the low byte is its revision)

static const struct {
    enum vk_quirk q; const char *name, *setting; int (*match)(const vk_gpu *); const char *why;
} ROWS[] = {
    // found with NEO's menu wipe and Xenoblade Chronicles 3's cloud dome
    {VQ_LRZ_TOUCH, "lrz_touch", "DM_VK_QUIRK_LRZ_TOUCH", adreno,
     "Adreno's low-resolution Z keeps depth from before a command-buffer cut or a pass switch: draws behind objects vanish"},
    // written for NieR:Automata
    {VQ_GS_SPLIT, "gs_split", "DM_VK_QUIRK_GS_SPLIT", adreno,
     "geometry-shader draws split into vertex and fragment passes: written and checked on Adreno only"},
    // found on Mali (#551)
    {VQ_ZC_FLUSH, "zc_flush", "DM_VK_QUIRK_ZC_FLUSH", mali,
     "the GPU does not see CPU-cached writes to hardware buffers: each submission cleans the zero-copy pages the CPU wrote"},
    // PowerVR CXTP-48-1536 (Pixel 11 Pro, driver 1.662.3024) with Animal Crossing: New Horizons: with cached buffers, black or stale patches (trees, hair) in 8 of
    // 150 frames by the tent; cleaned before each submission (zc_flush) 0, but ~830 write-protect faults a frame cost 19-42 of 1,800 frames on a run; uncached,
    // 0 of 300 frames with patches and 0-1 of 1,800 dropped (the replay 3.5 ms slower where it reads such pools)
    {VQ_ZC_UNCACHED, "zc_uncached", "DM_VK_QUIRK_ZC_UNCACHED", powervr,
     "the GPU does not see CPU-cached writes to hardware buffers: zero-copy buffers are allocated for rare CPU access, which this gralloc maps uncached"},
    // PowerVR CXTP-48-1536 (Pixel 11 Pro, driver 1.662.3024): float(b ? -1 : 0) gives +1.0 for true (the integer itself is -1; -(b ? 1 : 0) and (b ? ~0u : 0u)
    // convert to +1.0 too). The translator reads Maxwell's front-facing input that way, so in Animal Crossing: New Horizons every two-sided material (338
    // fragment shaders: tree canopies, plants) took its front faces for back faces and turned their normals away: canopies lost the moonlight and its self-shadow
    {VQ_S2F_MASK, "s2f_mask", "DM_VK_QUIRK_S2F_MASK", powervr,
     "the shader compiler converts a select of -1 and 0 to float as +1 and 0: such conversions become float selects of -1.0 and 0.0"},
    // PowerVR CXTP-48-1536 (Pixel 11 Pro, driver 1.662.3024) with Animal Crossing: New Horizons: on the island every world draw of the depth pre-pass, shadow map
    // and G-buffer drew nothing (depth stayed 1.0); binding the vertex buffers at every draw (DM_VK_X_NOBC_MASK=8) drew them, while binding them again at each
    // pipeline change or stride change did not
    {VQ_VB_REBIND, "vb_rebind", "DM_VK_QUIRK_VB_REBIND", powervr,
     "vertex buffer bindings lost between draws the bind cache sees as unchanged: every draw binds them again"},
    // A feedback loop is undefined on every GPU, but only PowerVR has shown it so far: on the CXTP-48-1536 (Pixel 11 Pro, driver 1.662.3024) Animal Crossing:
    // New Horizons' UI colour grade sampled its target as it was before the pass, so the passport never showed. The copy adds pass breaks on other GPUs,
    // which no device of theirs has been checked for
    {VQ_FEEDBACK_COPY, "feedback_copy", "DM_VK_QUIRK_FEEDBACK_COPY", powervr,
     "a draw that samples an attachment of its own pass reads what the pass drew only from a copy made before it"},
    // PowerVR CXTP-48-1536 (Pixel 11 Pro, driver 1.662.3024): an 8-bit texel reads back at half precision, 64/255 as 0.25098 → 63.999 after * 255. The Legend of
    // Zelda: Breath of the Wild unpacks material flags from its G-buffer as int(trunc(albedo.a * 255)): 64 became 63, whose bits pin the deferred lighting's direct
    // sun to full, so Link's hair and clothes shaded flat and bright with dark patches where the byte was 68-92 (the Switch presumably reads the byte exactly)
    {VQ_UNORM_TRUNC, "unorm_trunc", "DM_VK_QUIRK_UNORM_TRUNC", powervr,
     "an 8-bit texel reads back at half precision, so trunc(texel * 255) can lose 1: texel * 255 moves 0.25 away from zero before a trunc, up before a floor"},
    // Turnip (PurpleVK 26.3.0-devel) on the Adreno 740 (AYN Odin 2) with Persona 4 Golden: flashing 16x16 squares of a wrong colour (mesa/mesa#15792). Only where a profile
    // asks (DM_VK_BIND_SYNC=1): the wait costs 13 % more GPU time there, and no other game has shown the squares
    {VQ_BIND_SYNC, "bind_sync", "DM_VK_QUIRK_BIND_SYNC", turnip_740,
     "16x16 tiles drawn with the last pipeline's state: a profile's DM_VK_BIND_SYNC=1 puts a wait before each graphics pipeline bind"},
};
_Static_assert(sizeof ROWS / sizeof *ROWS == VQ_COUNT, "one row a quirk");

const char *vk_driver_kind(void) {
    switch (g_vk_gpu.driver) {
    case VK_DRIVER_ID_QUALCOMM_PROPRIETARY: return "qualcomm";
    case VK_DRIVER_ID_MESA_TURNIP: return "turnip";
    case VK_DRIVER_ID_ARM_PROPRIETARY: return "mali";
    case VK_DRIVER_ID_MESA_PANVK: return "panvk";
    case VK_DRIVER_ID_SAMSUNG_PROPRIETARY: return "xclipse";
    case VK_DRIVER_ID_IMAGINATION_PROPRIETARY: return "powervr";
    default: return g_vk_gpu.vendor == VENDOR_QUALCOMM ? "adreno (driver not named)" : "unknown";
    }
}

void vk_quirks_init(VkPhysicalDevice pd, const VkPhysicalDeviceProperties *p) {
    vk_gpu *g = &g_vk_gpu; memset(g, 0, sizeof *g);
    g->vendor = p->vendorID; g->device = p->deviceID; g->version = p->driverVersion; g->api = p->apiVersion;
    // VkPhysicalDeviceDriverProperties is core from Vulkan 1.2; on 1.1 only with VK_KHR_driver_properties (chaining it otherwise is a valid-usage error)
    int has_dp = p->apiVersion >= VK_API_VERSION_1_2;
    if (!has_dp && p->apiVersion >= VK_API_VERSION_1_1) {
        uint32_t m = 0; vkEnumerateDeviceExtensionProperties(pd, NULL, &m, NULL);
        VkExtensionProperties *e = calloc(m ? m : 1, sizeof *e);
        if (e) { vkEnumerateDeviceExtensionProperties(pd, NULL, &m, e); for (uint32_t i = 0; i < m && !has_dp; i++) has_dp = !strcmp(e[i].extensionName, "VK_KHR_driver_properties"); free(e); }
    }
    if (has_dp) {
        VkPhysicalDeviceDriverProperties dp = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
        VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &dp};
        vkGetPhysicalDeviceProperties2(pd, &p2);
        g->driver = (int)dp.driverID; snprintf(g->name, sizeof g->name, "%s", dp.driverName); snprintf(g->info, sizeof g->info, "%s", dp.driverInfo);
    }
    // a Turnip that does not give its driverID: by its driverName, else a device name "Turnip ..." (Mesa 26.2's names the GPU "Adreno (TM) 830" with Qualcomm's vendor id)
    if (!g->driver && (!strncmp(g->name, "turnip", 6) || !strncmp(p->deviceName, "Turnip", 6))) g->driver = VK_DRIVER_ID_MESA_TURNIP;
    char list[512]; size_t n = 0; list[0] = 0;
    for (size_t i = 0; i < sizeof ROWS / sizeof *ROWS; i++) {
        int on = ROWS[i].match(g); const char *e = getenv(ROWS[i].setting), *how = "";
        if (e && *e) { on = atoi(e) != 0; how = " (forced)"; }
        g_vk_quirks[ROWS[i].q] = (unsigned char)on;
        n += (size_t)snprintf(list + n, n < sizeof list ? sizeof list - n : 0, "%s%s %s%s", i ? ", " : "", ROWS[i].name, on ? "on" : "off", how);
        if (n >= sizeof list) n = sizeof list - 1;
    }
    VKLOG("driver %s (%s, id %d, info \"%s\"); quirks: %s", vk_driver_kind(), g->name[0] ? g->name : "no name", g->driver, g->info, list);
}
