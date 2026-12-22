// Android port, Vulkan backend: device, memory pools, submissions, completion (see gfx_vk.h).
//   Memory pools: NVN gives the GPU the game's own memory (GPU address = CPU address). Each pool's pages are replaced by an AHardwareBuffer mapped at the same
//   address (its dma-buf mmapped MAP_FIXED, contents copied over), and the same AHardwareBuffer is imported as a VkBuffer: the game's pointer is GPU memory,
//   CPU-cached and coherent on Adreno (measured: probes/vkzc.c). A pool the allocator refuses keeps its anonymous pages and gets a GPU copy refreshed before
//   every submission (vk_pools_sync), correct but slow, reported once.
//   Submissions: a ring of slots, each with a command pool (upload + main command buffers), descriptor pools, scratch memory and objects freed once the GPU has
//   passed it. A submission signals a timeline semaphore with its fence; a completion thread waits for it and then applies what the CPU may see of its work
//   (event writes, counter reports), as nvn_mtl.m does in its completion handler.
#define _GNU_SOURCE
#include "gfx_vk.h"
#include "nvn_hmap.h"
#include "nvn_dirty.h"
#include <android/hardware_buffer.h>
#include <dlfcn.h>
#include <errno.h>
#include <stdatomic.h>
#include <string.h>
#include <math.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define VK_DEF(f) PFN_##f f;
VK_FNS(VK_DEF) VK_DEV_FNS(VK_DEF)
static PFN_vkGetInstanceProcAddr p_vkGetInstanceProcAddr;
vkdev_t V;
char g_vk_driver[32] = "VULKAN";   // (gfx_vk.h)
#include "gfx_vk_pipeline_cache.inc"
#include "gfx_vk_occlusion.inc"   // NVN samples-passed counting: the counter's semantics and the query ring's accounting, no Vulkan (dm/host/tests/t_occlusion.c)
pthread_mutex_t g_vk_queue_mu = PTHREAD_MUTEX_INITIALIZER;   // VkQueue access is externally synchronized: submissions and presents

// DM_VK_MEM_DIAG=1 at startup: observe copied-pool costs without changing memory protection or rendering.
static int mem_diag_on(void) {
    static _Thread_local int on = -1;
    if (on < 0) { const char *e = getenv("DM_VK_MEM_DIAG"); on = e && atoi(e); }
    return on;
}
static uint64_t mem_diag_ns(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}
static void mem_diag_zc(unsigned stage, const char *name, uint64_t size, const char *kind, int error) {
    if (!mem_diag_on()) return;
    static _Atomic unsigned seen;
    if (atomic_fetch_or(&seen, 1u << stage) & (1u << stage)) return;
    VKLOG("[memdiag] zero-copy failed at %s: %s=%d, size=%llu, page_size=%d", name, kind, error, (unsigned long long)size, getpagesize());
}
static void mem_diag_note(unsigned phase, uint64_t start, uint64_t bytes) {
    static const char *const names[] = {"completion-wait", "cpu-to-gpu", "gpu-to-cpu", "pool-flush", "pool-invalidate", "merge-scan", "sync-scan", "sync-protect", "sync-upload", "sync-baseline"};
    static _Thread_local struct { uint64_t calls, ns, bytes, last; } stats[10];
    uint64_t end = mem_diag_ns(), elapsed = end - start;
    stats[phase].calls++; stats[phase].ns += elapsed; stats[phase].bytes += bytes;
    if (stats[phase].calls > 3 && end - stats[phase].last < 1000000000ull) return;
    uint64_t faults, preps; nvn_dirty_stats(&faults, &preps);
    // These page counts are process-wide, may overlap other threads, and are not SIGSEGV event counts.
    VKLOG("[memdiag] %s: last %.2f ms / %.2f MiB, mean %.2f ms / %.2f MiB (%llu calls); process fault-released-pages=%llu prep-pages=%llu",
          names[phase], elapsed / 1e6, bytes / 1048576.0, stats[phase].ns / 1e6 / stats[phase].calls,
          stats[phase].bytes / 1048576.0 / stats[phase].calls, (unsigned long long)stats[phase].calls,
          (unsigned long long)faults, (unsigned long long)preps);
    stats[phase].last = end;
}

static void mem_diag_copyback(uint64_t total, uint64_t invalidate, uint64_t calls, uint64_t bytes) {
    static _Thread_local uint64_t n, last, total_ns, invalidate_ns, total_bytes;
    n++; total_ns += total; invalidate_ns += invalidate; total_bytes += bytes;
    uint64_t now = mem_diag_ns(); if (n > 3 && now - last < 1000000000ull) return;
    last = now;
    // Invalidation includes its existing wrapper diagnostics; bytes are logical ranges, not allocation padding.
    VKLOG("[memdiag] copyback-breakdown: last total %.2f ms, invalidate %.2f ms (%.1f%%, %llu calls / %.2f MiB), other %.2f ms; mean total %.2f ms, invalidate %.2f ms (%.1f%%, %.2f MiB), %llu submissions",
        total / 1e6, invalidate / 1e6, total ? 100.0 * invalidate / total : 0.0,
        (unsigned long long)calls, bytes / 1048576.0, (total - invalidate) / 1e6,
        total_ns / 1e6 / n, invalidate_ns / 1e6 / n, total_ns ? 100.0 * invalidate_ns / total_ns : 0.0,
        total_bytes / 1048576.0 / n, (unsigned long long)n);
}

static void mem_diag_baselines(const uint64_t count[4], const uint64_t bytes[4]) {
    static _Thread_local uint64_t calls, last, total_count[4], total_bytes[4];
    for (int i = 0; i < 4; i++) { total_count[i] += count[i]; total_bytes[i] += bytes[i]; }
    uint64_t now = mem_diag_ns(); if (++calls > 3 && now - last < 1000000000ull) return;
    last = now;
    static const char *const names[] = {"resync", "untracked", "incomplete-uncached", "incomplete-other"};
    for (int i = 0; i < 4; i++) VKLOG("[memdiag] baseline-reason %s: last %llu copies / %.2f MiB; total %llu copies / %.2f MiB (%llu syncs)",
        names[i], (unsigned long long)count[i], bytes[i] / 1048576.0, (unsigned long long)total_count[i], total_bytes[i] / 1048576.0, (unsigned long long)calls);
}

uint32_t vk_mem_type(uint32_t bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags avoid) {
    for (uint32_t i = 0; i < V.mem.memoryTypeCount; i++)
        if ((bits >> i & 1) && (V.mem.memoryTypes[i].propertyFlags & want) == want && !(V.mem.memoryTypes[i].propertyFlags & avoid)) return i;
    for (uint32_t i = 0; i < V.mem.memoryTypeCount; i++) if ((bits >> i & 1) && (V.mem.memoryTypes[i].propertyFlags & want) == want) return i;
    return UINT32_MAX;
}
static void mem_diag_pool(uint64_t size, uint32_t bits, uint32_t selected) {
    if (!mem_diag_on()) return;
    VkMemoryPropertyFlags flags = V.mem.memoryTypes[selected].propertyFlags;
    uint32_t cached = vk_mem_type(bits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT, 0);
    VKLOG("[memdiag] copied buffer %.2f MiB: allowed-types %#x, selected type %u flags %#x (host-cached %s); cached candidate %d (candidate lookup only)",
        size / 1048576.0, bits, selected, flags, flags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT ? "yes" : "no", cached == UINT32_MAX ? -1 : (int)cached);
}

static int has_ext(const VkExtensionProperties *e, uint32_t n, const char *name) { for (uint32_t i = 0; i < n; i++) if (!strcmp(e[i].extensionName, name)) return 1; return 0; }
static int is_on(const char *const *on, uint32_t n, const char *name) { for (uint32_t i = 0; i < n; i++) if (!strcmp(on[i], name)) return 1; return 0; }
// a feature struct as vk_init queries it (sType, pNext, then VkBool32s; the largest, descriptor indexing, has 20); featx: its VkBool32s, all off if it is not chained
typedef struct { VkBaseOutStructure h; VkBool32 b[24]; } featx_t;
static VkBool32 *featx(featx_t *x, uint32_t n, VkStructureType s) { static VkBool32 off[24]; for (uint32_t i = 0; i < n; i++) if (x[i].h.sType == s) return x[i].b; return off; }   // (off: only 0 is written to it)

static void completion_start(void);
static void memlog_start(void);
static void slots_init(void);
static VKAPI_ATTR VkBool32 VKAPI_CALL vk_validation_msg(VkDebugUtilsMessageSeverityFlagBitsEXT sev, VkDebugUtilsMessageTypeFlagsEXT type, const VkDebugUtilsMessengerCallbackDataEXT *d, void *u) {
    (void)type; (void)u;   // each distinct message ID logged its first 3 times
    enum { NID = 512 }; static int32_t ids[NID]; static uint8_t cnt[NID]; static int nid; static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&mu); int k = 0; for (; k < nid; k++) if (ids[k] == d->messageIdNumber) break;
    if (k == nid && nid < NID) ids[nid++] = d->messageIdNumber;
    int show = k < NID && cnt[k] < 3; if (k < NID && cnt[k] < 255) cnt[k]++; pthread_mutex_unlock(&mu);
    if (show) VKLOG("[RED] validation %s: %s", sev & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT ? "error" : "warning", d->pMessage);
    return VK_FALSE;
}

// Whether a driver offers a Vulkan 1.3 GPU (DM_VK_DRIVER: a Turnip built for another Adreno generation loads and then has none)
static int drv_has_gpu(PFN_vkGetInstanceProcAddr g) {
    PFN_vkCreateInstance ci = (PFN_vkCreateInstance)g(NULL, "vkCreateInstance"); VkInstance in; int ok = 0;
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "dmhost", 1, "nxnative", 1, VK_API_VERSION_1_3};
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, 0, NULL};
    if (!ci || ci(&ici, NULL, &in)) return 0;
    PFN_vkEnumeratePhysicalDevices ep = (PFN_vkEnumeratePhysicalDevices)g(in, "vkEnumeratePhysicalDevices");
    PFN_vkGetPhysicalDeviceProperties gp = (PFN_vkGetPhysicalDeviceProperties)g(in, "vkGetPhysicalDeviceProperties");
    PFN_vkDestroyInstance di = (PFN_vkDestroyInstance)g(in, "vkDestroyInstance");
    VkPhysicalDevice pd[8]; uint32_t n = 8;
    if (ep && gp && ep(in, &n, pd) >= 0) for (uint32_t i = 0; i < n && !ok; i++) { VkPhysicalDeviceProperties p; gp(pd[i], &p); ok = p.apiVersion >= VK_API_VERSION_1_3;
        VKLOG("DM_VK_DRIVER: %s, Vulkan %u.%u, driver version 0x%x", p.deviceName, VK_API_VERSION_MAJOR(p.apiVersion), VK_API_VERSION_MINOR(p.apiVersion), p.driverVersion); }
    if (di) di(in, NULL);
    return ok;
}

// The frame rate counter's driver row (g_vk_driver), from the driver the quirk table named (g_vk_gpu, vk_driver_kind): "TURNIP 27.0.0", "QCOM 512.676.53",
// a short vendor name or "ID <vendor id>" with the version decoded as the GPU log line does
static void driver_row(void) {
    const char *kind = vk_driver_kind(); uint32_t d = V.props.driverVersion, vid = V.props.vendorID; unsigned mj, mn, pt;
    if (!strcmp(kind, "turnip")) {   // driverInfo ("Mesa 27.0.0-devel (git-2648b2059f)") has the release; the numeric version (26.99.99) is Mesa's encoding of a development build
        for (const char *c = g_vk_gpu.info; *c; c++)
            if (*c >= '0' && *c <= '9' && (c == g_vk_gpu.info || c[-1] < '0' || c[-1] > '9') && sscanf(c, "%u.%u.%u", &mj, &mn, &pt) == 3) {
                snprintf(g_vk_driver, sizeof g_vk_driver, "TURNIP %u.%u.%u", mj, mn, pt); return; }
    }
    const char *nm = !strcmp(kind, "turnip") ? "TURNIP" : vid == 0x5143 ? "QCOM" : vid == 0x13B5 ? "ARM" : vid == 0x1010 ? "IMG" : vid == 0x10DE ? "NVIDIA" : vid == 0x1002 ? "AMD" : vid == 0x8086 ? "INTEL" : NULL;
    if (nm) snprintf(g_vk_driver, sizeof g_vk_driver, "%s %u.%u.%u", nm, d >> 22, d >> 12 & 0x3ff, d & 0xfff);
    else snprintf(g_vk_driver, sizeof g_vk_driver, "ID %04X %u.%u.%u", vid & 0xffff, d >> 22, d >> 12 & 0x3ff, d & 0xfff);
}

void vk_init(void) {
    static int done; if (done) return; done = 1;
    // DM_VK_DRIVER=<library>: a Vulkan driver the APK carries (Mesa's Turnip for Adreno; porter --vulkan-driver), loaded through libadrenotools (BSD-2-Clause), which the
    // APK carries beside it with its hook libraries: a second copy of the system's loader in a linker namespace of its own, whose driver is this library. The loader keeps
    // making the surface and the swapchain, which Turnip on Android has none of (the platform loader makes them over VK_ANDROID_native_buffer). TOTKDroid, a port of Tears
    // of the Kingdom 1.4.3 that also replays NVN on Vulkan, measured its Great Sky Island forest at GPU 16-17 ms a frame on Turnip on an Adreno 830 (docs/FPS-2026-10-31.md),
    // against 22-27 ms here on Qualcomm's driver. A driver that does not load, or offers no Vulkan 1.3 GPU, leaves the system's
    const char *drv = getenv("DM_VK_DRIVER"); void *lib = NULL;
    if (drv && *drv) {
        Dl_info di; char dir[512] = "", dirs[520] = "";   // the APK's extracted libraries (mkapk.py: extractNativeLibs), where adrenotools finds its hooks and the driver
        if (dladdr((void *)vk_init, &di) && di.dli_fname && strrchr(di.dli_fname, '/')) {
            snprintf(dir, sizeof dir, "%.*s", (int)(strrchr(di.dli_fname, '/') - di.dli_fname), di.dli_fname); snprintf(dirs, sizeof dirs, "%s/", dir); }
        void *at = dlopen("libadrenotools.so", RTLD_NOW | RTLD_LOCAL);
        void *(*open_vk)(int, int, const char *, const char *, const char *, const char *, const char *, void **) =
            at ? (void *(*)(int, int, const char *, const char *, const char *, const char *, const char *, void **))dlsym(at, "adrenotools_open_libvulkan") : NULL;
        if (!open_vk || !*dir) VKLOG("[RED] DM_VK_DRIVER %s: no libadrenotools in the APK (%s); the system's driver instead", drv, at ? "no adrenotools_open_libvulkan" : dlerror());
        else if (!(lib = open_vk(RTLD_NOW | RTLD_LOCAL, 1 /* ADRENOTOOLS_DRIVER_CUSTOM */, NULL, dir, dirs, drv, NULL, NULL)))
            VKLOG("[RED] DM_VK_DRIVER %s: adrenotools could not load it from %s; the system's driver instead", drv, dir);
        else if (!(p_vkGetInstanceProcAddr = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr")) || !drv_has_gpu(p_vkGetInstanceProcAddr)) {
            VKLOG("[RED] DM_VK_DRIVER %s: no Vulkan 1.3 GPU through it; the system's driver instead", drv); lib = NULL; }   // (left loaded: a driver does not always unload cleanly)
        else VKLOG("Vulkan driver %s through adrenotools, not the system's (%s)", drv, dir);
    }
    if (!lib) {
        if (!(lib = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL))) die("[vk] libvulkan.so: %s", dlerror());
        p_vkGetInstanceProcAddr = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr");
    }
    vkCreateInstance = (PFN_vkCreateInstance)p_vkGetInstanceProcAddr(NULL, "vkCreateInstance");
    const char *iext[] = {"VK_KHR_surface", "VK_KHR_android_surface", "VK_EXT_debug_utils"};
    VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "dmhost", 1, "nxnative", 1, VK_API_VERSION_1_3};
    // DM_VK_VALIDATE=1: Khronos's validation layer, which the APK carries only when built with it (mkapk.py --extra-so); its messages go to the log
    int validate = getenv("DM_VK_VALIDATE") && atoi(getenv("DM_VK_VALIDATE"));
    const char *layers[] = {"VK_LAYER_KHRONOS_validation"};
    VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, validate ? 1u : 0u, layers, validate ? 3u : 2u, iext};
    VkResult ir = vkCreateInstance(&ici, NULL, &V.inst);
    if (ir && validate) { VKLOG("[RED] validation layer not available (%d): running without it", ir); validate = 0; ici.enabledLayerCount = 0; ici.enabledExtensionCount = 2; ir = vkCreateInstance(&ici, NULL, &V.inst); }
    VKCHK(ir);
    if (validate) {
        PFN_vkCreateDebugUtilsMessengerEXT mk = (PFN_vkCreateDebugUtilsMessengerEXT)p_vkGetInstanceProcAddr(V.inst, "vkCreateDebugUtilsMessengerEXT");
        VkDebugUtilsMessengerCreateInfoEXT mi = {VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT, NULL, 0,
            VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
            VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT, vk_validation_msg, NULL};
        VkDebugUtilsMessengerEXT m; if (mk && !mk(V.inst, &mi, NULL, &m)) VKLOG("validation layer on");
    }
#define VK_LOADI(f) f = (PFN_##f)p_vkGetInstanceProcAddr(V.inst, #f);
    VK_FNS(VK_LOADI)
    uint32_t n = 1; VKCHK(vkEnumeratePhysicalDevices(V.inst, &n, &V.pd)); if (!n) die("[vk] no GPU");
    vkGetPhysicalDeviceProperties(V.pd, &V.props); vkGetPhysicalDeviceMemoryProperties(V.pd, &V.mem);
    // the device names itself before any check below can stop: a Moto g 5G 2024's log (Adreno 619) ended at the timeline check with no GPU or driver named.
    // driver: as Qualcomm encodes it (VK_MAKE_VERSION: 512.530.0), with the raw value for other vendors
    { uint32_t d = V.props.driverVersion;
      VKLOG("GPU %s (vendor %#x, device %#x), Vulkan %u.%u.%u, driver %u.%u.%u (%#x)", V.props.deviceName, V.props.vendorID, V.props.deviceID, VK_API_VERSION_MAJOR(V.props.apiVersion),
            VK_API_VERSION_MINOR(V.props.apiVersion), VK_API_VERSION_PATCH(V.props.apiVersion), d >> 22, d >> 12 & 0x3ff, d & 0xfff, d); }
    vk_quirks_init(V.pd, &V.props);   // the driver and its quirk table (gfx_vk_quirks.c), before anything that depends on them
    driver_row();
    uint32_t qn = 0; vkGetPhysicalDeviceQueueFamilyProperties(V.pd, &qn, NULL);
    VkQueueFamilyProperties qp[16]; if (qn > 16) qn = 16; vkGetPhysicalDeviceQueueFamilyProperties(V.pd, &qn, qp);
    V.qf = 0; while (V.qf < qn && (qp[V.qf].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) != (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) V.qf++;
    if (V.qf == qn) die("[vk] no graphics + compute queue");
    uint32_t ne = 0; vkEnumerateDeviceExtensionProperties(V.pd, NULL, &ne, NULL);
    VkExtensionProperties *ex = calloc(ne, sizeof *ex); vkEnumerateDeviceExtensionProperties(V.pd, NULL, &ne, ex);
    const char *want[] = {"VK_KHR_swapchain", "VK_ANDROID_external_memory_android_hardware_buffer", "VK_EXT_queue_family_foreign", "VK_EXT_custom_border_color",
                          "VK_EXT_robustness2", "VK_EXT_depth_clip_control", "VK_EXT_provoking_vertex", "VK_EXT_index_type_uint8", "VK_EXT_transform_feedback",
                          "VK_GOOGLE_display_timing"};
    const char *on[64]; uint32_t non = 0;
    for (unsigned i = 0; i < sizeof want / sizeof *want; i++) if (has_ext(ex, ne, want[i])) on[non++] = want[i]; else VKLOG("device has no %s", want[i]);
    // NVN vertex streams step per N instances (gfx_vk_exec.c build_pipeline's divisor state): VK_EXT_vertex_attribute_divisor, or the KHR one (core in Vulkan 1.4, the same
    // structures and type values) on a device that offers only that (the Mali-G715). Not enabled before, while pipelines chained its state all the same (invalid usage)
    const char *div_ext = has_ext(ex, ne, "VK_EXT_vertex_attribute_divisor") ? "VK_EXT_vertex_attribute_divisor" : has_ext(ex, ne, "VK_KHR_vertex_attribute_divisor") ? "VK_KHR_vertex_attribute_divisor" : NULL;
    if (div_ext) on[non++] = div_ext;
    // A Vulkan 1.1 or 1.2 device (Legion Y700 2023, Adreno 730: its stock driver reports 1.1) has what the replay uses from 1.2 / 1.3 as extensions: they are enabled
    // when present, so the features chained below and the functions loaded by their KHR names are valid there. A 1.3 device needs none of them
    int v12 = V.props.apiVersion >= VK_API_VERSION_1_2, v13 = V.props.apiVersion >= VK_API_VERSION_1_3; uint32_t npromo = 0;
    static const char *promo12[] = {"VK_KHR_create_renderpass2", "VK_KHR_imageless_framebuffer", "VK_KHR_image_format_list", "VK_KHR_depth_stencil_resolve", "VK_KHR_timeline_semaphore",
        "VK_KHR_shader_float16_int8", "VK_KHR_8bit_storage", "VK_EXT_descriptor_indexing", "VK_EXT_scalar_block_layout", "VK_KHR_uniform_buffer_standard_layout",
        "VK_KHR_shader_float_controls", "VK_KHR_spirv_1_4", "VK_KHR_vulkan_memory_model", "VK_KHR_separate_depth_stencil_layouts", "VK_EXT_host_query_reset",
        "VK_KHR_sampler_mirror_clamp_to_edge", "VK_KHR_draw_indirect_count", "VK_KHR_buffer_device_address", "VK_EXT_shader_viewport_index_layer", "VK_EXT_sampler_filter_minmax",
        "VK_KHR_shader_subgroup_extended_types", "VK_KHR_shader_atomic_int64", "VK_KHR_driver_properties"};
    static const char *promo13[] = {"VK_EXT_image_robustness", "VK_KHR_dynamic_rendering", "VK_KHR_synchronization2", "VK_EXT_shader_demote_to_helper_invocation",
        "VK_EXT_subgroup_size_control", "VK_KHR_copy_commands2", "VK_KHR_maintenance4", "VK_KHR_format_feature_flags2", "VK_EXT_extended_dynamic_state",
        "VK_KHR_zero_initialize_workgroup_memory", "VK_KHR_shader_terminate_invocation", "VK_EXT_inline_uniform_block", "VK_EXT_pipeline_creation_cache_control",
        "VK_EXT_texel_buffer_alignment", "VK_EXT_4444_formats", "VK_KHR_shader_integer_dot_product", "VK_EXT_private_data"};
    for (unsigned i = 0; !v12 && i < sizeof promo12 / sizeof *promo12 && non < 64; i++) if (has_ext(ex, ne, promo12[i])) { on[non++] = promo12[i]; npromo++; }
    for (unsigned i = 0; !v13 && i < sizeof promo13 / sizeof *promo13 && non < 64; i++) if (has_ext(ex, ne, promo13[i])) { on[non++] = promo13[i]; npromo++; }
    // the translator declares ViewportIndex outputs with the extension's capability (ShaderViewportIndexLayerEXT), which needs the extension enabled on 1.2 as well
    if (v12 && non < 64 && has_ext(ex, ne, "VK_EXT_shader_viewport_index_layer")) on[non++] = "VK_EXT_shader_viewport_index_layer";
    // features: what the replay uses when the device has it. VkPhysicalDeviceVulkan11/12/13Features are valid only on a 1.2 / 1.3 device (a 1.1 driver ignores
    // them and nothing would be enabled); below that, the same features come through Vulkan 1.1's own structs and those of the extensions enabled above (xf)
    static const struct { const char *ext; VkStructureType s; } XF[] = {   // ext NULL: Vulkan 1.1 core, VkPhysicalDeviceVulkan11Features's members
        {NULL, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES}, {NULL, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES},
        {NULL, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VARIABLE_POINTERS_FEATURES}, {NULL, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROTECTED_MEMORY_FEATURES},
        {NULL, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLER_YCBCR_CONVERSION_FEATURES}, {NULL, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES},
        {"VK_KHR_imageless_framebuffer", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGELESS_FRAMEBUFFER_FEATURES}, {"VK_KHR_timeline_semaphore", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES},
        {"VK_KHR_shader_float16_int8", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES}, {"VK_KHR_8bit_storage", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_8BIT_STORAGE_FEATURES},
        {"VK_EXT_descriptor_indexing", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES}, {"VK_EXT_scalar_block_layout", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SCALAR_BLOCK_LAYOUT_FEATURES},
        {"VK_KHR_uniform_buffer_standard_layout", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_UNIFORM_BUFFER_STANDARD_LAYOUT_FEATURES}, {"VK_KHR_vulkan_memory_model", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_MEMORY_MODEL_FEATURES},
        {"VK_KHR_separate_depth_stencil_layouts", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SEPARATE_DEPTH_STENCIL_LAYOUTS_FEATURES}, {"VK_EXT_host_query_reset", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_QUERY_RESET_FEATURES},
        {"VK_KHR_buffer_device_address", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES}, {"VK_KHR_shader_subgroup_extended_types", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_SUBGROUP_EXTENDED_TYPES_FEATURES},
        {"VK_KHR_shader_atomic_int64", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_INT64_FEATURES},   // (mirror clamp, indirect count, minmax, viewport layer: the extension is the feature)
        {"VK_KHR_dynamic_rendering", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES}, {"VK_KHR_synchronization2", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES},
        {"VK_EXT_shader_demote_to_helper_invocation", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DEMOTE_TO_HELPER_INVOCATION_FEATURES}, {"VK_EXT_subgroup_size_control", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES},
        {"VK_KHR_maintenance4", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_4_FEATURES}, {"VK_KHR_zero_initialize_workgroup_memory", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ZERO_INITIALIZE_WORKGROUP_MEMORY_FEATURES},
        {"VK_KHR_shader_terminate_invocation", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_TERMINATE_INVOCATION_FEATURES}, {"VK_EXT_inline_uniform_block", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_INLINE_UNIFORM_BLOCK_FEATURES},
        {"VK_EXT_pipeline_creation_cache_control", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_CREATION_CACHE_CONTROL_FEATURES}, {"VK_KHR_shader_integer_dot_product", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_INTEGER_DOT_PRODUCT_FEATURES},
        {"VK_EXT_private_data", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRIVATE_DATA_FEATURES},
        {"VK_EXT_texel_buffer_alignment", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TEXEL_BUFFER_ALIGNMENT_FEATURES_EXT}};   // (VK_EXT_image_robustness: robustImageAccess stays off, as on 1.3)
    uint32_t nxf = sizeof XF / sizeof *XF; featx_t xf[sizeof XF / sizeof *XF]; memset(xf, 0, sizeof xf); VkBaseOutStructure *xs = NULL;
    for (int i = (int)nxf - 1; i >= 0; i--) if (XF[i].ext ? is_on(on, non, XF[i].ext) : !v12) { xf[i].h.sType = XF[i].s; xf[i].h.pNext = xs; xs = &xf[i].h; }
    VkPhysicalDeviceVulkan13Features f13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, xs};
    VkPhysicalDeviceVulkan12Features f12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, v13 ? (void *)&f13 : xs};
    VkPhysicalDeviceVulkan11Features f11 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, &f12};
    VkPhysicalDeviceFeatures2 ff = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, v12 ? (void *)&f11 : xs};
    vkGetPhysicalDeviceFeatures2(V.pd, &ff);
    // without timeline semaphores (Vulkan 1.1 drivers: the Adreno 618 / 619 of 2021, 512.530) each submission signals a fence of a ring instead (slots_init).
    // DM_VK_X_FENCES=1 (start-up): the fences on a device that has them; with DM_VK_X_BC_CPU=1 below, a device of today stands in for those drivers
    { const char *e = getenv("DM_VK_X_FENCES");
      V.has_timeline = (v12 ? f12.timelineSemaphore : featx(xf, nxf, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES)[0]) && !(e && atoi(e)); }
    if (!V.has_timeline) VKLOG("no timeline semaphores (Vulkan 1.2 or VK_KHR_timeline_semaphore): submissions signal fences");
    // dynamic rendering is 1.3 or its extension with the feature on; a loaded pointer does not tell, since the loader hands out a trampoline for core functions the driver lacks
    V.has_dynrender = v13 ? f13.dynamicRendering : featx(xf, nxf, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES)[0];
    // imageless framebuffers need render pass 2 (gfx_vk_exec.c rp_get): core in 1.2, else its extension
    V.has_draw_count = v12 ? f12.drawIndirectCount : is_on(on, non, "VK_KHR_draw_indirect_count");
    V.has_imageless = v12 ? f12.imagelessFramebuffer : featx(xf, nxf, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGELESS_FRAMEBUFFER_FEATURES)[0] && is_on(on, non, "VK_KHR_create_renderpass2");
    V.has_vp_out = is_on(on, non, "VK_EXT_shader_viewport_index_layer");
    if (!V.has_vp_out) VKLOG("no VK_EXT_shader_viewport_index_layer: vertex shaders' ViewportIndex outputs are dropped");
    if (!V.has_imageless && !V.has_dynrender) die("[vk] the device has neither dynamic rendering nor imageless framebuffers with render pass 2: passes cannot be begun");
    if (!v13) VKLOG("Vulkan %u.%u device: %u extensions enabled for the features promoted to 1.2 / 1.3; dynamic rendering %s", VK_API_VERSION_MAJOR(V.props.apiVersion),
                    VK_API_VERSION_MINOR(V.props.apiVersion), npromo, V.has_dynrender ? "yes" : "no (render pass objects only)");
    VkPhysicalDeviceCustomBorderColorFeaturesEXT fcb = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT};
    VkPhysicalDeviceRobustness2FeaturesEXT fr2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT, &fcb};
    VkPhysicalDeviceDepthClipControlFeaturesEXT fdc = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_CLIP_CONTROL_FEATURES_EXT, &fr2};
    VkPhysicalDeviceIndexTypeUint8FeaturesEXT fu8 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_INDEX_TYPE_UINT8_FEATURES_EXT, &fdc};
    VkPhysicalDeviceTransformFeedbackFeaturesEXT fxf = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT, &fu8};
    VkPhysicalDeviceVertexAttributeDivisorFeaturesEXT fdv = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_FEATURES_EXT, &fxf};
    VkPhysicalDeviceFeatures2 fx = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &fdv};
    vkGetPhysicalDeviceFeatures2(V.pd, &fx);
    V.has_divisor = div_ext && fdv.vertexAttributeInstanceRateDivisor;
    if (!V.has_divisor) VKLOG("no vertexAttributeInstanceRateDivisor (%s): vertex streams stepping per N > 1 instances are read per instance", div_ext ? div_ext : "no vertex attribute divisor extension");
    else if (div_ext[3] == 'K') {   // the KHR one says whether a draw may start past instance 0 with such a stream (the EXT one always may)
        VkPhysicalDeviceVertexAttributeDivisorPropertiesKHR dvp = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VERTEX_ATTRIBUTE_DIVISOR_PROPERTIES_KHR};
        VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &dvp}; vkGetPhysicalDeviceProperties2(V.pd, &p2);
        VKLOG("%svertex streams stepping per N instances: VK_KHR_vertex_attribute_divisor%s", dvp.supportsNonZeroFirstInstance ? "" : "[RED] ",
              dvp.supportsNonZeroFirstInstance ? "" : ", without supportsNonZeroFirstInstance: a draw with such a stream past instance 0 reads elements counted from instance 0");
    }
    // transform feedback (NVN BeginTransformFeedback; gfx_vk_exec.c xfb_*): Xenoblade Chronicles 3 captures particle state with it
    V.has_xfb = fxf.transformFeedback && has_ext(ex, ne, "VK_EXT_transform_feedback"); fxf.geometryStreams = 0;
    int robust = 0; { const char *e = getenv("DM_VK_ROBUST"); robust = e ? atoi(e) : 0; }   // DM_VK_ROBUST (start-up, A/B): 1 robust buffer access, 2 also robust image access and robustness2's
    if (robust < 2) { fr2.robustBufferAccess2 = 0; fr2.robustImageAccess2 = 0; }   // nullDescriptor only: unbound slots read 0 without a dummy
    V.has_custom_border = fcb.customBorderColors && has_ext(ex, ne, "VK_EXT_custom_border_color");
    V.has_robust2 = fr2.nullDescriptor && has_ext(ex, ne, "VK_EXT_robustness2");
    V.has_depth_clip_ctl = fdc.depthClipControl && has_ext(ex, ne, "VK_EXT_depth_clip_control");
    V.has_dtiming = has_ext(ex, ne, "VK_GOOGLE_display_timing");   // frame pacing on the display (gfx_vk_present.c pace_*)
    V.has_bc = ff.features.textureCompressionBC; V.has_astc = ff.features.textureCompressionASTC_LDR; V.has_gs = ff.features.geometryShader;
    V.has_hqreset = v12 ? f12.hostQueryReset : featx(xf, nxf, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_QUERY_RESET_FEATURES)[0];
    V.oq_precise = ff.features.occlusionQueryPrecise;
    V.has_gs_pointsize = ff.features.shaderTessellationAndGeometryPointSize;
    { const char *e = getenv("DM_VK_X_BC_CPU"); if (e && atoi(e)) V.has_bc = 0; }   // (start-up) BC textures decoded on the CPU as on a device without them (gfx_vk_tex.c bc_decode)
    V.max_aniso = ff.features.samplerAnisotropy ? fminf(16, V.props.limits.maxSamplerAnisotropy) : 1;
    // subgroups: where the shaders' votes, ballots and shuffles may run; a module whose stage lacks them runs as subgroups of one invocation (gfx_vk_shader.c, spv_one_lane).
    // Turnip lists graphics stages and quad operations only on a GPU with getfiberid (tu_device.cc): the Adreno 7xx have it, the Adreno 650 (a6xx gen3) not (compute alone).
    // DM_VK_SUBGROUP_PIN=<lanes> (start-up): game pipelines' fragment and compute stages run at that subgroup size (VkPipelineShaderStageRequiredSubgroupSizeCreateInfo)
    // where requiredSubgroupSizeStages allows it; by default the driver picks per pipeline (Turnip on Adreno 6xx / 7xx: 64 or 128, only those two stages pinnable)
    { VkPhysicalDeviceTexelBufferAlignmentProperties tba = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TEXEL_BUFFER_ALIGNMENT_PROPERTIES};
      VkPhysicalDeviceSubgroupSizeControlProperties sc = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_PROPERTIES};
      VkPhysicalDeviceSubgroupProperties sg = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES, v13 || has_ext(ex, ne, "VK_EXT_subgroup_size_control") ? (void *)&sc : NULL};
      if (v13 || has_ext(ex, ne, "VK_EXT_texel_buffer_alignment")) {
          tba.pNext = (void *)sg.pNext;
          sg.pNext = (void *)&tba;
      }
      VkPhysicalDeviceProperties2 p2 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &sg}; vkGetPhysicalDeviceProperties2(V.pd, &p2);
      int tbuf_feat = v13 || featx(xf, nxf, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TEXEL_BUFFER_ALIGNMENT_FEATURES_EXT)[0];   // on 1.1/1.2 the relaxed offsets are valid only with the feature enabled (VUID-VkBufferViewCreateInfo-offset-02749); without it V.tbuf_* stay 0 and minTexelBufferOffsetAlignment applies
      if (tbuf_feat) {
          V.tbuf_align_uniform = tba.uniformTexelBufferOffsetAlignmentBytes;
          V.tbuf_single_uniform = tba.uniformTexelBufferOffsetSingleTexelAlignment;
          V.tbuf_align_storage = tba.storageTexelBufferOffsetAlignmentBytes;
          V.tbuf_single_storage = tba.storageTexelBufferOffsetSingleTexelAlignment;
          VKLOG("texel buffer alignment: uniform %llu B (single: %s), storage %llu B (single: %s), minTexelBufferOffsetAlignment %llu B",
                (unsigned long long)V.tbuf_align_uniform, V.tbuf_single_uniform ? "yes" : "no",
                (unsigned long long)V.tbuf_align_storage, V.tbuf_single_storage ? "yes" : "no",
                (unsigned long long)V.props.limits.minTexelBufferOffsetAlignment);
          // DM_VK_X_TBUF_SINGLE=0 (start-up): the single-texel offsets are not used, so a buffer texture at an offset under the alignment is read from a copy (gfx_vk_tex.c
          // vk_tbuf_view), as on a driver without them. Issue #707: Fire Emblem: Three Houses' eye tables sit 32 bytes past a multiple of 64; the Adreno 830 has no single-texel
          // offsets and reads them from the copy with clean faces, an Adreno 840 shows black squares and noise on the faces: this tells whether its direct views are the cause
          const char *e = getenv("DM_VK_X_TBUF_SINGLE");
          if (e && !atoi(e) && (V.tbuf_single_uniform || V.tbuf_single_storage)) {
              V.tbuf_single_uniform = V.tbuf_single_storage = 0;
              VKLOG("texel buffer single-texel offsets not used (DM_VK_X_TBUF_SINGLE=0): buffer textures under the alignment are read from a copy");
          }
      }
      int ctl = v13 ? f13.subgroupSizeControl : featx(xf, nxf, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES)[0];   // (enabled below with the rest of the chain)
      V.sg_size = sg.subgroupSize; V.sg_stages = sg.supportedStages; V.sg_ops = sg.supportedOperations; V.sg_quad_all = sg.quadOperationsInAllStages;
      V.sg_min = sc.minSubgroupSize ? sc.minSubgroupSize : sg.subgroupSize; V.sg_max = sc.maxSubgroupSize ? sc.maxSubgroupSize : sg.subgroupSize; V.sg_maxwgs = sc.maxComputeWorkgroupSubgroups;
      uint32_t pinnable = ctl ? sc.requiredSubgroupSizeStages : 0, st = pinnable & (VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT);
      VKLOG("subgroups: size %u (%u-%u), stages %#x, ops %#x, quad all stages %s, pinnable %#x", V.sg_size, V.sg_min, V.sg_max, V.sg_stages, V.sg_ops, V.sg_quad_all ? "yes" : "no", pinnable);
      const char *e = getenv("DM_VK_SUBGROUP_PIN"); uint32_t pin = e ? (uint32_t)atoi(e) : 0;
      if (pin && (!st || (pin & (pin - 1)) || pin < V.sg_min || pin > V.sg_max)) VKLOG("[RED] DM_VK_SUBGROUP_PIN=%u: the device cannot pin fragment or compute shaders to it (sizes %u-%u, pinnable stages %#x): the driver picks", pin, V.sg_min, V.sg_max, pinnable);
      else if (pin) { V.sg_pin_stages = st; V.sg_pin = (VkPipelineShaderStageRequiredSubgroupSizeCreateInfo){VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO, NULL, pin};
                      VKLOG("subgroups: stages %#x pinned to %u lanes (DM_VK_SUBGROUP_PIN)", st, pin); } }
    // enable: everything the shaders may use that the device has
    VkPhysicalDeviceFeatures en = ff.features; en.robustBufferAccess = 0; en.shaderFloat64 = 0;
    // DM_VK_ROBUST=1 (start-up, A/B): robust buffer access, so a buffer, texel buffer or vertex read past its range reads 0 instead of faulting the GPU (a device lost)
    if (robust && ff.features.robustBufferAccess) { en.robustBufferAccess = 1; VKLOG("robust buffer access on (DM_VK_ROBUST)%s", robust >= 2 ? ", with robust image access and robustness2 where the device has them" : ""); }
    else fr2.robustBufferAccess2 = 0;   // (robustBufferAccess2 needs robustBufferAccess)
    f12.bufferDeviceAddressCaptureReplay = 0; f12.bufferDeviceAddressMultiDevice = 0;
    featx(xf, nxf, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES)[1] = featx(xf, nxf, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES)[2] = 0;   // (its extension's: the same two)
    if (robust < 2) f13.robustImageAccess = 0;
    fcb.pNext = NULL; fr2.pNext = V.has_custom_border ? (void *)&fcb : NULL; fdc.pNext = V.has_robust2 ? (void *)&fr2 : (V.has_custom_border ? (void *)&fcb : NULL);
    fu8.pNext = V.has_depth_clip_ctl ? (void *)&fdc : fdc.pNext;
    fxf.pNext = &fu8;
    VkBaseOutStructure *t = ff.pNext; while (t->pNext) t = t->pNext;   // the queried chain (core / promoted features), then the extensions'
    fdv.pNext = V.has_xfb ? (void *)&fxf : (void *)&fu8;
    t->pNext = V.has_divisor ? (VkBaseOutStructure *)&fdv : V.has_xfb ? (VkBaseOutStructure *)&fxf : (VkBaseOutStructure *)&fu8;
    VkPhysicalDeviceFeatures2 enf = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, ff.pNext, en};
    float prio = 1;
    VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, V.qf, 1, &prio};
    VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &enf, 0, 1, &qci, 0, NULL, non, on, NULL};
    VKCHK(vkCreateDevice(V.pd, &dci, NULL, &V.dev));
    vkGetDeviceProcAddr = (PFN_vkGetDeviceProcAddr)p_vkGetInstanceProcAddr(V.inst, "vkGetDeviceProcAddr");
#define VK_LOADD(f) f = (PFN_##f)vkGetDeviceProcAddr(V.dev, #f); if (!f) f = (PFN_##f)vkGetDeviceProcAddr(V.dev, #f "KHR"); if (!f) f = (PFN_##f)vkGetDeviceProcAddr(V.dev, #f "EXT"); if (!f) f = (PFN_##f)p_vkGetInstanceProcAddr(V.inst, #f);   // a promoted function by its extension's name (Vulkan 1.1 / 1.2 devices); EXT too: vkResetQueryPool comes from VK_EXT_host_query_reset, and the instance fallback's loader trampoline for it jumps to NULL on a Vulkan 1.1 driver (Adreno 730)
    VK_DEV_FNS(VK_LOADD)
    // A driver can report the timeline-semaphore feature (and Vulkan 1.3) and still export no vkWaitSemaphores: the emulator's ranchu / gfxstream driver does
    // (both the device and the instance dispatcher return null for it and for vkGetSemaphoreCounterValue), and the first wait then called address 0
    // (SIGSEGV pc=0, lr=wait_fence+0x70, thread 'dm-vk-complete', South Park: The Stick of Truth). The feature query is not proof the entry points load:
    // without them the fence ring is used for both the submit and the wait, which V.has_timeline decides.
    if (V.has_timeline && (!vkWaitSemaphores || !vkGetSemaphoreCounterValue)) {
        VKLOG("[vk] timeline semaphores reported but vkWaitSemaphores / vkGetSemaphoreCounterValue did not load: submissions signal fences");
        V.has_timeline = 0;
    }
    { void vk_dq_init(void); vk_dq_init(); }   // DM_VK_MT_REPLAY: the vkCmd* calls through the recorder thread (gfx_vk_dq.c)
    vkGetDeviceQueue(V.dev, V.qf, 0, &V.q);
    size_t dn = pcache_load(); free(ex);
    VKLOG("%s, Vulkan %u.%u, driver %#x; timeline semaphores %s, BC %s, ASTC %s, geometry shaders %s, nullDescriptor %s, custom border colours %s, depth clip control %s, transform feedback %s; pipeline cache %zu bytes",
          V.props.deviceName, VK_API_VERSION_MAJOR(V.props.apiVersion), VK_API_VERSION_MINOR(V.props.apiVersion), V.props.driverVersion, V.has_timeline ? "yes" : "no (fences)",
          V.has_bc ? "yes" : "no (decoded on the CPU)", V.has_astc ? "yes" : "no", V.has_gs ? "yes" : "no", V.has_robust2 ? "yes" : "no", V.has_custom_border ? "yes" : "no", V.has_depth_clip_ctl ? "yes" : "no", V.has_xfb ? "yes" : "no", dn);
    if (mem_diag_on()) VKLOG("[memdiag] enabled storage-image features: extended-formats %s, read-without-format %s, write-without-format %s",
        en.shaderStorageImageExtendedFormats ? "yes" : "no", en.shaderStorageImageReadWithoutFormat ? "yes" : "no", en.shaderStorageImageWriteWithoutFormat ? "yes" : "no");
    slots_init();
    completion_start();
    memlog_start();
    { void crash_handlers_check(const char *when); crash_handlers_check("after the Vulkan device was made"); }   // (again at present 600, gfx_vk_present.c: the shader compiler loads with the first pipelines)
}
const void *vk_sg_pin(VkShaderStageFlagBits stage, const uint32_t *local) {
    if (!(V.sg_pin_stages & stage)) return NULL;
    // a compute workgroup must fit in maxComputeWorkgroupSubgroups subgroups of the pinned size (VUID-VkPipelineShaderStageCreateInfo-pNext-02756): a larger one keeps the driver's size
    if (local && (uint64_t)local[0] * local[1] * local[2] > (uint64_t)V.sg_pin.requiredSubgroupSize * V.sg_maxwgs) return NULL;
    return &V.sg_pin;
}

// ---------------- memory pools ----------------
// DARK SOULS: REMASTERED made more than 4,096 pools within 3 s of boot (FromSoftware's engine gives many resources a small pool of its own: 0x1000, 0x12000 bytes), which stopped it
// with "too many memory pools"; the index (g_pool_ord) is 16-bit, so up to 65,535
#define MAXPOOL 32768
static vkpool_t g_pool[MAXPOOL]; static int g_npool;
static pthread_rwlock_t g_pool_mu = PTHREAD_RWLOCK_INITIALIZER;
static uint32_t g_pool_gen;   // bumped under the write lock when a pool is added or removed: vk_pool_of's per-thread cache holds while it is unchanged
// g_pool's indices by lo, remade under the write lock whenever a pool is added or removed: vk_pool_of searches it. A linear scan of g_pool behind the per-thread
// cache was 18% of the profiler's samples of Super Mario Bros. Wonder's replay in its first level (a draw looks up more pools than the cache holds); with the
// search its world map's replay took 4.2 ms a frame instead of 4.6-4.9
static uint16_t g_pool_ord[MAXPOOL];
// The index kept in order one pool at a time (sorting it whole at every add is O(n log n) a pool, which thousands of pools made slow): pool k (just appended) goes in at its place
static void pool_ord_insert(int k) {
    int lo = 0, hi = k; uint64_t a = g_pool[k].lo;
    while (lo < hi) { int m = (lo + hi) / 2; if (g_pool[g_pool_ord[m]].lo <= a) lo = m + 1; else hi = m; }
    memmove(g_pool_ord + lo + 1, g_pool_ord + lo, (size_t)(k - lo) * sizeof *g_pool_ord); g_pool_ord[lo] = (uint16_t)k;
}
// pool i removed and the last pool (index g_npool, already decremented) moved into its place: i leaves the index and the moved pool's entry takes index i
static void pool_ord_remove(int i) {
    int n = g_npool + 1, w = 0;
    for (int r = 0; r < n; r++) { uint16_t v = g_pool_ord[r]; if (v == i) continue; g_pool_ord[w++] = v == g_npool ? (uint16_t)i : v; }
}
static int recv_fds(int sock, int *fds, int max) {
    char data[4096], ctl[CMSG_SPACE(sizeof(int) * 16)]; struct iovec iov = {data, sizeof data};
    struct msghdr m = {0}; m.msg_iov = &iov; m.msg_iovlen = 1; m.msg_control = ctl; m.msg_controllen = sizeof ctl;
    if (recvmsg(sock, &m, 0) < 0) return -1;
    int n = 0;
    for (struct cmsghdr *c = CMSG_FIRSTHDR(&m); c; c = CMSG_NXTHDR(&m, c))
        if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS)
            for (size_t i = 0; i < (c->cmsg_len - CMSG_LEN(0)) / sizeof(int) && n < max; i++) fds[n++] = ((int *)CMSG_DATA(c))[i];
    return n;
}
// Extract the mappable dma-buf fd from an AHardwareBuffer's native handle. Adreno sends 1 fd; MediaTek gralloc_extra sends 3 (metadata at 0, dma-buf at 1).
static int ahb_fd(AHardwareBuffer *ahb, int *why) {
    int sv[2], fds[16], nfd = -1;
    if (why) *why = 4;   // the caller's diagnostic stage: 2 socketpair, 3 the handle never arrived, 4 nothing usable came back
    if (!ahb || socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv)) { if (why) *why = 2; return -1; }
    if (!AHardwareBuffer_sendHandleToUnixSocket(ahb, sv[0])) nfd = recv_fds(sv[1], fds, 16);
    else if (why) *why = 3;
    close(sv[0]); close(sv[1]);
    if (nfd < 1) return -1;   // (still 4: the receive brought nothing back)
    int pick = -1;
    if (nfd == 1) {
        pick = 0;
    } else {
        int first = -1;   // a dma-buf names itself: prefer it to another mappable fd (an ashmem region also maps read-write on some grallocs)
        for (int i = 0; i < nfd; i++) {
            void *p = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fds[i], 0);
            if (p == MAP_FAILED) continue;
            munmap(p, 4096);
            if (first < 0) first = i;
            char link[64], tgt[128] = "";
            snprintf(link, sizeof link, "/proc/self/fd/%d", fds[i]);
            ssize_t r = readlink(link, tgt, sizeof tgt - 1);
            if (r > 0) { tgt[r] = 0; if (strstr(tgt, "dmabuf") || strstr(tgt, "gralloc")) { pick = i; break; } }
        }
        if (pick < 0) pick = first;
    }
    if (pick >= 0) {
        static int said;
        if (!said) {
            said = 1;
            char link[64], target[128] = "?";
            snprintf(link, sizeof link, "/proc/self/fd/%d", fds[pick]);
            ssize_t r = readlink(link, target, sizeof target - 1);
            if (r > 0) target[r] = 0;
            VKLOG("hardware buffer handle (%d fd%s): selected fd[%d] (%s)", nfd, nfd == 1 ? "" : "s", pick, target);
        }
    }
    int chosen = pick >= 0 ? fds[pick] : -1;
    for (int i = 0; i < nfd; i++) if (i != pick) close(fds[i]);
    return chosen;
}
static const VkBufferUsageFlags POOL_USAGE0 = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT |
    VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
    VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;
#define POOL_USAGE (POOL_USAGE0 | (V.has_xfb ? VK_BUFFER_USAGE_TRANSFORM_FEEDBACK_BUFFER_BIT_EXT : 0))   // any pool range may be a transform feedback buffer
static VkResult pool_copied_alloc(vkpool_t *p, uint64_t size, int cached) {
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, size, POOL_USAGE, VK_SHARING_MODE_EXCLUSIVE};
    VkBuffer b; VkResult r = vkCreateBuffer(V.dev, &bi, NULL, &b); if (r) return r;
    VkMemoryRequirements req; vkGetBufferMemoryRequirements(V.dev, b, &req);
    uint32_t type = vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
        (cached ? VK_MEMORY_PROPERTY_HOST_CACHED_BIT : VK_MEMORY_PROPERTY_HOST_COHERENT_BIT), 0);
    if (type == UINT32_MAX) { vkDestroyBuffer(V.dev, b, NULL); return VK_ERROR_FEATURE_NOT_PRESENT; }
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req.size, type};
    VkDeviceMemory m; r = vkAllocateMemory(V.dev, &ai, NULL, &m);
    if (r) { vkDestroyBuffer(V.dev, b, NULL); return r; }
    void *map; r = vkBindBufferMemory(V.dev, b, m, 0);
    if (!r) r = vkMapMemory(V.dev, m, 0, VK_WHOLE_SIZE, 0, &map);
    if (r) { vkDestroyBuffer(V.dev, b, NULL); vkFreeMemory(V.dev, m, NULL); return r; }
    p->buf = b; p->mem = m; p->shadow = map;
    p->noncoherent = !(V.mem.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    mem_diag_pool(size, req.memoryTypeBits, type); return VK_SUCCESS;
}
static void pool_cache_sync(vkpool_t *p, int invalidate, uint64_t lo, uint64_t hi) {
    if (!p->noncoherent) return;
    // Each pool owns/maps its allocation; round cache ranges out to whole atoms.
    VkMappedMemoryRange range = {VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, NULL, p->mem, 0, VK_WHOLE_SIZE};
    uint64_t atom = V.props.limits.nonCoherentAtomSize, size = p->hi - p->lo;
    range.offset = lo - lo % atom;
    uint64_t pad = (atom - hi % atom) % atom;
    // Use the allocation's end at the pool tail; subtract before rounding to avoid overflow.
    if (hi < size && pad < size - hi) range.size = hi + pad - range.offset;
    int diag = mem_diag_on(); uint64_t t = diag ? mem_diag_ns() : 0;
    if (invalidate) { VKCHK(vkInvalidateMappedMemoryRanges(V.dev, 1, &range)); }
    else { VKCHK(vkFlushMappedMemoryRanges(V.dev, 1, &range)); }
    if (diag) mem_diag_note(invalidate ? 4 : 3, t, range.size == VK_WHOLE_SIZE ? p->hi - p->lo - range.offset : range.size);
}
// Freed zero-copy pools' buffers, kept for the next pool of the same size (DM_VK_POOL_REUSE=0 turns it off): a pool made from one skips the hardware buffer's
// allocation (a binder call to the allocator service) and the driver's import, which took Pokémon Scarlet's three loading threads ~130 + ~100 ms each while a thrown
// ball's capture assets load (they drop old pools as they make new ones; the game waits on them, frames of 100-220 ms), and a pool dropped from a game thread no longer
// waits for the GPU (df_add outside a submission waits for every submission so far). An entry is taken only once the GPU has passed the submission open or next when
// it was kept; the oldest the GPU is done with make room
typedef struct { AHardwareBuffer *ahb; VkBuffer buf; VkDeviceMemory mem; uint64_t size, fence; } zcfree_t;
enum { ZCF_N = 128 };
#define ZCF_BYTES (384ull << 20)
static zcfree_t g_zcf[ZCF_N]; static int g_nzcf; static uint64_t g_zcf_bytes; static pthread_mutex_t g_zcf_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_zcf_hit, g_zcf_miss, g_zcf_kept;   // under g_zcf_mu (the pool line)
uint64_t mtl_last_fence(void);
static int pool_log_on(void) { const char *e = getenv("DM_VK_POOL_LOG"); return e && atoi(e); }   // DM_VK_POOL_LOG=1 (live, debugging): every pool made and finalized, logged
static int zcf_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_VK_POOL_REUSE"); v = !(e && !atoi(e)); } return v; }
static void zcf_free_now(const zcfree_t *e) { vkDestroyBuffer(V.dev, e->buf, NULL); vkFreeMemory(V.dev, e->mem, NULL); AHardwareBuffer_release(e->ahb); }
static int zcf_take(uint64_t size, zcfree_t *out) {
    if (!zcf_on()) return 0;
    uint64_t done = vk_fence_done(); int r = 0;
    pthread_mutex_lock(&g_zcf_mu);
    for (int i = 0; i < g_nzcf; i++) if (g_zcf[i].size == size && g_zcf[i].fence <= done) {
        *out = g_zcf[i]; memmove(g_zcf + i, g_zcf + i + 1, (size_t)(g_nzcf - i - 1) * sizeof *g_zcf); g_nzcf--; g_zcf_bytes -= size; r = 1; break; }
    if (r) g_zcf_hit++; else g_zcf_miss++;
    pthread_mutex_unlock(&g_zcf_mu);
    return r;
}
static int zcf_put(AHardwareBuffer *ahb, VkBuffer buf, VkDeviceMemory mem, uint64_t size) {   // 1: kept (the caller frees nothing)
    if (!zcf_on() || size > ZCF_BYTES / 4) return 0;
    zcfree_t e = {ahb, buf, mem, size, mtl_last_fence() + 1}, old[ZCF_N]; int nold = 0;
    uint64_t done = vk_fence_done();
    pthread_mutex_lock(&g_zcf_mu);
    while (g_nzcf == ZCF_N || g_zcf_bytes + size > ZCF_BYTES) {   // the oldest the GPU is done with go
        int i = 0; while (i < g_nzcf && g_zcf[i].fence > done) i++;
        if (i == g_nzcf) break;
        old[nold++] = g_zcf[i]; g_zcf_bytes -= g_zcf[i].size; memmove(g_zcf + i, g_zcf + i + 1, (size_t)(g_nzcf - i - 1) * sizeof *g_zcf); g_nzcf--;
    }
    int kept = g_nzcf < ZCF_N && g_zcf_bytes + size <= ZCF_BYTES;
    if (kept) { g_zcf[g_nzcf++] = e; g_zcf_bytes += size; g_zcf_kept++; }
    pthread_mutex_unlock(&g_zcf_mu);
    for (int i = 0; i < nold; i++) zcf_free_now(&old[i]);
    return kept;
}
// Small pools take a slot of a slab (DM_VK_POOL_SLABS=0 turns it off): one hardware buffer allocated and imported once, its slots mapped at the pools' addresses
// (its dma-buf mmapped at the slot's offset) and bound at the slot's offset (vkpool_t.boff). A hardware buffer of its own cost a 48 KB pool ~170 us to allocate (a binder
// call to the allocator service) and ~180 us to import on an AYN Thor, Turnip and Qualcomm's driver alike, ~0.9 ms a pool with the mappings, and Pokémon Scarlet makes
// ~1,000 pools of 4-256 KB a second while a thrown ball's capture assets load (1,500 a second while a save loads): its loading threads spent ~0.5 s a throw on them while
// the game waited, in frames of 100-190 ms. Neither driver offers VK_EXT_external_memory_host, which would take the game's own pages. Slots are 1, 2, 3, 4, 6, 8 ... 64 pages
// (at most 50% larger than the pool), 64 a slab, between 2 and 8 MB; slabs are kept for good, as the image blocks are, and a freed slot is taken again once the GPU has
// passed the submission open or next when it was freed
#define SLAB_POOL_MAX (256ull << 10)
static const uint32_t SLAB_PAGES[] = {1, 2, 3, 4, 6, 8, 12, 16, 24, 32, 48, 64};
enum { SLAB_NCLS = sizeof SLAB_PAGES / sizeof *SLAB_PAGES, SLAB_SLOTS = 512 };
typedef struct slab_t { struct slab_t *next; AHardwareBuffer *ahb; int fd; uint8_t *map; VkBuffer buf; VkDeviceMemory mem; uint64_t slot_bytes; uint32_t nslot, nfree;
                        uint64_t bits[SLAB_SLOTS / 64], fence[SLAB_SLOTS];
                        int sparse, refs; uint64_t vbase, vlo, *owner; } slab_t;   // bits: 1 = slot free; fence: the submission the GPU must have passed before it is taken;
                        // sparse: a chunk of a sparse pool's window ("Sparse pools" below), not a slab: [vlo, vlo + slot_bytes) of the virtual pool at vbase, owner: the serial of
                        // the pool entry homed on each 4 KB page (0: none), refs: the window's entry and each homed pool (under g_pool_mu)
static slab_t *g_slab[SLAB_NCLS]; static pthread_mutex_t g_slab_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_slab_used, g_slab_bytes;   // pools placed in slabs so far, slab memory (under g_slab_mu: the pool line)
static int slab_on(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_VK_POOL_SLABS"); v = !(e && !atoi(e)); } return v; }
static uint64_t zc_cpu_usage(void) {   // (after vk_init: the quirks are known)
    return vk_quirk(VQ_ZC_UNCACHED) ? AHARDWAREBUFFER_USAGE_CPU_READ_RARELY | AHARDWAREBUFFER_USAGE_CPU_WRITE_RARELY
                                    : AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN | AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN;
}
// A hardware buffer of size bytes for s: allocated, mapped for the CPU (s->map) and imported as one VkBuffer. 0 on success; on failure nothing is left
static int slab_alloc(slab_t *s, uint64_t size) {
    s->fd = -1;
    AHardwareBuffer_Desc d = {(uint32_t)size, 1, 1, AHARDWAREBUFFER_FORMAT_BLOB, zc_cpu_usage() | AHARDWAREBUFFER_USAGE_GPU_DATA_BUFFER, 0, 0, 0};
    if (AHardwareBuffer_allocate(&d, &s->ahb)) return -1;
    s->fd = ahb_fd(s->ahb, NULL);
    s->map = s->fd >= 0 ? mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, s->fd, 0) : MAP_FAILED;
    VkAndroidHardwareBufferPropertiesANDROID ap = {VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID};
    VkExternalMemoryBufferCreateInfo eb = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, NULL, VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID};
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, &eb, 0, size, POOL_USAGE, VK_SHARING_MODE_EXCLUSIVE};
    int ok = s->map != MAP_FAILED && !vkGetAndroidHardwareBufferPropertiesANDROID(V.dev, s->ahb, &ap) && !vkCreateBuffer(V.dev, &bi, NULL, &s->buf);
    if (ok) {
        VkMemoryDedicatedAllocateInfo ded = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, NULL, VK_NULL_HANDLE, s->buf};
        VkImportAndroidHardwareBufferInfoANDROID imp = {VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID, &ded, s->ahb};
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &imp, ap.allocationSize, vk_mem_type(ap.memoryTypeBits, 0, 0)};
        ok = !vkAllocateMemory(V.dev, &ai, NULL, &s->mem);
        if (ok && vkBindBufferMemory(V.dev, s->buf, s->mem, 0)) { vkFreeMemory(V.dev, s->mem, NULL); ok = 0; }
        if (!ok) vkDestroyBuffer(V.dev, s->buf, NULL);
    }
    if (!ok) { if (s->map != MAP_FAILED) munmap(s->map, size); if (s->fd >= 0) close(s->fd); AHardwareBuffer_release(s->ahb); s->map = NULL; s->fd = -1; return -1; }
    return 0;
}
static slab_t *slab_new(int c) {   // a slab of class c, allocated and imported (no lock held)
    uint64_t sb = (uint64_t)SLAB_PAGES[c] << 12; uint32_t n = 64;
    if (sb * n < (2u << 20)) n = (uint32_t)((2u << 20) / sb); if (sb * n > (8u << 20)) n = (uint32_t)((8u << 20) / sb); if (n > SLAB_SLOTS) n = SLAB_SLOTS;
    uint64_t size = sb * n; slab_t *s = calloc(1, sizeof *s); if (!s) return NULL;
    s->slot_bytes = sb; s->nslot = s->nfree = n;
    if (slab_alloc(s, size)) {
        static int said; if (!said++) VKLOG("[RED] memory pool slab of %llu KB could not be made: small pools get hardware buffers of their own", (unsigned long long)(size >> 10));
        free(s); return NULL;
    }
    for (uint32_t i = 0; i < n; i++) s->bits[i >> 6] |= 1ull << (i & 63);
    return s;
}
static int slab_take(uint64_t size, slab_t **out, uint32_t *slot) {   // 1: a slot of at least size bytes
    if (!slab_on() || size > SLAB_POOL_MAX) return 0;
    uint64_t pages = (size + 4095) >> 12; int c = 0; while (c < SLAB_NCLS && SLAB_PAGES[c] < pages) c++;
    if (c == SLAB_NCLS) return 0;
    uint64_t done = vk_fence_done();
    for (int pass = 0; pass < 2; pass++) {
        pthread_mutex_lock(&g_slab_mu);
        for (slab_t *s = g_slab[c]; s; s = s->next) {
            if (!s->nfree) continue;
            for (uint32_t w = 0; w < (s->nslot + 63) / 64; w++) for (uint64_t b = s->bits[w]; b; b &= b - 1) {
                uint32_t i = w * 64 + (uint32_t)__builtin_ctzll(b); if (s->fence[i] > done) continue;
                s->bits[w] &= ~(1ull << (i & 63)); s->nfree--; g_slab_used++; pthread_mutex_unlock(&g_slab_mu); *out = s; *slot = i; return 1;
            }
        }
        pthread_mutex_unlock(&g_slab_mu);
        if (pass) break;
        slab_t *s = slab_new(c); if (!s) return 0;   // every slot taken or still the GPU's: a new slab, made outside the lock
        pthread_mutex_lock(&g_slab_mu); s->next = g_slab[c]; g_slab[c] = s; g_slab_bytes += s->slot_bytes * s->nslot; pthread_mutex_unlock(&g_slab_mu);
    }
    return 0;
}
static void slab_give(slab_t *s, uint32_t i, uint64_t fence) {
    pthread_mutex_lock(&g_slab_mu); s->fence[i] = fence; s->bits[i >> 6] |= 1ull << (i & 63); s->nfree++; pthread_mutex_unlock(&g_slab_mu);
}
// The pools inside a lazy pool that pool_back gives its buffer (see "Pools inside pools" below): n ranges [r[2i], r[2i+1]), by address and apart, whose pages stay their own
typedef struct { const uint64_t *r; int n; } zcin_t;
static void zc_next_in(const zcin_t *in, uint64_t a, uint64_t e, uint64_t *lo, uint64_t *hi) {   // the first of them in [a, e), cut to it; none: *lo = *hi = e
    *lo = *hi = e;
    for (int i = 0; in && i < in->n; i++) if (in->r[2 * i + 1] > a && in->r[2 * i] < e) { *lo = in->r[2 * i] > a ? in->r[2 * i] : a; *hi = in->r[2 * i + 1] < e ? in->r[2 * i + 1] : e; return; }
}
static int zc_anon_fill(void *at, size_t n, size_t off, void *ctx);
// [at, at+n), off bytes into the pool, copied into its buffer, then the buffer's pages mapped over it (also nvn_dirty_swap's fill), but for the pools inside it (in), whose
// pages stay their own: the buffer gets their bytes too. map: the buffer's own mapping (a slab's), else a temporary one is made. 0 on success; -5 / -6: the temporary / a
// fixed mapping failed (the pieces of [at, at+n) mapped before it go back on anonymous pages first, so a failed slice is on no buffer's pages)
typedef struct { int fd; uint64_t off; uint8_t *map; int prot; const zcin_t *in; } zcfill_t;   // off: the pool's offset in the buffer (a slab slot's)
static int zc_fill(void *at, size_t n, size_t off, void *ctx) {
    const zcfill_t *f = ctx; uint64_t o = f->off + off; uint8_t *tmp = f->map ? f->map + o : mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_SHARED, f->fd, (off_t)o);
    if (tmp == MAP_FAILED) return -5;
    memcpy(tmp, at, n); if (!f->map) munmap(tmp, n);
    for (uint64_t a = (uintptr_t)at, e = a + n, lo, hi; a < e; a = hi) {   // [a, lo): the piece up to the next pool inside it, [lo, hi)
        zc_next_in(f->in, a, e, &lo, &hi);
        if (lo > a && mmap((void *)(uintptr_t)a, lo - a, f->prot, MAP_SHARED | MAP_FIXED, f->fd, (off_t)(o + (a - (uintptr_t)at))) != (void *)(uintptr_t)a) {
            if (a > (uintptr_t)at) zc_anon_fill(at, a - (uintptr_t)at, 0, (void *)f->in);
            return -6;
        }
    }
    return 0;
}
// lazy: the game runs on, so the pages are replaced under the dirty-page tracker (nvn_dirty_swap: no write lost, 16 MB at a time; 1 = it does not hold them, nothing done;
// 2 = the host wrote into them lately, try later) and mapped read-only for it. done: the bytes from mem now on the buffer's pages, also when it failed part way (a later slice).
// A pool of one slice is swapped whole or not at all, so a slab's slot (SLAB_POOL_MAX) is never left half mapped when it goes back to its slab
static int zc_place(void *mem, size_t len, zcfill_t *f, int lazy, size_t *done) {
    f->prot = lazy ? PROT_READ : PROT_READ | PROT_WRITE;
    if (lazy) return nvn_dirty_swap(mem, len, zc_fill, f, done);
    int rc = zc_fill(mem, len, 0, f); *done = rc ? 0 : len; return rc;
}
// Copies guest pages, leaving out the ones the game has unmapped: they carry nothing to carry over, and reading them faults (hle_svc.c dm_alias_unmapped)
extern int64_t dm_alias_unmapped(uint64_t a, size_t n);
static void copy_guest(uint8_t *dst, const uint8_t *src, uint64_t n) {
    if (!dm_alias_unmapped((uint64_t)(uintptr_t)src, n)) { memcpy(dst, src, n); return; }
    for (uint64_t o = 0; o < n; o += 0x1000) {
        uint64_t k = n - o < 0x1000 ? n - o : 0x1000;
        if (!dm_alias_unmapped((uint64_t)(uintptr_t)src + o, k)) memcpy(dst + o, src + o, k);
    }
}
// Pages that were a hardware buffer's put back on anonymous memory with their contents, before the buffer is dropped (a lazy pool's swap that failed part way, or an import
// that failed after the copy): left on the dropped buffer, they would stay pinned and, on a Retroid Pocket 5, uncached for the CPU while the game goes on using the memory
static void copy_back(uint8_t *mem, uint64_t size) {   // no game write under it: a pool being made, or one the game has removed
    uint8_t *save = calloc(size, 1); if (save) copy_guest(save, mem, size);   // (calloc: a page left out reads zero back)
    mmap(mem, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    if (save) { memcpy(mem, save, size); free(save); }
}
// nvn_dirty_swap's fill: anonymous pages, filled, then moved over [at, at+n) read-only in one call per piece between the pools inside it (ctx: zcin_t, or NULL for none)
static int zc_anon_fill(void *at, size_t n, size_t off, void *ctx) {
    (void)off;
    for (uint64_t a = (uintptr_t)at, e = a + n, lo, hi; a < e; a = hi) {
        zc_next_in(ctx, a, e, &lo, &hi); if (lo == a) continue;
        size_t m = lo - a; void *to = (void *)(uintptr_t)a; uint8_t *tmp = mmap(NULL, m, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (tmp == MAP_FAILED) return -5;
        memcpy(tmp, to, m);
        if (mprotect(tmp, m, PROT_READ) || mremap(tmp, m, m, MREMAP_MAYMOVE | MREMAP_FIXED, to) != to) { munmap(tmp, m); return -6; }
    }
    return 0;
}
// [mem, mem+n) back on anonymous pages. lazy: the game is running, so under the tracker as the swap was (nvn_dirty_swap with zc_anon_fill, which may also say try later);
// → a length from mem (vkpool_t left), which mtl_pool_del copies back when the game removes the pool if no later try covered it: 0 when all went back, else n. A put-back
// that stops part way leaves [mem+back, mem+n) on the buffer's pages, and copy_back and pool_back's merge read left from mem, so the slices already back are copied again too
// (anonymous pages copied onto anonymous pages: no harm)
static uint64_t zc_unplace(uint8_t *mem, uint64_t n, int lazy, const zcin_t *in) {   // (in: the pools inside it keep their pages, as in zc_fill)
    if (!n) return 0;
    if (!lazy) { copy_back(mem, n); return 0; }
    size_t back = 0; nvn_dirty_swap(mem, n, zc_anon_fill, (void *)in, &back); return back < n ? n : 0;
}
// Zero copy: the pages of [mem, mem+size) become an AHardwareBuffer's, imported as a VkBuffer (a slab's slot for a small pool, or a kept buffer of a freed pool of that size).
// lazy: a pool given its buffer when the GPU first uses it (pool_back). 0 on success; 1: lazy, and the dirty-page tracker does not hold the pages (nothing done); 2: lazy, and
// the host wrote into them lately (nothing done, try later). On a failure p->left is the bytes from mem still on a dropped buffer's pages (zc_unplace). in: the pools
// inside a lazy one, whose pages stay their own (pool_back; NULL: none); such a pool takes no slab's slot, which would go back to its slab half mapped if a piece failed
static int pool_zero_copy(vkpool_t *p, uint8_t *mem, uint64_t size, int lazy, const zcin_t *in) {
    slab_t *sl; uint32_t si; size_t done = 0;
    // lazy: the tracker's answer before a slab's slot, a kept buffer or a new one is taken. Asked only inside the swap, a pool the host keeps writing into (the game's
    // streaming) cost an allocation of its size, up to 256 MB, on the replay's thread each second it was tried again, and dropping it destroyed a kept buffer another pool
    // could use; try later is not a counted try, so with no limit. (nvn_dirty_swap asks again with each slice's pages BUSY, for a write prepared in between.)
    if (lazy) { int q = nvn_dirty_quiet(mem, size); if (q) return q == 1 || q == 2 ? q : -1; }
    if (!(in && in->n) && slab_take(size, &sl, &si)) {
        uint64_t off = (uint64_t)si * sl->slot_bytes; zcfill_t f = {sl->fd, off, sl->map, 0, NULL};
        int rc = zc_place(mem, size, &f, lazy, &done);
        if (!rc) { p->buf = sl->buf; p->mem = VK_NULL_HANDLE; p->ahb = NULL; p->boff = off; p->slab = sl; p->slot = si; p->zero_copy = 1; return 0; }
        slab_give(sl, si, 0);   // (one slice: nothing of it was swapped)
        if (rc != -5 && rc != -6) return rc == 1 || rc == 2 ? rc : -1;   // the tracker's answer, the same for a buffer of its own
        mem_diag_zc(11, "mmap-fixed slab", size, "errno", errno);   // (the old pages are still there: a buffer of its own)
    }
    AHardwareBuffer_Desc d = {(uint32_t)size, 1, 1, AHARDWAREBUFFER_FORMAT_BLOB,
        zc_cpu_usage() | AHARDWAREBUFFER_USAGE_GPU_DATA_BUFFER, 0, 0, 0};
    if (size > 0xffffffffull) { mem_diag_zc(0, "size", size, "limit", -1); return -1; }
    zcfree_t re; int reuse = zcf_take(size, &re);
    AHardwareBuffer *ahb = reuse ? re.ahb : NULL; int ar = reuse ? 0 : AHardwareBuffer_allocate(&d, &ahb);
    if (ar) { mem_diag_zc(1, "AHardwareBuffer_allocate", size, "return", ar); return -1; }
#define ZC_DROP() do { if (reuse) zcf_free_now(&re); else AHardwareBuffer_release(ahb); } while (0)
    int why = 4; int fd = ahb_fd(ahb, &why);
    if (fd < 0) {   // the stage says which step of ahb_fd it was, and the name says the same: 2 socketpair, 3 the handle never arrived, 4 nothing usable came back
        static const char *const stage_name[] = {"ahb_fd", "ahb_fd", "socketpair", "AHardwareBuffer_sendHandleToUnixSocket", "recv_fds"};
        mem_diag_zc(why, why >= 0 && why < 5 ? stage_name[why] : "ahb_fd", size, "return", fd); ZC_DROP(); return -1; }
    // copy the pool's current contents into the buffer through a temporary mapping, then put the buffer's pages at the pool's address
    zcfill_t f = {fd, 0, NULL, 0, in}; int rc = zc_place(mem, size, &f, lazy, &done);
    if (rc == -5) mem_diag_zc(5, "mmap-temporary", size, "errno", errno);
    else if (rc == -6) mem_diag_zc(6, "mmap-fixed", size, "errno", errno);
    close(fd);
    if (rc) { p->left = zc_unplace(mem, done, lazy, in); ZC_DROP(); return rc == 1 || rc == 2 ? rc : -1; }   // (a slice swapped before the failing one goes back first)
#undef ZC_DROP
    if (reuse) { p->buf = re.buf; p->mem = re.mem; p->ahb = ahb; p->zero_copy = 1; return 0; }   // imported already
    VkAndroidHardwareBufferPropertiesANDROID ap = {VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID};
    VkExternalMemoryBufferCreateInfo eb = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, NULL, VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID};
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, &eb, 0, size, POOL_USAGE, VK_SHARING_MODE_EXCLUSIVE};
    VkResult vr = vkGetAndroidHardwareBufferPropertiesANDROID(V.dev, ahb, &ap);
    if (vr) mem_diag_zc(7, "vkGetAndroidHardwareBufferPropertiesANDROID", size, "VkResult", vr);
    else if ((vr = vkCreateBuffer(V.dev, &bi, NULL, &p->buf))) { mem_diag_zc(8, "vkCreateBuffer", size, "VkResult", vr); p->buf = VK_NULL_HANDLE; }
    else {
        VkMemoryDedicatedAllocateInfo ded = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, NULL, VK_NULL_HANDLE, p->buf};   // the driver requires a dedicated allocation for an imported AHardwareBuffer
        VkImportAndroidHardwareBufferInfoANDROID imp = {VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID, &ded, ahb};
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &imp, ap.allocationSize, vk_mem_type(ap.memoryTypeBits, 0, 0)};
        if ((vr = vkAllocateMemory(V.dev, &ai, NULL, &p->mem))) { mem_diag_zc(9, "vkAllocateMemory", size, "VkResult", vr); p->mem = VK_NULL_HANDLE; }
        else if ((vr = vkBindBufferMemory(V.dev, p->buf, p->mem, 0))) { mem_diag_zc(10, "vkBindBufferMemory", size, "VkResult", vr); vkFreeMemory(V.dev, p->mem, NULL); p->mem = VK_NULL_HANDLE; }   // (as slab_new)
        if (vr) { vkDestroyBuffer(V.dev, p->buf, NULL); p->buf = VK_NULL_HANDLE; }
    }
    if (vr) { p->left = zc_unplace(mem, size, lazy, in); AHardwareBuffer_release(ahb); return -2; }   // the pool's pages back off the buffer before it goes
    p->ahb = ahb; p->zero_copy = 1;
    return 0;
}
// Pools inside pools. A game may make a pool over memory that lies inside another of its pools: Kirby and the Forgotten Land keeps its resource heap (1.4 GB) in one
// pool, loads each model file into it and makes a small pool over the file's vertex data, and its movie player's textures come and go the same way. The inner pool's pages
// are its own buffer's while it lives, and the outer buffer's again when it goes (pool_copy_back): left as anonymous memory, they were no longer the outer buffer's, and
// the next vk_pool_remap_ro of the outer pool put the buffer's pages back there with what they held when the inner pool was made. The game then found files it had loaded
// since in an older state (a model file relocated twice, or not relocated after ResCast: a hang in the SDK's relocation loop, crashes at main+0x506c30 and others, each
// shortly after a movie, whose frames' uploads bring the mprotect count to the defragmenting's threshold). A live inner pool lost its pages the same way, so the outer
// pool is mapped again only around them.
// g_nest_mu: an inner pool is made (its pages mapped, then the entry added) and dropped (the entry removed, then its pages given back) as one step against the outer
// pool's remap. Taken before g_pool_mu; nothing waits on the dirty-page tracking under it (nvn_dirty_defrag calls the remap with its pages busy)
static pthread_mutex_t g_nest_mu = PTHREAD_MUTEX_INITIALIZER;
static int pool_within(const vkpool_t *q, const vkpool_t *p) {   // q: a chunk of a zero-copy pool that overlaps p and belongs to a smaller pool than p's
    return q->zero_copy && q->base != p->base && q->end - q->base < p->end - p->base && q->lo < p->hi && q->hi > p->lo;
}
// The dma-buf behind a zero-copy pool's pages, whose offset p->boff is p->lo's: a slab's file, or the hardware buffer's (*own: the caller closes it). -1: none
static int pool_fd(const vkpool_t *p, int *own) {
    *own = 0;
    if (!p->zero_copy) return -1;
    if (p->slab) return ((slab_t *)p->slab)->fd;
    int fd = ahb_fd(p->ahb, NULL);
    if (fd < 0) return -1;
    *own = 1; return fd;
}
// A zero-copy pool's dma-buf mapped again over [mem, mem+len) in one piece per chunk, read-only (nvn_dirty_defrag: the mappings its protection split never merge), but for
// the pools inside it, whose pages stay their own. 0 = done; 1 = nothing mapped (no pool is exactly [mem, mem+len): a pool not whole host pages, whose tracked range is
// rounded up to them; or the first mmap failed); -1 = failed after mapping a part read-only (nvn_dirty_defrag makes the writable pages writable again)
int vk_pool_remap_ro(void *mem, size_t len) {
    int rc = 0, mapped = 0; uint64_t done = 0;
    pthread_mutex_lock(&g_nest_mu);
    pthread_rwlock_rdlock(&g_pool_mu);
    for (int i = 0; i < g_npool && !rc; i++) {
        vkpool_t *p = &g_pool[i]; if (p->base != (uint64_t)(uintptr_t)mem || p->end - p->base != len) continue;
        if (__atomic_load_n(&p->lazy, __ATOMIC_ACQUIRE)) { done += p->hi - p->lo; continue; }   // no buffer yet: anonymous pages, which the kernel merges again by itself
        if (!p->zero_copy) { if (!p->shadow) { rc = -1; break; } done += p->hi - p->lo; continue; }   // a copied pool: nothing to map again (its protection stays as it is), and done, so defrag stops taking its pages busy
        int own, fd = pool_fd(p, &own); if (fd < 0) { rc = -1; break; }
        for (uint64_t a = p->lo; a < p->hi && !rc; ) {   // [a, lo): the piece up to the next inner pool [lo, hi)
            uint64_t lo = p->hi, hi = p->hi;
            for (int j = 0; j < g_npool; j++) {
                const vkpool_t *q = &g_pool[j]; if (!pool_within(q, p) || q->hi <= a) continue;
                uint64_t ql = q->lo > a ? q->lo : a, qh = q->hi < p->hi ? q->hi : p->hi;
                if (ql < lo) { lo = ql; hi = qh; } else if (ql == lo && qh > hi) hi = qh;
            }
            if (lo > a) { void *at = (void *)(uintptr_t)a; rc = mmap(at, lo - a, PROT_READ, MAP_SHARED | MAP_FIXED, fd, (off_t)(a - p->lo + p->boff)) == at ? 0 : -1; mapped |= !rc; }
            a = hi;
        }
        if (own) close(fd);
        if (!rc) done += p->hi - p->lo;
    }
    pthread_rwlock_unlock(&g_pool_mu);
    pthread_mutex_unlock(&g_nest_mu);
    return !rc && done == len ? 0 : mapped ? -1 : 1;
}
// A pool that goes: its pages take the buffer's contents with them (the game may reuse the memory), as the pages of the pool they lie inside (see "Pools inside pools":
// written into that pool's buffer first, then mapped from it, so the bytes are there at every moment) or else as anonymous memory. p has left the table
static void pool_copy_back(vkpool_t *p) {
    for (uint64_t a = p->lo; a < p->hi; ) {
        uint8_t *mem = (uint8_t *)(uintptr_t)a; uint64_t e = p->hi, next = p->hi; int fd = -1, own = 0; off_t off = 0;
        pthread_rwlock_rdlock(&g_pool_mu);
        const vkpool_t *o = NULL;   // the smallest pool around a
        for (int j = 0; j < g_npool; j++) {
            const vkpool_t *q = &g_pool[j]; if (!pool_within(p, q)) continue;
            if (q->lo > a) { if (q->lo < next) next = q->lo; }
            else if (q->hi > a && (!o || q->end - q->base < o->end - o->base)) o = q;
        }
        if (o) { if (o->hi < e) e = o->hi; fd = pool_fd(o, &own); off = (off_t)(a - o->lo + o->boff); } else e = next;
        pthread_rwlock_unlock(&g_pool_mu);
        uint64_t n = e - a; int ok = 0;
        if (fd >= 0) {
            uint8_t *tmp = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_SHARED, fd, off);
            if (tmp != MAP_FAILED) { copy_guest(tmp, mem, n); munmap(tmp, n); ok = mmap(mem, n, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, off) == mem; }
            if (own) close(fd);
            if (!ok) { static int said; if (!said++) VKLOG("[RED] memory pool %p +%#llx inside another pool: its pages could not go back to that pool's buffer (errno %d): anonymous memory, which the outer pool's next remap replaces", (void *)mem, (unsigned long long)n, errno); }
        }
        if (!ok) copy_back(mem, n);
        a = e;
    }
}
// Pools over ZC_CHUNK are made of chunks of at most that size, each a pool entry with an AHardwareBuffer of its own: the Adreno 830's gralloc allocator service
// (vendor.qti.hardware.display.allocator-service, snapalloc) aborts on a BLOB of 812 MB ("ubsan: mul-overflow" in SnapConstraintManager::AlignmentToAlignedConstraints),
// and the whole Android UI restarts with it; 400 MB ones work (13 Sentinels: Aegis Rim's 0x32c00000-byte pool). A range across two chunks has no buffer (vk_pool_of)
#define ZC_CHUNK 0x10000000ull
// A gralloc may refuse a BLOB of exactly ZC_CHUNK bytes: an OPPO Pad on Android 15 answers AHardwareBuffer_allocate with 3 (bad value) for 256 MB, so every 256 MB pool
// fell back to the copied path (768 MB of GPU copies before each submission, 2 fps). The chunk is therefore probed once, before the first pool: ZC_CHUNK if this gralloc
// takes it, else half of it, and so on down to 32 MB. A device that takes ZC_CHUNK is unchanged; one that refuses it gets its pools cut evenly instead of copied.
// DM_VK_ZC_CHUNK_MB=<n> sets the chunk in MB and skips the probe
static uint64_t zc_probe(uint64_t size) {   // asks the gralloc for a BLOB of that size, and gives it back
    AHardwareBuffer_Desc d = {(uint32_t)size, 1, 1, AHARDWAREBUFFER_FORMAT_BLOB,
        AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN | AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN | AHARDWAREBUFFER_USAGE_GPU_DATA_BUFFER, 0, 0, 0};
    AHardwareBuffer *b = NULL;
    if (size > 0xffffffffull || AHardwareBuffer_allocate(&d, &b)) return 0;
    AHardwareBuffer_release(b);
    return size;
}
static uint64_t zc_chunk_work_out(void) {   // the probe itself: a hardware buffer per size tried, on the thread that first needs it
    const char *e = getenv("DM_VK_ZC_CHUNK_MB"); long mb = e ? atol(e) : 0;
    if (mb > 0) return (uint64_t)mb << 20;   // (asked for by hand: no probe, no line)
    uint64_t v = ZC_CHUNK;
    for (; v > (1ull << 25) && !zc_probe(v); v /= 2) { }
    if (v != ZC_CHUNK) LOG("[vk] this gralloc refuses %llu MB: memory pools are cut into %llu MB chunks", (unsigned long long)(ZC_CHUNK >> 20), (unsigned long long)(v >> 20));
    return v;
}
static uint64_t zc_chunk(void) {
    static uint64_t v;   // (0: not worked out yet; stored once it is, so another thread adding a pool sees ZC_CHUNK or the answer, never a half-way value)
    uint64_t got = __atomic_load_n(&v, __ATOMIC_ACQUIRE);
    if (!got) __atomic_store_n(&v, got = zc_chunk_work_out(), __ATOMIC_RELEASE);
    return got;
}
static void pool_add_one(const void *mem, uint64_t size, uint64_t base, uint64_t end, int lazy);
static uint64_t g_zc_bytes, g_cp_bytes, g_lazy_total, g_lazy_bytes, g_used_bytes;   // made zero-copy, copied, made lazy, lazy ones given their buffer, found by vk_pool_of so far (DM_VK_MEMLOG; removed pools are not taken off)
// Lazy pools: a pool's buffer is made only when the GPU first uses it (vk_pool_of, pool_back), through the slabs and kept buffers as at creation; until then its pages stay
// the game's anonymous memory, taken only where it writes and swappable. A hardware buffer's pages are all taken when it is allocated and never swapped: Pokemon Pokopia
// makes 4.96 GB of pools in its first seconds, of which the GPU had used 512 MB by its third frame, and with all of it backed Android's low-memory killer ended the game
// within seconds on an AYN Thor (11.5 GB). The cost moves to the first use: the copy of the pool's contents (up to ZC_CHUNK) on the replay's thread (vk_pool_of: a buffer
// binding, copy, fill or upload; mtl_addr only finds the pool), while the game's writes into each 16 MB slice wait for that slice. Only pools the dirty-page tracker holds
// and whole host pages (nvn_dirty_swap replaces their pages with no write lost: nvnMemoryPoolInitialize registers the range first; a sparse pool's runs are not registered
// and are backed when made).
// DM_VK_ZEROCOPY_LAZY: 0, none; 1, also the chunks of pools over ZC_CHUNK (Pokopia on the Thor; the big pools of Xenoblade Chronicles 3, Tears of the Kingdom and
// 13 Sentinels are not measured with it); 2, every page-aligned pool on any device. Unset: none, or the pools of one chunk where the CPU reads hardware buffers uncached
static int zc_lazy_mode(void) { static int v = -2; if (v == -2) { const char *e = getenv("DM_VK_ZEROCOPY_LAZY"); v = e && *e ? atoi(e) : -1; } return v; }
// Where the CPU reads hardware buffers uncached, the pools of one chunk are lazy (DM_VK_ZEROCOPY_LAZY unset or 1): a pool the GPU never uses (command memory, shader code,
// texture and sampler descriptors, which the replay reads and the GPU does not) keeps the CPU's cached pages, and one it uses is backed the first time. On a Retroid
// Pocket 5 (Adreno 650, Android 13, kernel 4.19) every BLOB hardware buffer, whatever its CPU usage, and every Vulkan memory type, HOST_CACHED included, read at
// 1.7-1.9 GB/s against 16-21 GB/s for malloc (163 ns a scattered line against 43), and wrote at full speed (write-combined); an AYN Thor's read at 35-47 GB/s, as its
// malloc memory. Pokemon Legends: Z-A's replay walked its 36 MB command pool through such pages, 24 ms of a 37 ms frame; with the pool left cached it took 12 ms and
// the game held its 30 fps in handheld mode. The check, at the first pool, reads 1 MB of a new hardware buffer and of malloc memory, best of 3 each
static volatile uint64_t g_read_sink;
static uint64_t read_ns(const uint8_t *p, size_t n) {
    uint64_t best = UINT64_MAX;
    for (int k = 0; k < 3; k++) {
        struct timespec t0, t1; uint64_t s = 0; clock_gettime(CLOCK_MONOTONIC, &t0);
        for (size_t i = 0; i < n / 8; i++) s += ((const uint64_t *)p)[i];
        clock_gettime(CLOCK_MONOTONIC, &t1); g_read_sink += s;
        uint64_t ns = (uint64_t)((t1.tv_sec - t0.tv_sec) * 1000000000ll + (t1.tv_nsec - t0.tv_nsec)); if (ns < best) best = ns;
    }
    return best ? best : 1;
}
static int zc_uncached(void) {
    static int v = -1; if (v >= 0) return v;
    enum { N = 1 << 20 }; v = 0;
    AHardwareBuffer_Desc d = {N, 1, 1, AHARDWAREBUFFER_FORMAT_BLOB, zc_cpu_usage() | AHARDWAREBUFFER_USAGE_GPU_DATA_BUFFER, 0, 0, 0};
    AHardwareBuffer *ahb = NULL; if (AHardwareBuffer_allocate(&d, &ahb)) return v;
    int fd = ahb_fd(ahb, NULL);
    uint8_t *a = fd >= 0 ? mmap(NULL, N, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED, *m = malloc(N);
    if (fd >= 0) close(fd);
    if (a != MAP_FAILED && m) {
        memset(a, 1, N); memset(m, 1, N);
        uint64_t ta = read_ns(a, N), tm = read_ns(m, N); v = ta > 4 * tm;
        VKLOG("hardware buffers: the CPU reads one at %.0f MB/s, malloc memory at %.0f MB/s%s", N / (ta / 1e9) / 1e6, N / (tm / 1e9) / 1e6,
              v ? ": uncached, so pools of one chunk stay in cached memory until the GPU first uses them" : "");
    }
    if (a != MAP_FAILED) munmap(a, N);
    free(m); AHardwareBuffer_release(ahb);
    return v;
}
// DM_VK_ZEROCOPY_MAX_MB=<n>: pools bigger than n MB are copied, not zero-copy, and kept whole (a copied pool takes no hardware buffer, so no chunks). The Legion Y700
// 2023's gralloc aborts the process (no error returned) allocating a hardware buffer for Unicorn Overlord's 860 MB pool, while its pools up to 250 MB are fine
static int zc_over(uint64_t size) { static uint64_t m = 1; if (m == 1) { const char *e = getenv("DM_VK_ZEROCOPY_MAX_MB"); m = e && atoi(e) > 0 ? (uint64_t)atoi(e) << 20 : 0; } return m && size > m; }
static int zc_off(void) { static int v = -1; if (v < 0) v = getenv("DM_VK_NO_ZEROCOPY") != NULL; return v; }   // DM_VK_NO_ZEROCOPY (set at all): every pool copied
void mtl_pool_add(const void *mem, uint64_t size) {
    vk_init();
    if (!size) return;
    uint64_t a = (uint64_t)(uintptr_t)mem; int whole = ((a | size) & 0xfff) || zc_over(size);   // copied in one piece
    uint64_t c = whole ? size : !zc_off() && size >= ZC_CHUNK ? zc_chunk() : ZC_CHUNK; int m = zc_lazy_mode();   // (the probe only where a pool is actually cut: not with zero copy off, nor for pools that never reach ZC_CHUNK)
    static uint64_t pg; if (!pg) pg = (uint64_t)getpagesize();   // (a 16 KB-page kernel: a pool only 4 KB-aligned is not swapped in place, it is copied as before)
    // (zero copy off: no lazy pools, and no uncached-read check either)
    int lazy = !whole && !zc_off() && !((a | size) & (pg - 1)) && m && (m >= 2 || (size > c ? m == 1 : zc_uncached())) && nvn_dirty_tracked(mem, size);
    for (uint64_t o = 0; o < size; o += c) pool_add_one((const uint8_t *)mem + o, size - o < c ? size - o : c, a, a + size, lazy);
    if (size > c) VKLOG("memory pool %p +%#llx: %llu chunks of at most %#llx", mem, (unsigned long long)size, (unsigned long long)((size + c - 1) / c), c);
}
// The pool line: pools made and dropped with their time on the calling threads and the reuse counts, at most once a second and only for a second in which
// pools took 20 ms or more (loads): "memory pools in the last 1.0 s: 212 made (148.0 MB, 640.0 ms; 150 from kept buffers), 180 dropped (...)"; with lazy pools
// given their buffer that second, also how many, their size and time ("4 given their buffer at first use (96.0 MB, 41.0 ms)")
static uint64_t pool_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static pthread_mutex_t g_pn_mu = PTHREAD_MUTEX_INITIALIZER; static uint64_t g_pn_t0, g_pn_n[3], g_pn_b[3], g_pn_ns[3], g_pn_hit0, g_pn_slab0;
static void pool_note(int kind, uint64_t bytes, uint64_t ns) {   // kind 0: made, 1: dropped, 2: a lazy pool given its buffer (lock order: g_pn_mu, then g_zcf_mu or g_slab_mu)
    uint64_t now = pool_ns(); char b[480] = "";
    pthread_mutex_lock(&g_pn_mu);
    if (!g_pn_t0) g_pn_t0 = now;
    g_pn_n[kind]++; g_pn_b[kind] += bytes; g_pn_ns[kind] += ns;
    if (now - g_pn_t0 >= 1000000000ull) {
        pthread_mutex_lock(&g_zcf_mu); uint64_t hit = g_zcf_hit, kn = (uint64_t)g_nzcf, kb = g_zcf_bytes; pthread_mutex_unlock(&g_zcf_mu);
        pthread_mutex_lock(&g_slab_mu); uint64_t su = g_slab_used, sbytes = g_slab_bytes; pthread_mutex_unlock(&g_slab_mu);
        if (g_pn_ns[0] + g_pn_ns[1] + g_pn_ns[2] >= 20000000ull) {
            int k = snprintf(b, sizeof b, "memory pools in the last %.1f s: %llu made (%.1f MB, %.1f ms; %llu in slab slots, %llu from kept buffers), %llu dropped (%.1f MB, %.1f ms); slabs %.1f MB, %llu buffers kept (%.1f MB)",
                     (now - g_pn_t0) / 1e9, (unsigned long long)g_pn_n[0], g_pn_b[0] / 1048576.0, g_pn_ns[0] / 1e6, (unsigned long long)(su - g_pn_slab0), (unsigned long long)(hit - g_pn_hit0),
                     (unsigned long long)g_pn_n[1], g_pn_b[1] / 1048576.0, g_pn_ns[1] / 1e6, sbytes / 1048576.0, (unsigned long long)kn, kb / 1048576.0);
            if (g_pn_n[2] && k > 0 && (size_t)k < sizeof b)
                snprintf(b + k, sizeof b - (size_t)k, "; %llu given their buffer at first use (%.1f MB, %.1f ms)", (unsigned long long)g_pn_n[2], g_pn_b[2] / 1048576.0, g_pn_ns[2] / 1e6);
        }
        g_pn_t0 = now; g_pn_hit0 = hit; g_pn_slab0 = su; memset(g_pn_n, 0, sizeof g_pn_n); memset(g_pn_b, 0, sizeof g_pn_b); memset(g_pn_ns, 0, sizeof g_pn_ns);
    }
    pthread_mutex_unlock(&g_pn_mu);
    if (*b) VKLOG("%s", b);
}
// The pool's buffer is made before the write lock is taken, and the entry only put in under it: the hardware buffer (a binder call to the allocator service), the copy
// into it and the driver's import take milliseconds each, and every lookup waits on the lock (vk_pool_of: each buffer binding of each draw on the replay thread, and the
// game threads' mtl_addr, once a pool was added or removed). Pokémon Scarlet makes and drops pools on three threads at once while a thrown ball flies (its capture assets,
// ~180 MB read in 1.5 s): the replay thread stood almost still for a second with the GPU idle (simpleperf), in frames of 100-580 ms
static pthread_mutex_t g_lazy_mu = PTHREAD_MUTEX_INITIALIZER;   // one pool backed at a time (pool_back); mtl_pool_del takes it first, so no entry moves while one is backed
static void pool_add_one(const void *mem, uint64_t size, uint64_t base, uint64_t end, int lazy) {
    uint64_t t0 = pool_ns();
    vkpool_t q, *p = &q; memset(p, 0, sizeof *p);
    p->lo = (uint64_t)(uintptr_t)mem; p->hi = p->lo + size; p->base = base; p->end = end;
    // A pool over memory that another pool covers is never lazy: it is made now, as "Pools inside pools" says (lazy, its buffer would come when the GPU first used it, and
    // a pool made inside it in between, or the one around it, would then lose or take pages). One that overlaps a lazy pool still without its buffer is made under
    // g_lazy_mu, so not while pool_back maps that pool around the pools inside it (lock order: g_lazy_mu, g_nest_mu, g_pool_mu)
    int near = 0;   // 1: it overlaps another pool; 3: one of them is lazy, with no buffer yet
    pthread_rwlock_rdlock(&g_pool_mu);
    for (int j = 0; j < g_npool; j++) if (g_pool[j].base != base && g_pool[j].lo < p->hi && g_pool[j].hi > p->lo) {
        near |= __atomic_load_n(&g_pool[j].lazy, __ATOMIC_ACQUIRE) == 1 ? 3 : 1;
        if (g_pool[j].end - g_pool[j].base > end - base) __atomic_store_n(&g_pool[j].has_inner, 1, __ATOMIC_RELEASE);   // the new pool lies inside it (pool_find's caches)
    }
    pthread_rwlock_unlock(&g_pool_mu);
    if (near && lazy) { lazy = 0; static int said; if (said++ < 8) VKLOG("memory pool %p +%#llx overlaps another pool: zero-copy now, not lazy", mem, (unsigned long long)size); }
    if (near & 2) pthread_mutex_lock(&g_lazy_mu);
    int inner = 0;   // inside another pool: made as one step against that pool's remap (see "Pools inside pools")
    pthread_mutex_lock(&g_nest_mu);
    pthread_rwlock_rdlock(&g_pool_mu);
    for (int j = 0; j < g_npool && !inner; j++) inner = g_pool[j].zero_copy && g_pool[j].base != base && g_pool[j].lo < p->hi && g_pool[j].hi > p->lo;
    pthread_rwlock_unlock(&g_pool_mu);
    if (!inner) pthread_mutex_unlock(&g_nest_mu);
    int zc = ((uintptr_t)mem & 0xfff) || (size & 0xfff) ? -3 : zc_off() ? -4 : zc_over(end - base) ? -5 : lazy ? (p->lazy = 1, 0) : pool_zero_copy(p, (uint8_t *)mem, size, 0, NULL);
    if (zc) {
        static int said; if (!said++) VKLOG("[RED] memory pool %p +%#llx could not be zero-copy (%d): a GPU copy is refreshed before each submission (slow)", mem, (unsigned long long)size, zc);
        const char *e = getenv("DM_VK_POOL_CACHED"); int cached = e && atoi(e);
        VkResult r = VK_ERROR_FEATURE_NOT_PRESENT;
        if (cached && vkFlushMappedMemoryRanges && vkInvalidateMappedMemoryRanges) r = pool_copied_alloc(p, size, 1);
        if (r == VK_ERROR_DEVICE_LOST) VKCHK(r);
        if (r) {
            if (cached && mem_diag_on()) VKLOG("[memdiag] cached pool unavailable (%d), using coherent memory", r);
            VKCHK(pool_copied_alloc(p, size, 0));
        }
    }
    pthread_rwlock_wrlock(&g_pool_mu);
    if (g_npool == MAXPOOL) { pthread_rwlock_unlock(&g_pool_mu); die("[vk] too many memory pools"); }
    { static uint64_t ser; p->serial = ++ser; }
    g_pool[g_npool] = q; pool_ord_insert(g_npool++); __atomic_fetch_add(&g_pool_gen, 1, __ATOMIC_RELEASE);
    int np = g_npool;
    pthread_rwlock_unlock(&g_pool_mu);
    if (inner) pthread_mutex_unlock(&g_nest_mu);
    if (near & 2) pthread_mutex_unlock(&g_lazy_mu);
    if (np >= 1024 && !(np & (np - 1))) VKLOG("%d memory pools live", np);
    __atomic_fetch_add(zc ? &g_cp_bytes : lazy ? &g_lazy_total : &g_zc_bytes, size, __ATOMIC_RELAXED);
    static int nlog; if (nlog++ < 24 || pool_log_on()) VKLOG("memory pool %p +%#llx: %s%s (zero-copy %.1f MB, lazy %.1f MB, copied %.1f MB)", mem, (unsigned long long)size, zc ? "copied" : lazy ? "zero-copy when the GPU first uses it" : "zero-copy", q.slab ? " (a slab slot)" : "",
                                        g_zc_bytes / 1048576.0, g_lazy_total / 1048576.0, g_cp_bytes / 1048576.0);
    pool_note(0, size, pool_ns() - t0);
}
// A lazy pool given its buffer, the first time vk_pool_of finds it. serial: the pool's, read with the entry under the read lock. The buffer is made with g_lazy_mu held and the
// entry's own lock free (lookups go on), and put in under the write lock, as pool_add_one does. A failed try is made again a second later, up to LAZY_TRIES in all (an
// allocation refused under memory pressure may pass later); meanwhile, and after the last, the pool has no buffer, and the draws that use it are drawn with a zero buffer
// or skipped ([RED] lines). A pool the host wrote into in the last second (nvn_dirty_swap's 2: a file read may still be writing into it) is tried again a second later
// without counting as a failed try. → 0: backed; 1: the entry holds another pool now (look again); -1: no buffer
enum { LAZY_TRIES = 8 };
static int pair_cmp(const void *a, const void *b) { uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b; return x < y ? -1 : x > y; }
static int pool_back(vkpool_t *p, uint64_t serial) {
    uint64_t t0 = pool_ns(), lo = 0, size = 0; int rc, said = 0, gave_up = 0;
    pthread_mutex_lock(&g_lazy_mu);
    // still that pool: a removed last entry keeps its old contents (serial included) and pool_add_one may fill it, so the index is checked too, under the read lock;
    // with g_lazy_mu held no entry is removed or moved, and new ones go after it
    pthread_rwlock_rdlock(&g_pool_mu);
    int st = p - g_pool < g_npool && p->serial == serial ? __atomic_load_n(&p->lazy, __ATOMIC_ACQUIRE) : -1;
    if (st == 1 && t0 < p->lazy_at) st = 2;   // waiting to try again
    lo = p->lo; size = p->hi - p->lo;
    // the pools inside it keep their own pages, as in vk_pool_remap_ro (see "Pools inside pools"): none of them is lazy (pool_add_one), and with g_lazy_mu held none is made
    // or dropped over this pool meanwhile. Kirby and the Forgotten Land makes small pools over files loaded into its 1.4 GB heap pool (#192, #239)
    uint64_t *inr = NULL; int inn = 0, incap = 0;
    if (st == 1) for (int j = 0; j < g_npool; j++) if (pool_within(&g_pool[j], p)) {
        if (inn == incap) { uint64_t *r = realloc(inr, (size_t)(incap = incap ? 2 * incap : 8) * 2 * sizeof *r); if (!r) { st = 2; break; } inr = r; }
        inr[2 * inn] = g_pool[j].lo > lo ? g_pool[j].lo : lo; inr[2 * inn + 1] = g_pool[j].hi < p->hi ? g_pool[j].hi : p->hi; inn++;
    }
    pthread_rwlock_unlock(&g_pool_mu);
    if (inn > 1) {   // by address, and the ones that touch or overlap joined
        qsort(inr, (size_t)inn, 2 * sizeof *inr, pair_cmp); int k = 0;
        for (int i = 1; i < inn; i++) if (inr[2 * i] <= inr[2 * k + 1]) { if (inr[2 * i + 1] > inr[2 * k + 1]) inr[2 * k + 1] = inr[2 * i + 1]; } else { k++; inr[2 * k] = inr[2 * i]; inr[2 * k + 1] = inr[2 * i + 1]; }
        inn = k + 1;
    }
    if (st == 1) {
        vkpool_t q; memset(&q, 0, sizeof q); zcin_t in = {inr, inn};
        rc = pool_zero_copy(&q, (uint8_t *)(uintptr_t)lo, size, 1, &in);
        if (inn && !rc) { static int n; if (n++ < 8) VKLOG("memory pool %#llx +%#llx: given its buffer around the %d pools inside it", (unsigned long long)lo, (unsigned long long)size, inn); }
        pthread_rwlock_wrlock(&g_pool_mu);
        if (!rc) {   // (the whole pool on the new buffer: pages an earlier try left on a dropped one included)
            p->buf = q.buf; p->mem = q.mem; p->ahb = q.ahb; p->boff = q.boff; p->slab = q.slab; p->slot = q.slot; p->zero_copy = 1; p->left = 0; __atomic_store_n(&p->lazy, 0, __ATOMIC_RELEASE);
            __atomic_fetch_add(&g_pool_gen, 1, __ATOMIC_RELEASE);   // a descriptor set memo built with vk_zero_buffer() for it is not reused (set_memo_get keys on vk_pool_gen)
        } else {
            if (q.left > p->left) p->left = q.left;   // from mem, so the longest covers the others
            if (rc == 2) p->lazy_at = pool_ns() + 1000000000ull;   // written by the host lately: later, and not a failed try
            else { gave_up = rc == 1 || ++p->lazy_n >= LAZY_TRIES; p->lazy_at = pool_ns() + 1000000000ull; if (gave_up) __atomic_store_n(&p->lazy, 2, __ATOMIC_RELEASE); }   // (1: the tracker will not hold it later either)
        }
        uint32_t tries = p->lazy_n;
        pthread_rwlock_unlock(&g_pool_mu);
        if (rc == 2) { static uint64_t n; uint64_t k = ++n; if (k <= 8 || !(k & (k - 1))) VKLOG("memory pool %#llx +%#llx: the host wrote into it in the last second, so its buffer is made a second later (drawn with a zero buffer or skipped meanwhile; %llu so far)",
                                                                                      (unsigned long long)lo, (unsigned long long)size, (unsigned long long)k); rc = -1; }
        else if (rc) { static int n; if (n++ < 8 || gave_up) said = rc; rc = -1; if (said) VKLOG("[RED] memory pool %#llx +%#llx: no buffer when the GPU first used it (%d%s), try %u; %s", (unsigned long long)lo,
                  (unsigned long long)size, said, said == 1 ? ": the dirty-page tracker does not hold its pages" : "", tries ? tries : 1, gave_up ? "no more tries: draws that use it are drawn with a zero buffer or skipped" :
                  "tried again in a second, its draws drawn with a zero buffer or skipped meanwhile"); }
        else __atomic_fetch_add(&g_lazy_bytes, size, __ATOMIC_RELAXED);
    } else rc = st < 0 ? 1 : st ? -1 : 0;   // removed, waiting or failed, or backed by another thread meanwhile
    pthread_mutex_unlock(&g_lazy_mu);
    free(inr);
    if (st == 1 && !rc) {
        uint64_t ns = pool_ns() - t0; pool_note(2, size, ns);
        static int nlog; if (ns >= 16000000ull && nlog++ < 32) VKLOG("memory pool %#llx +%#llx: its buffer took %.1f ms when the GPU first used it", (unsigned long long)lo, (unsigned long long)size, ns / 1e6);
    }
    return rc;
}
static void cross_drop_pool(uint64_t base);
static void sparse_own(slab_t *c, uint64_t off, uint64_t n, uint64_t serial, int set);
static void sparse_chunk_free(slab_t *c);
void mtl_pool_del(const void *mem) {
    if (pool_log_on()) VKLOG("memory pool %p finalized (present %llu)", mem, (unsigned long long)mtl_last_fence());
    cross_drop_pool((uint64_t)(uintptr_t)mem);
    for (;;) {   // every chunk of the pool
        pthread_mutex_lock(&g_lazy_mu); pthread_mutex_lock(&g_nest_mu); pthread_rwlock_wrlock(&g_pool_mu);   // (lock order: g_lazy_mu, g_nest_mu, g_pool_mu)
        int i = 0; while (i < g_npool && g_pool[i].base != (uint64_t)(uintptr_t)mem) i++;
        if (i == g_npool) { pthread_rwlock_unlock(&g_pool_mu); pthread_mutex_unlock(&g_nest_mu); pthread_mutex_unlock(&g_lazy_mu); return; }
        vkpool_t p = g_pool[i]; g_pool[i] = g_pool[--g_npool]; pool_ord_remove(i); __atomic_fetch_add(&g_pool_gen, 1, __ATOMIC_RELEASE);
        slab_t *sc = p.slab && ((slab_t *)p.slab)->sparse ? p.slab : NULL; int window = sc && sc->vbase == p.base, last = 0;   // a sparse chunk: its window's entry, or a pool homed on it
        if (sc) { if (!window) sparse_own(sc, p.boff, p.hi - p.lo, p.serial, 0); last = !--sc->refs; }
        int inner = 0, inlazy = 0;   // its pages go back to the pool around it, as one step against that pool's remap, and against pool_back when that pool is lazy, still without its buffer
        for (int j = 0; j < g_npool && p.zero_copy; j++) { inner |= pool_within(&p, &g_pool[j]); inlazy |= pool_within(&p, &g_pool[j]) && __atomic_load_n(&g_pool[j].lazy, __ATOMIC_ACQUIRE) == 1; }
        pthread_rwlock_unlock(&g_pool_mu); if (!inlazy) pthread_mutex_unlock(&g_lazy_mu);
        if (!inner) pthread_mutex_unlock(&g_nest_mu);
        uint64_t t0 = pool_ns();
        if (window) { }   // (the virtual range goes with its reservation: vpool_drop unmaps it)
        else if (p.zero_copy) pool_copy_back(&p);
        else if (p.left) copy_back((uint8_t *)(uintptr_t)p.lo, p.left);   // a lazy pool's pages that a failed try left on a dropped buffer (zc_unplace)
        if (inner) pthread_mutex_unlock(&g_nest_mu);
        if (inlazy) pthread_mutex_unlock(&g_lazy_mu);
        free(p.baseline);
        { void vk_tbuf_drop_pool(uint64_t); vk_tbuf_drop_pool(p.serial); }   // the texel buffer views over its buffer (gfx_vk_tex.c), before the buffer itself goes or is kept
        if (sc) { if (last) sparse_chunk_free(sc); }
        else if (p.slab) slab_give(p.slab, p.slot, mtl_last_fence() + 1);   // the slot goes back to its slab (the GPU may still read it until that submission is done)
        else if (p.buf && !(p.zero_copy && p.ahb && zcf_put(p.ahb, p.buf, p.mem, p.hi - p.lo))) {   // (kept for the next pool of its size; a lazy pool may have no buffer)
            vk_defer_free_buffer(p.buf, p.mem);   // the AHardwareBuffer goes with the imported memory's last reference
            if (p.ahb) AHardwareBuffer_release(p.ahb);
        }
        pool_note(1, p.hi - p.lo, pool_ns() - t0);
    }
}
// Sparse pools. A game may make one huge virtual pool and map physical pools into it page by page (nvnMemoryPoolMapVirtual): Monster Hunter Rise's RE Engine keeps
// its whole GPU heap in a 64 GB virtual pool built from 4 MB physical pools, and binds storage, uniform and vertex buffers of 10-116 MB across many of them (#424, #491).
// On the Mac the physical pages are aliased into the virtual range (hle_nvn.c vpool_map: vm_remap); Android cannot alias private memory, so the mappings lived only in
// the page table: textures read through it, but a buffer was found only when its whole range was one physical run (vk_buf_at), and the others were bound as a zero
// buffer (the title screen's terrain, bodies and ground missing; big maps hung the GPU). Here the virtual pool, its window, is backed by chunks: hardware buffers of
// sparse_chunk_size() bytes each at chunk-aligned offsets, made when a mapping first falls in them, each one pool entry over its virtual range. Chunks are made anywhere
// in the pool (MH Rise maps its village ground 32 GB in), up to DM_VK_SPARSE_HOME_MB of them (2 GB; 0 turns it off): a chunk's memory is real whatever is homed on it.
// A physical pool mapped whole into the window is homed there: its pages move onto the chunk at the mapping's offset (copied under the dirty-page tracker, as a lazy
// pool is given its buffer), the same pages are mapped at the virtual address, and its own pool entry becomes that slice of the chunk. CPU writes through either address
// and the GPU see one memory, and a buffer across physical pools is one range of one VkBuffer. A mapping across two chunks, past the chunk budget or the window's
// SPW_CH chunks, or that cannot be cut out of its physical pool stays in the page table only, as before ([RED], counted)
enum { SPW_CH = 1024 };   // chunk slots of a window: 256 GB in 256 MB chunks
static struct { uint64_t vbase; int nch; slab_t *ch[SPW_CH]; } g_spw[8];   // the windows (under hle_nvn.c's g_vp_mu: vk_sparse_* are called only from there)
// The window's chunk: zc_chunk() bytes (256 MB), each its own hardware buffer. A whole 1 GB window in one buffer would bind MH Rise's 18 MB storage buffer across the
// 256 MB mark of its heap directly, but the Legion Y700's allocator service aborts on a BLOB that big ("ubsan: mul-overflow" in snapalloc, as on the Adreno 830 above) and
// the whole Android UI restarted, so it is never probed: read-only ranges across a chunk's end are bridged (gfx_vk_exec_descriptors.inc), and DM_VK_SPARSE_CHUNK_MB sets a
// bigger chunk by hand on a device known to take it
static uint64_t sparse_chunk_size(uint64_t window) {
    static uint64_t v; if (v) return v;
    const char *e = getenv("DM_VK_SPARSE_CHUNK_MB"); uint64_t c = zc_chunk(), t = e && atol(e) > 0 ? (uint64_t)atol(e) << 20 : c;
    if (t < c) t = c; if (t > window) t = window; t = t / c * c;
    VKLOG("sparse pool windows: up to %llu MB of chunks of %llu MB each", (unsigned long long)(window >> 20), (unsigned long long)(t >> 20));
    return v = t;
}
static uint64_t sparse_window(void) {
    static uint64_t w = 1; if (w != 1) return w;
    const char *e = getenv("DM_VK_SPARSE_HOME_MB"); uint64_t v = e && *e ? (uint64_t)atol(e) << 20 : 2ull << 30, c = zc_chunk();
    if (v > SPW_CH * c) v = SPW_CH * c; v = v / c * c; if (v) sparse_chunk_size(v); return w = v;
}
static uint64_t sparse_chunk(void) { return sparse_window() ? sparse_chunk_size(sparse_window()) : zc_chunk(); }
static void sparse_own(slab_t *c, uint64_t off, uint64_t n, uint64_t serial, int set) {   // the pages' owner set to serial, or cleared where it is serial (under g_pool_mu)
    for (uint64_t o = off >> 12; o < (off + n) >> 12 && o < c->slot_bytes >> 12; o++) if (set) c->owner[o] = serial; else if (c->owner[o] == serial) c->owner[o] = 0;
}
static int sparse_homed(const slab_t *c, uint64_t off, uint64_t n) {   // every page of [off, off+n) has a pool homed on it (read without the lock: a hint)
    for (uint64_t o = off >> 12; o <= (off + n - 1) >> 12 && o < c->slot_bytes >> 12; o++) if (!__atomic_load_n(&c->owner[o], __ATOMIC_RELAXED)) return 0;
    return 1;
}
static int sparse_window_gap(const vkpool_t *p, uint64_t addr, uint64_t len) {   // 1: p is a sparse window's chunk and [addr, addr+len) has a page not homed on it
    const slab_t *c = p->slab; return c && c->sparse && c->vbase == p->base && !sparse_homed(c, addr - p->lo, len);
}
static void sparse_chunk_free(slab_t *c) {   // no entry uses it any more
    vk_defer_free_buffer(c->buf, c->mem); munmap(c->map, c->slot_bytes); close(c->fd); AHardwareBuffer_release(c->ahb); free(c->owner); free(c);
}
static slab_t *sparse_chunk_of(uint64_t vbase, uint64_t k) {   // chunk k of the window at vbase, made and entered as a pool entry when first needed
    int w = -1; for (int i = 0; i < 8; i++) if (g_spw[i].vbase == vbase) { w = i; break; }
    if (w < 0) for (int i = 0; i < 8; i++) if (!g_spw[i].vbase) { w = i; g_spw[i].vbase = vbase; break; }
    if (w < 0) return NULL;
    if (g_spw[w].ch[k]) return g_spw[w].ch[k];
    uint64_t c = sparse_chunk(); if ((uint64_t)(g_spw[w].nch + 1) * c > sparse_window()) return NULL;   // (the budget is used up)
    slab_t *s = calloc(1, sizeof *s); uint64_t *own = calloc(c >> 12, sizeof *own);
    if (!s || !own || slab_alloc(s, c)) {
        static int said; if (!said++) VKLOG("[RED] sparse pool window %#llx: a chunk of %llu MB could not be made: its mappings stay in the page table only", (unsigned long long)vbase, (unsigned long long)(c >> 20));
        free(s); free(own); return NULL;
    }
    s->sparse = 1; s->refs = 1; s->vbase = vbase; s->vlo = vbase + k * c; s->slot_bytes = c; s->nslot = 1; s->owner = own;
    vkpool_t q; memset(&q, 0, sizeof q);
    q.lo = s->vlo; q.hi = s->vlo + c; q.base = vbase; q.end = vbase + SPW_CH * c; q.buf = s->buf; q.slab = s; q.zero_copy = 1;
    pthread_rwlock_wrlock(&g_pool_mu);
    if (g_npool == MAXPOOL) { pthread_rwlock_unlock(&g_pool_mu); die("[vk] too many memory pools"); }
    { static uint64_t ser; q.serial = (1ull << 62) + ++ser; }   // (apart from pool_add_one's serials)
    g_pool[g_npool] = q; pool_ord_insert(g_npool++); __atomic_fetch_add(&g_pool_gen, 1, __ATOMIC_RELEASE);
    pthread_rwlock_unlock(&g_pool_mu);
    VKLOG("sparse pool window %#llx: chunk %llu (%#llx +%#llx) made", (unsigned long long)vbase, (unsigned long long)k, (unsigned long long)s->vlo, (unsigned long long)c);
    g_spw[w].nch++; return g_spw[w].ch[k] = s;
}
// The pool homed on [off, off+n) of chunk c given its own pages back: anonymous pages with its bytes, and its buffer made again when the GPU next uses it (lazy). 0: done
static int sparse_unhome(slab_t *c, uint64_t serial) {
    pthread_mutex_lock(&g_lazy_mu); pthread_mutex_lock(&g_nest_mu);
    pthread_rwlock_rdlock(&g_pool_mu);
    int i = 0; while (i < g_npool && g_pool[i].serial != serial) i++;
    uint64_t lo = i < g_npool ? g_pool[i].lo : 0, n = i < g_npool ? g_pool[i].hi - g_pool[i].lo : 0;
    pthread_rwlock_unlock(&g_pool_mu);
    int rc = -1;
    if (n) {
        uint64_t left = zc_unplace((uint8_t *)(uintptr_t)lo, n, nvn_dirty_tracked((void *)(uintptr_t)lo, n), NULL);
        pthread_rwlock_wrlock(&g_pool_mu);
        i = 0; while (i < g_npool && g_pool[i].serial != serial) i++;
        if (i < g_npool) {
            vkpool_t *p = &g_pool[i]; sparse_own(c, p->boff, n, serial, 0); c->refs--;
            p->buf = VK_NULL_HANDLE; p->mem = VK_NULL_HANDLE; p->ahb = NULL; p->boff = 0; p->slab = NULL; p->slot = 0; p->zero_copy = 0; p->left = left; p->lazy_n = 0; p->lazy_at = 0;
            __atomic_store_n(&p->lazy, 1, __ATOMIC_RELEASE); __atomic_fetch_add(&g_pool_gen, 1, __ATOMIC_RELEASE); rc = 0;
        }
        pthread_rwlock_unlock(&g_pool_mu);
        if (left) { static int said; if (said++ < 8) VKLOG("[RED] sparse pool: pool %#llx +%#llx left the window with %#llx bytes still on the chunk's pages (the host wrote into it lately)", (unsigned long long)lo, (unsigned long long)n, (unsigned long long)left); }
        void vk_tbuf_drop_pool(uint64_t); vk_tbuf_drop_pool(serial);
    }
    pthread_mutex_unlock(&g_nest_mu); pthread_mutex_unlock(&g_lazy_mu);
    return rc;
}
static void sparse_unhome_range(slab_t *c, uint64_t off, uint64_t n) {   // every pool homed on [off, off+n) of chunk c
    for (uint64_t o = off >> 12; o < (off + n) >> 12; o++) { uint64_t sv; pthread_rwlock_rdlock(&g_pool_mu); sv = c->owner[o]; pthread_rwlock_unlock(&g_pool_mu); if (sv && sparse_unhome(c, sv)) break; }
}
// A mapping of part of a physical pool (RE Engine maps 64 KB - 3 MB pieces of bigger pools as well as whole 4 MB ones): the entry holding [phys, phys+n) is cut into
// up to three entries of that pool (the same base and end, so mtl_pool_del still removes them all), the middle one [phys, phys+n). Its buffer, if it had one, goes
// first (its pages back on anonymous memory under the tracker), and all three are lazy: the side pieces get buffers of their own when the GPU next uses them.
// A range of the pool's own address across two of the pieces then has no buffer (pool_find's [RED] line); RE Engine addresses them through the virtual pool.
// → 0 with *serial the middle entry's; -1: none (no such entry, a copied or nested pool, or the host wrote into it lately)
static int sparse_split(uint64_t phys, uint64_t n, uint64_t *serial) {
    // pages of it still homed at another virtual offset: the game maps them again without unmapping the old place first, so the newest mapping wins (the old place
    // keeps them in the page table only)
    for (int t = 0; t < 64; t++) {
        slab_t *hc = NULL; uint64_t hs = 0;
        pthread_rwlock_rdlock(&g_pool_mu);
        for (int i = 0; i < g_npool; i++) { vkpool_t *q = &g_pool[i]; slab_t *qs = q->slab;
            if (q->lo < phys + n && q->hi > phys && qs && qs->sparse && qs->vbase != q->base) { hc = qs; hs = q->serial; break; } }
        pthread_rwlock_unlock(&g_pool_mu);
        if (!hc) break;
        if (sparse_unhome(hc, hs)) return -1;
    }
    enum { NE = 64 }; vkpool_t e[NE]; int ne = 0, ok = 1;
    pthread_mutex_lock(&g_lazy_mu); pthread_mutex_lock(&g_nest_mu);
    pthread_rwlock_rdlock(&g_pool_mu);
    for (int i = 0; i < g_npool && ok; i++) if (g_pool[i].lo < phys + n && g_pool[i].hi > phys) { if (ne == NE) ok = 0; else e[ne++] = g_pool[i]; }
    pthread_rwlock_unlock(&g_pool_mu);
    for (int a = 1; a < ne; a++) for (int b = a; b > 0 && e[b].lo < e[b - 1].lo; b--) { vkpool_t t = e[b]; e[b] = e[b - 1]; e[b - 1] = t; }
    ok = ok && ne && e[0].lo <= phys && e[ne - 1].hi >= phys + n;   // the pieces of one pool, end to end over the range
    for (int k = 0; k < ne && ok; k++) ok = e[k].base == e[0].base && (!k || e[k].lo == e[k - 1].hi) && !e[k].has_inner && (e[k].zero_copy || e[k].lazy) && !(e[k].slab && ((slab_t *)e[k].slab)->sparse);
    { static int nlog; if (!ok && nlog++ < 8) VKLOG("sparse pool: %#llx +%#llx cannot be cut out: %d pool entries over it%s", (unsigned long long)phys, (unsigned long long)n, ne, ne ? "" : " (not a pool)"); }
    for (int k = 0; k < ne && ok; k++) if (!e[k].lazy) ok = !zc_unplace((uint8_t *)(uintptr_t)e[k].lo, e[k].hi - e[k].lo, nvn_dirty_tracked((void *)(uintptr_t)e[k].lo, e[k].hi - e[k].lo), NULL);   // (left on the buffer: try later)
    int found = 0;
    if (ok) {
        pthread_rwlock_wrlock(&g_pool_mu);
        int all = g_npool + 3 - ne <= MAXPOOL;
        for (int k = 0; k < ne && all; k++) { int i = 0; while (i < g_npool && g_pool[i].serial != e[k].serial) i++; all = i < g_npool; }
        if (all) {
            found = 1;
            for (int k = 0; k < ne; k++) { int i = 0; while (g_pool[i].serial != e[k].serial) i++; e[k] = g_pool[i]; g_pool[i] = g_pool[--g_npool]; pool_ord_remove(i); }
            uint64_t cut[4] = {e[0].lo, phys, phys + n, e[ne - 1].hi}; static uint64_t ser;
            for (int k = 0; k < 3; k++) if (cut[k + 1] > cut[k]) {
                vkpool_t q = e[0]; q.lo = cut[k]; q.hi = cut[k + 1]; q.buf = VK_NULL_HANDLE; q.mem = VK_NULL_HANDLE; q.ahb = NULL; q.boff = 0; q.slab = NULL; q.slot = 0;
                q.zero_copy = 0; q.left = 0; q.lazy = 1; q.lazy_n = 0; q.lazy_at = 0; q.used = 0; q.baseline = NULL; q.shadow = NULL; q.serial = (1ull << 61) + ++ser;
                if (k == 1) *serial = q.serial;
                g_pool[g_npool] = q; pool_ord_insert(g_npool++);
            }
            __atomic_fetch_add(&g_pool_gen, 1, __ATOMIC_RELEASE);
        }
        pthread_rwlock_unlock(&g_pool_mu);
    }
    pthread_mutex_unlock(&g_nest_mu); pthread_mutex_unlock(&g_lazy_mu);
    if (!found) return -1;
    for (int k = 0; k < ne; k++) {   // the old entries' buffers go, as when a pool is removed
        void vk_tbuf_drop_pool(uint64_t); vk_tbuf_drop_pool(e[k].serial);
        if (e[k].slab) slab_give(e[k].slab, e[k].slot, mtl_last_fence() + 1);
        else if (e[k].buf && !(e[k].zero_copy && e[k].ahb && zcf_put(e[k].ahb, e[k].buf, e[k].mem, e[k].hi - e[k].lo))) { vk_defer_free_buffer(e[k].buf, e[k].mem); if (e[k].ahb) AHardwareBuffer_release(e[k].ahb); }
        free(e[k].baseline);
    }
    cross_drop_pool(e[0].base);
    static int nlog; if (nlog++ < 8) VKLOG("sparse pool: %d entries of pool %#llx (%#llx +%#llx) cut around the mapped part %#llx +%#llx", ne, (unsigned long long)e[0].base, (unsigned long long)e[0].lo, (unsigned long long)(e[ne - 1].hi - e[0].lo), (unsigned long long)phys, (unsigned long long)n);
    return 0;
}
// hle_nvn.c vpool_map (with g_vp_mu held), Android: the virtual pool at vbase maps [voff, voff+n) to the physical pool memory at phys. 1: homed (the virtual address now
// shows the pool's pages); 0: not (the page table alone serves it)
int vk_sparse_home(uint64_t vbase, uint64_t voff, uint64_t phys, uint64_t n) {
    static uint64_t refused[6]; int why = 0;
    uint64_t c = sparse_chunk(), k = voff / c, off = voff - k * c;
    if (!sparse_window() || k >= SPW_CH) why = 1;
    else if ((voff + n - 1) / c != k) why = 2;
    slab_t *ch = why ? NULL : sparse_chunk_of(vbase, k);
    if (!why && !ch) why = 3;
    uint64_t serial = 0; int st = 0;   // st: 1 the whole pool, not homed; 2 already homed here
    if (!why) {
        pthread_rwlock_rdlock(&g_pool_mu);
        for (int i = 0; i < g_npool; i++) if (g_pool[i].lo == phys && g_pool[i].hi == phys + n) {
            vkpool_t *p = &g_pool[i]; serial = p->serial;
            if (p->slab == ch && p->boff == off) st = 2;
            else if (!p->has_inner && (p->zero_copy || p->lazy) && !(p->slab && ((slab_t *)p->slab)->sparse)) st = 1;
            break;
        }
        pthread_rwlock_unlock(&g_pool_mu);
        if (st == 2) return 1;
        if (!st && !sparse_split(phys, n, &serial)) st = 1;   // a part of a pool: that part made an entry of its own
        if (!st) why = 4;
    }
    if (!why) sparse_unhome_range(ch, off, n);   // what an earlier mapping left there (the game maps over it without unmapping)
    size_t done = 0; int rc = 0;
    if (!why) {
        pthread_mutex_lock(&g_lazy_mu); pthread_mutex_lock(&g_nest_mu);
        zcfill_t f = {ch->fd, off, ch->map, 0, NULL};
        int lazy = nvn_dirty_tracked((void *)(uintptr_t)phys, n);
        rc = zc_place((void *)(uintptr_t)phys, n, &f, lazy, &done);
        void *at = (void *)(uintptr_t)(vbase + voff);
        if (!rc && mmap(at, n, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, ch->fd, (off_t)off) != at) rc = -7;   // the virtual address: the same pages
        vkpool_t old; memset(&old, 0, sizeof old); int found = 0;
        if (!rc) {
            pthread_rwlock_wrlock(&g_pool_mu);
            for (int i = 0; i < g_npool; i++) if (g_pool[i].serial == serial) {
                vkpool_t *p = &g_pool[i]; old = *p; found = 1;
                p->buf = ch->buf; p->mem = VK_NULL_HANDLE; p->ahb = NULL; p->boff = off; p->slab = ch; p->slot = 0; p->zero_copy = 1; p->left = 0; __atomic_store_n(&p->lazy, 0, __ATOMIC_RELEASE);
                sparse_own(ch, off, n, serial, 1); ch->refs++; __atomic_fetch_add(&g_pool_gen, 1, __ATOMIC_RELEASE); break;
            }
            pthread_rwlock_unlock(&g_pool_mu);
        }
        pthread_mutex_unlock(&g_nest_mu); pthread_mutex_unlock(&g_lazy_mu);
        if (found) {   // the pool's old buffer goes, as when a pool is removed (the GPU may still read it until the open submission is done)
            void vk_tbuf_drop_pool(uint64_t); vk_tbuf_drop_pool(serial); cross_drop_pool(phys);
            if (old.slab) slab_give(old.slab, old.slot, mtl_last_fence() + 1);
            else if (old.buf && !(old.zero_copy && old.ahb && zcf_put(old.ahb, old.buf, old.mem, n))) { vk_defer_free_buffer(old.buf, old.mem); if (old.ahb) AHardwareBuffer_release(old.ahb); }
        } else if (!rc) rc = -8;
        if (rc) why = rc == 2 ? 5 : 3;
        if (rc && rc != 2 && rc != 1) { static int said; if (said++ < 8) VKLOG("[RED] sparse pool %#llx: pool %#llx +%#llx could not be homed at %#llx (%d, errno %d)", (unsigned long long)vbase, (unsigned long long)phys, (unsigned long long)n, (unsigned long long)voff, rc, errno); }
    }
    if (why) {
        uint64_t m = ++refused[why]; static const char *const what[] = {"", "beyond the window's chunk slots", "across two chunks", "no chunk (the DM_VK_SPARSE_HOME_MB budget used up?) or a failed move", "not one whole zero-copy pool, or a pool homed elsewhere", "written by the host lately"};
        if (!(m & (m - 1))) VKLOG("[RED] sparse pool %#llx: a mapping %#llx +%#llx of %#llx is kept in the page table only: %s (%llu so far)", (unsigned long long)vbase, (unsigned long long)voff, (unsigned long long)n, (unsigned long long)phys, what[why], (unsigned long long)m);
        return 0;
    }
    static uint64_t homed; homed += n; uint64_t h = homed;
    if (!((h >> 20) & ((h >> 20) - 1)) && (h & ((1 << 20) - 1)) < n) VKLOG("sparse pool %#llx: %llu MB homed in its window so far", (unsigned long long)vbase, (unsigned long long)(h >> 20));
    return 1;
}
// hle_nvn.c vpool_map, an unmap of [voff, voff+n): the pools homed there get their own pages back (the caller makes the virtual range inaccessible again)
void vk_sparse_unmap(uint64_t vbase, uint64_t voff, uint64_t n) {
    uint64_t c = sparse_chunk();
    for (int w = 0; w < 8; w++) if (g_spw[w].vbase == vbase)
        for (uint64_t a = voff; a < voff + n && a / c < SPW_CH; ) { uint64_t k = a / c, e = (k + 1) * c < voff + n ? (k + 1) * c : voff + n; if (g_spw[w].ch[k]) sparse_unhome_range(g_spw[w].ch[k], a - k * c, e - a); a = e; }
}
// hle_nvn.c vpool_drop: the window goes (its chunks stay while pools are homed on them, and go with the last of them)
void vk_sparse_drop(uint64_t vbase) {
    for (int w = 0; w < 8; w++) if (g_spw[w].vbase == vbase) { memset(&g_spw[w], 0, sizeof g_spw[w]); mtl_pool_del((void *)(uintptr_t)vbase); }
}
extern int g_pool_slots;   // gfx_vk_exec.c: DM_VK_POOL_SLOTS (live)
// back: a lazy pool is given its buffer (vk_pool_of); 0: it is only found (mtl_addr: the CPU's address of shader code at SetShaders, which the GPU may never read)
static vkpool_t *pool_find(uint64_t addr, uint64_t len, int back) {
    // the pools this thread found, while none was added or removed: the replay looks up every buffer binding of every draw, and the read lock alone was ~6% of it.
    // One slot per hash of the address's 4 KB page (a hit is checked against the pool's range, so a slot shared by two pages only costs a miss). The last four
    // pools found, tried in turn, were too few for Breath of the Wild: it keeps over 4,096 pools live and a frame's draws bind buffers in hundreds of them, so
    // most lookups took the lock and the search: 13% of a Galaxy S25 Ultra's replay thread (DM_VK_PROF: 9% in the lock calls, 4% in the function) and 4% with
    // these slots; the replay of 4,850 draws in its woods went from 11.3 to 8.1 ms a frame, and that spot from 30 fps to 60. Pages of different pools that hash to
    // one slot evict each other, so a slot miss tries the last four pools found, as before the slots, before it takes the lock: a game with a few hot pools and
    // more than 512 pages bound a frame loses nothing to them. DM_VK_POOL_SLOTS=0 (live): the last four alone, for A/B runs against `replay per frame`.
    // A pool in the slots or the last four has its buffer: a lazy one found without back is not kept, and giving a lazy pool its buffer bumps g_pool_gen.
    // A hit is checked against the pool's range only, so a pool with another pool inside it (has_inner, "Pools inside pools") is never answered from them: an address in the
    // inner pool lies in the outer pool's range too, and the outer pool's buffer no longer holds those pages. Fire Emblem: Three Houses, once its title's class demo had
    // played, bound a dialogue sprite's vertices and indices through the outer pool found earlier (a stale copy), and the GPU stopped with "RBBM: GPC error" (a device
    // lost 0.2 s into the first dialogue line after character creation, 20 runs of 20; 0 of 3 with DM_VK_POOL_SLOTS=0, which left only the last four)
    enum { PC = 512 }; static __thread struct { uint32_t gen; vkpool_t *p[PC], *last[4]; } c;   // gen: g_pool_gen + 1 (0: empty)
    uint32_t g = __atomic_load_n(&g_pool_gen, __ATOMIC_ACQUIRE) + 1; unsigned ck = (unsigned)(((addr >> 12) * 0x9E3779B97F4A7C15ull) >> 55);   // (9 bits)
    if (c.gen == g) {
        if (g_pool_slots) { vkpool_t *p = c.p[ck]; if (p && addr >= p->lo && addr + len <= p->hi && !__atomic_load_n(&p->has_inner, __ATOMIC_ACQUIRE)) return p; }
        for (int i = 0; i < 4; i++) { vkpool_t *p = c.last[i]; if (p && addr >= p->lo && addr + len <= p->hi && !__atomic_load_n(&p->has_inner, __ATOMIC_ACQUIRE)) { c.p[ck] = p; return p; } }
    }
    vkpool_t *r; int across, lazy; uint64_t serial;
again:   // (pool_back found another pool in the entry: the one looked up was removed meanwhile)
    r = NULL; across = 0; lazy = 0; serial = 0;
    pthread_rwlock_rdlock(&g_pool_mu);
    int lo = 0, hi = g_npool;   // the last pool by lo that starts at or below addr
    while (lo < hi) { int m = (lo + hi) / 2; if (g_pool[g_pool_ord[m]].lo <= addr) lo = m + 1; else hi = m; }
    if (lo > 0) { vkpool_t *p = &g_pool[g_pool_ord[lo - 1]]; if (addr + len <= p->hi) r = p; }
    if (!r)   // not in that one: the scan as before (pools over the same memory, and the range across two chunks it reports)
        for (int i = 0; i < g_npool; i++) if (addr >= g_pool[i].lo && addr + len <= g_pool[i].hi) { r = &g_pool[i]; break; }
                                           else if (addr >= g_pool[i].lo && addr < g_pool[i].hi && addr + len <= g_pool[i].end) across = 1;
    if (r) { serial = r->serial; lazy = __atomic_load_n(&r->lazy, __ATOMIC_ACQUIRE); if (lazy == 1 && r->lazy_at && pool_ns() < r->lazy_at) lazy = 2; }
    pthread_rwlock_unlock(&g_pool_mu);
    if (lazy && !back) return r;   // (not kept in the cache, which holds pools with their buffer)
    if (lazy == 2) r = NULL;   // its buffer could not be made (pool_back said why), for now or for good
    else if (lazy) { int b = pool_back(r, serial); if (b > 0) goto again; if (b) r = NULL; }
    if (r && back && !__atomic_load_n(&r->used, __ATOMIC_RELAXED) && !__atomic_exchange_n(&r->used, 1, __ATOMIC_RELAXED)) __atomic_fetch_add(&g_used_bytes, r->hi - r->lo, __ATOMIC_RELAXED);
    if (r) { if (c.gen != g) { memset(&c, 0, sizeof c); c.gen = g; } c.p[ck] = r; memmove(&c.last[1], &c.last[0], 3 * sizeof *c.last); c.last[0] = r; }
    if (!r && across) { static uint64_t n; uint64_t k = ++n; if (!(k & (k - 1))) LOG("[RED] [vk] %llu ranges across two chunks of a memory pool (DM_VK_ZC_CHUNK_MB; this one %#llx +%#llx): no buffer for them", (unsigned long long)k, (unsigned long long)addr, (unsigned long long)len); }
    return r;
}
vkpool_t *vk_pool_of(uint64_t addr, uint64_t len) { return pool_find(addr, len, 1); }
uint32_t vk_pool_gen(void) { return __atomic_load_n(&g_pool_gen, __ATOMIC_ACQUIRE); }   // pools added or removed (gfx_vk_exec.c's descriptor set memo: vk_pool_of's results hold while it is unchanged)
int vk_buf_at(uint64_t addr, uint64_t len, VkBuffer *buf, VkDeviceSize *off) {
    if (!len) len = 1;
    if (len > UINT64_MAX - addr) return 0;
    vkpool_t *p = vk_pool_of(addr, len);
    // a sparse window's chunk holds only the pools homed on it: a range with a page not homed is looked up through the page table first (one physical run)
    if (p && sparse_window_gap(p, addr, len)) {
        uint64_t physical; vkpool_t *q; if (nvn_sparse_address_translate(addr, len, &physical) && (q = vk_pool_of(physical, len))) { p = q; addr = physical; } }
    if (!p) { uint64_t physical; if (nvn_sparse_address_translate(addr, len, &physical)) { p = vk_pool_of(physical, len); if (p) addr = physical; } }
    if (!p) return 0;
    *buf = p->buf; *off = addr - p->lo + p->boff; return 1;
}
int mtl_addr(uint64_t addr, uint64_t len, void **buf, uint64_t *off) {
    vkpool_t *p = pool_find(addr, len ? len : 1, 0);
    if (!p) return 0;
    if (buf) *buf = (void *)(uintptr_t)p->lo; if (off) *off = addr - p->lo; return 1;
}
void mtl_alias_drop_pool(const void *pool) { void vk_tex_drop_pool(const void *); vk_tex_drop_pool(pool); }
// The NVN flags of the pool at mem (hle_nvn.c, after mtl_pool_add): a copied pool the CPU maps uncached (CPU_UNCACHED, 0x2) is one the game writes and the GPU reads;
// the game reads GPU results from cached memory, so such a pool is not copied back after each submission
void vk_pool_set_flags(const void *mem, int flags) {
    pthread_rwlock_rdlock(&g_pool_mu);
    for (int i = 0; i < g_npool; i++) if (g_pool[i].base == (uint64_t)(uintptr_t)mem) g_pool[i].flags = flags;   // (every chunk of it)
    pthread_rwlock_unlock(&g_pool_mu);
}
static uint64_t g_sync_bytes, g_sync_full;   // copied pools: bytes copied by the incremental sync, full copies
// Copied pools: the guest's bytes into the GPU copy. The first sync copies the whole pool; later ones copy only the 64 KB blocks with pages the CPU wrote since the last
// sync (nvn_dirty's write-protect tracking: a block is protected again before it is copied, so a write during the copy is caught by the next sync). An 860 MB
// pool copied whole at every submission (Unicorn Overlord on a Legion Y700 2023) ran at a few frames a second
static void vk_pools_sync_(VkCommandBuffer cb);
void vk_pools_sync(VkCommandBuffer cb) { extern int g_prof_on; extern uint64_t g_prof_ns[8]; struct timespec a, b; if (g_prof_on) clock_gettime(CLOCK_MONOTONIC, &a);
    int diag = mem_diag_on(); uint64_t t = diag ? mem_diag_ns() : 0, bytes = diag ? g_sync_bytes : 0;
    vk_pools_sync_(cb); if (diag) mem_diag_note(1, t, g_sync_bytes - bytes);
    if (g_prof_on) { clock_gettime(CLOCK_MONOTONIC, &b); g_prof_ns[2] += (uint64_t)((b.tv_sec - a.tv_sec) * 1000000000ll + (b.tv_nsec - a.tv_nsec)); } }
static void dc_cvac_range(const void *addr, size_t len) {
#if defined(__aarch64__)
    uintptr_t a = (uintptr_t)addr & ~(uintptr_t)63, e = ((uintptr_t)addr + len + 63) & ~(uintptr_t)63;
    for (; a < e; a += 64) __asm__ volatile("dc cvac, %0" :: "r"(a) : "memory");
    __asm__ volatile("dsb ish" ::: "memory");
#else
    (void)addr; (void)len;
#endif
}
static void vk_pools_sync_(VkCommandBuffer cb) {
    (void)cb;
    int diag = mem_diag_on(); uint64_t ns[4] = {0}, amount[4] = {0};
    uint64_t reason_count[4] = {0}, reason_bytes[4] = {0};
    int zc_flush = vk_quirk(VQ_ZC_FLUSH);   // Mali: CPU-cached AHB is not IO-coherent with the GPU
#define SYNC_MEASURE(k, n, op) do { if (diag) { uint64_t t_ = mem_diag_ns(); op; ns[k] += mem_diag_ns() - t_; amount[k] += (n); } else { op; } } while (0)
    enum { BLK = 64 << 10 };
    pthread_rwlock_rdlock(&g_pool_mu);
    for (int i = 0; i < g_npool; i++) {
        vkpool_t *p = &g_pool[i];
        int zc = !p->shadow && zc_flush && p->zero_copy;
        if (!p->shadow && !zc) continue;
        if (zc) { static int said; if (!said++) VKLOG("zero-copy CPU cache sync active (vendor %#x)", V.props.vendorID); }
        uint8_t *lo = (uint8_t *)(uintptr_t)p->lo; uint64_t size = p->hi - p->lo, st = nvn_dirty_now();
        if (!zc && !p->baseline) { p->baseline = malloc(size); if (!p->baseline) die("[RED] [vk] copied-pool baseline allocation failed (%llu bytes)", (unsigned long long)size);
            p->synced = 0; if (mem_diag_on()) VKLOG("[memdiag] copy-back baseline allocated: %.2f MiB", size / 1048576.0); }
        if (!p->span && (p->span = nvn_dirty_span(lo, size))) p->synced = 0;   // tracked only now: copied/flushed whole once more, protected
        if (zc && !p->span) { static int said_untracked; if (!said_untracked++) VKLOG("zero-copy pool has no dirty span: all %llu bytes are cleaned on every submission", (unsigned long long)size); }
        if (!p->synced || !p->span) {   // untracked: every sync copies/flushes all of it
            if (diag) { int reason = !p->synced ? 0 : 1; reason_count[reason]++; reason_bytes[reason] += size; }
            if (p->span) SYNC_MEASURE(1, size, nvn_dirty_protect(lo, size));
            if (zc) {
                SYNC_MEASURE(2, size, dc_cvac_range(lo, size));
            } else {
                SYNC_MEASURE(2, size, memcpy(p->shadow, lo, size)); SYNC_MEASURE(3, size, memcpy(p->baseline, p->shadow, size)); pool_cache_sync(p, 0, 0, size);
            }
            g_sync_bytes += size; g_sync_full++; p->synced = 1; p->baseline_complete = 0; p->stamp0 = p->stamp = st; continue;
        }
        // judged against the sync before the last: a write whose fault took its generation before the last sync's stamp but stored it after that sync looked
        // at its block would otherwise never count (its page is writable from then on, and clean by every later stamp). A dirty block is copied twice
        uint64_t first = size, last = 0;
        uint64_t scan_start = diag ? mem_diag_ns() : 0, work_start = ns[1] + ns[2] + ns[3];
        for (uint64_t off = 0; off < size; off += BLK) {
            uint64_t n = size - off < BLK ? size - off : BLK;
            if (!nvn_dirty_since_span(p->span, lo + off, n, p->stamp0)) continue;
            SYNC_MEASURE(1, n, nvn_dirty_protect(lo + off, n));
            if (zc) {
                SYNC_MEASURE(2, n, dc_cvac_range(lo + off, n));
            } else {
                SYNC_MEASURE(2, n, memcpy(p->shadow + off, lo + off, n));
                if (p->baseline_complete) SYNC_MEASURE(3, n, memcpy(p->baseline + off, p->shadow + off, n));
            }
            g_sync_bytes += n;
            if (off < first) first = off; last = off + n;
        }
        // A full merge already refreshed the baseline; only uploaded blocks changed. A pool synced again with no merge since (no completion) takes a full snapshot.
        if (diag) { ns[0] += mem_diag_ns() - scan_start - (ns[1] + ns[2] + ns[3] - work_start); amount[0] += size; }
        if (!zc && !p->baseline_complete) {
            if (diag) { int reason = p->flags & 0x2 ? 2 : 3; reason_count[reason]++; reason_bytes[reason] += size; }
            SYNC_MEASURE(3, size, memcpy(p->baseline, p->shadow, size));
        }
        if (!zc && last) pool_cache_sync(p, 0, first, last);
        p->baseline_complete = 0;
        p->stamp0 = p->stamp; p->stamp = st;
    }
    pthread_rwlock_unlock(&g_pool_mu);
    if (diag) for (unsigned k = 0; k < 4; k++) mem_diag_note(6 + k, mem_diag_ns() - ns[k], amount[k]);
    if (diag) mem_diag_baselines(reason_count, reason_bytes);
#undef SYNC_MEASURE
    static uint64_t n, last; if (++n % 600 == 0) { VKLOG("copied pools: %.1f MB synced in the last 600 submissions (%.2f MB each), %llu full copies so far", (g_sync_bytes - last) / 1048576.0, (g_sync_bytes - last) / 600.0 / 1048576.0, (unsigned long long)g_sync_full); last = g_sync_bytes; }
}
// Copied pools after a submission: merge GPU changes against their baseline, preserving independent CPU writes made after the sync. Never-synced pools are left alone.
// A CPU-uncached pool (vk_pool_set_flags) takes back only the ranges the submission's GPU writes covered (sub_gpu_wrote):
// copying 860 MB back after every submission held Unicorn Overlord to a few frames a second
struct vksub; static void pools_copy_back(const struct vksub *s);

// ---------------- submission slots ----------------
#define NSLOT 6
#define MAIN_CBS 32   // (allocated as used: DM_VK_PASS_SPLIT cuts inside passes as well)
// GPU time: a timestamp at the start and end of each submission's main command buffer (one queue: their sum is the time the GPU was busy)
static VkQueryPool g_tsq; uint64_t g_gpu_ns;
// Timestamp counters (ReportCounter TIMESTAMP): each writes a GPU timestamp where it is in the command stream (CQ per slot), and at completion it gets the guest
// clock now less how long before the submission's end the GPU passed it. They used to all get the completion time of their submission: a game timing its GPU
// work between two counters read 0 when both were in one submission and the gap between completions (our CPU replay included) when not. Xenoblade Chronicles 3
// sizes its frame by that time (dynamic resolution): its main pass went between 960x544 and 776x440 every few frames while the camera turned; with GPU times
// the size holds steady
enum { CQ = 64 };
static VkQueryPool g_cq;
// Occlusion queries: one pool shared by every submission, its slots recycled by the completion thread with hostQueryReset (a device without it cannot give a
// query back while later submissions use the pool, so it keeps the constant). One query per run of draws between two counter ops inside a pass, so the cost
// follows the game's counter ops rather than its draws (FFR's hall: 506 reports and 563 queries a frame for 1425 draws)
enum { OQ_N = 8192, OQ_DEFAULT = 1 };   // on by default: the counter exists for the game's own culling, so a profile opts out only when measured to lose
static VkQueryPool g_oqpool; static int g_oq_precise;   // precise: exact sample counts, else a query answers only zero / nonzero (what a visibility test reads)
#define SCRATCH_BLOCK (8u << 20)
typedef struct { VkBuffer b; VkDeviceMemory m; uint8_t *p; VkDeviceSize size, used; } scratch_blk;
typedef struct { int kind; void *a; void *b; } dfree_t;   // 0 buffer+memory, 1 image+memory, 2 view
typedef struct { int kind; volatile uint32_t *val; uint32_t mode, v; uint64_t addr; uint32_t type; int q; uint64_t oq0; uint32_t oqn, oql; } post_op;   // q: a timestamp counter's query in g_cq, or -1
// kind 3: a samples-passed report's segment (oq0/oqn its queries by sequence number, oql the draws of it that count one sample without a query, mode a reset
// since the last report), added to the running count and written at its submission's completion; kind 4: a samples-passed reset's queries, given back unread
struct vksub {
    VkCommandPool pool; VkCommandBuffer up, main; int up_used;
    VkCommandBuffer mains[MAIN_CBS]; int nmain_alloc, nmain_used, cb_err;
    VkCommandBuffer ups[MAIN_CBS]; int nup_alloc, nup_used; int nmain_sent;   // upload command buffers in order (one per part sent early), main buffers already submitted   // the submission's main command buffers in order (vk_cmd_split); main = the one being recorded
    uint64_t fence;   // the fence this slot last committed with (0 = never)
    int ncq;          // timestamp counter queries used in this submission (g_cq)
    scratch_blk *blk; int nblk, capblk;
    VkDescriptorPool *dp; int ndp, capdp, dp_cur;
    uint32_t dp_used[9], dp_sets; int dp_counted; int no_ts;   // what pool dp_cur has given out (vk_alloc_set)
    dfree_t *df; int ndf, capdf;
    post_op *post; int npost, cappost;
    struct { uint64_t lo, hi; } gw[64]; int ngw, readback_ranges;   // GPU writes into pool memory in this submission (sub_gpu_wrote), for pools_copy_back: nearby ones merged, and once full each joins the nearest
};
enum { GW_SUB = 64 };
static vksub_t g_slot[NSLOT]; static int g_cur = -1; uint64_t g_cmd_gen;   // g_cmd_gen: main command buffers begun (gfx_vk_exec.c bind cache)
static pthread_mutex_t g_df_mu = PTHREAD_MUTEX_INITIALIZER;   // the slots' deferred-free lists (df, ndf, capdf): df_add says why
static uint64_t pool_merge_back(vkpool_t *p, uint64_t lo, uint64_t hi) {
    int diag = mem_diag_on(); uint64_t t = diag ? mem_diag_ns() : 0;
    uint64_t bytes = 0;
    uint8_t after[4096];
    // A whole-pool copy overwrote new CPU data even outside GPU writes (reproduced with independent bytes in one cache line).
    for (uint64_t off = lo - p->lo, end = hi - p->lo; off < end; ) {
        size_t n = end - off < sizeof after ? (size_t)(end - off) : sizeof after;
        // Direct scans of mapped memory reached 1 s on Mali; stage once so byte comparisons use CPU memory.
        memcpy(after, p->shadow + off, n);
        const uint8_t *src = after; uint8_t *base = p->baseline + off, *dst = (uint8_t *)(uintptr_t)(p->lo + off);
        if (memcmp(base, src, n)) {
            dm_guest_write_prepare(dst, n);
            for (size_t i = 0; i < n; ) {
                if (base[i] == src[i]) { i++; continue; }
                size_t a = i++; while (i < n && base[i] != src[i]) i++;
                memcpy(dst + a, src + a, i - a); memcpy(base + a, src + a, i - a); bytes += i - a;
            }
        }
        off += n;
    }
    if (diag) mem_diag_note(5, t, hi - lo);
    return bytes;
}
static void pools_copy_back(const struct vksub *s) {
    int diag = mem_diag_on(); uint64_t t = diag ? mem_diag_ns() : 0, bytes = 0;
    uint64_t invalidate_ns = 0, invalidate_calls = 0, invalidate_bytes = 0;
    pthread_rwlock_rdlock(&g_pool_mu);
    for (int i = 0; i < g_npool; i++) { vkpool_t *p = &g_pool[i]; if (!p->shadow || !p->synced) continue;
        uint64_t first = 0, last = p->hi - p->lo;
        // Mali: full invalidation took 13 ms per submission; eligible ranges cover every GPU write.
        // Other shadow bytes stay unchanged; the next sync overwrites whole dirty blocks before snapshotting them.
        if (s->readback_ranges) {
            first = last; last = 0;
            for (int k = 0; k < s->ngw; k++) { uint64_t lo = s->gw[k].lo > p->lo ? s->gw[k].lo : p->lo, hi = s->gw[k].hi < p->hi ? s->gw[k].hi : p->hi;
                if (lo < hi) { if (lo - p->lo < first) first = lo - p->lo; if (hi - p->lo > last) last = hi - p->lo; } }
        }
        if (first < last) {
            uint64_t start = diag && p->noncoherent ? mem_diag_ns() : 0;
            pool_cache_sync(p, 1, first, last);
            if (diag && p->noncoherent) { invalidate_ns += mem_diag_ns() - start; invalidate_calls++; invalidate_bytes += last - first; }
        }
        if (!(p->flags & 0x2) && !s->readback_ranges) { bytes += pool_merge_back(p, p->lo, p->hi); p->baseline_complete = 1; continue; }
        // The baseline stays complete after a merge of the tracked ranges, for NVN CPU_UNCACHED pools too after a submission with an unknown writer: those pools
        // trust the tracked ranges, as before the baseline (an untracked GPU write stays in the GPU copy only and is merged with a later tracked range over it).
        // Taking a full snapshot at the next sync instead copied the whole pool before every submission: Unicorn Overlord's 860 MB CPU_UNCACHED pool, as before
        p->baseline_complete = 1;
        for (int k = 0; k < s->ngw; k++) { uint64_t lo = s->gw[k].lo > p->lo ? s->gw[k].lo : p->lo, hi = s->gw[k].hi < p->hi ? s->gw[k].hi : p->hi;
            if (lo < hi) bytes += pool_merge_back(p, lo, hi); } }
    pthread_rwlock_unlock(&g_pool_mu);
    if (diag) {
        uint64_t total = mem_diag_ns() - t;
        mem_diag_note(2, t, bytes);
        mem_diag_copyback(total, invalidate_ns, invalidate_calls, invalidate_bytes);
        static uint64_t seen, narrowed; if (s->readback_ranges) narrowed++;
        if (++seen <= 3 || seen % 600 == 0) VKLOG("[memdiag] readback coverage: %llu range submissions / %llu total (others retain full cached-pool merges)", (unsigned long long)narrowed, (unsigned long long)seen);
    }
}
int vk_readback_ranges(void) { return g_cur >= 0 && g_slot[g_cur].readback_ranges; }
void vk_readback_unknown(void) { if (g_cur >= 0) g_slot[g_cur].readback_ranges = 0; }
static VkCommandBuffer g_slot_main_cb(void) { return g_slot[g_cur].main; }
// DM_VK_PASS_TIMES=1: a timestamp before and after every render pass (the replay's per-frame line then lists the passes that cost the most GPU time)
enum { PASSQ = 512 };   // passes (and dispatches) timed per submission
static VkQueryPool g_pq; static int g_pq_on = -1;
typedef struct { uint32_t w, h, fmt, draws, fidx; } pass_meta;   // fidx: the pass's place in its frame (submissions are cut every DM_VK_CB_DRAWS draws)
enum { FPASSQ = 512 }; static int g_fpass;   // passes of the frame so far
void vk_pass_frame(void) { g_fpass = 0; }   // a present: the next pass is the frame's first
static pass_meta g_pmeta[NSLOT][PASSQ]; static int g_npass[NSLOT];
static double g_pacc[FPASSQ]; static uint32_t g_pcnt[FPASSQ]; static pass_meta g_plast[FPASSQ]; static int g_pmax;   // by the pass's place in its frame (the completion thread adds)
static int pass_times_on(void) { if (g_pq_on < 0) { const char *e = getenv("DM_VK_PASS_TIMES"); g_pq_on = e && atoi(e); } return g_pq_on && g_pq; }
void vk_pass_ts(int end, uint32_t w, uint32_t h, uint32_t fmt, uint32_t draws) {
    if (!pass_times_on() || g_cur < 0) return; int *n = &g_npass[g_cur]; if (*n >= PASSQ) return;
    vkCmdWriteTimestamp(g_slot_main_cb(), end ? VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT : VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, g_pq, (uint32_t)(g_cur * PASSQ * 2 + *n * 2 + end));
    if (end) { g_pmeta[g_cur][*n] = (pass_meta){w, h, fmt, draws, (uint32_t)(g_fpass < FPASSQ - 1 ? g_fpass : FPASSQ - 1)}; (*n)++; g_fpass++; }
}
void vk_pass_report(void) {   // the most expensive passes since the last report, then the counters start again
    if (!pass_times_on()) return;
    static int idx[FPASSQ]; int m = g_pmax; for (int i = 0; i < m; i++) idx[i] = i;
    for (int i = 0; i < m; i++) for (int j = i + 1; j < m; j++) if (g_pcnt[idx[j]] && (!g_pcnt[idx[i]] || g_pacc[idx[j]] / g_pcnt[idx[j]] > g_pacc[idx[i]] / g_pcnt[idx[i]])) { int t = idx[i]; idx[i] = idx[j]; idx[j] = t; }
    double tot = 0; for (int i = 0; i < m; i++) if (g_pcnt[i]) tot += g_pacc[i] / g_pcnt[i];
    char b[3000]; int o = snprintf(b, sizeof b, "passes by GPU time (%d passes, %.2f ms in passes per frame):", m, tot);
    for (int i = 0; i < m && i < 20 && o < (int)sizeof b - 80; i++) { int k = idx[i]; if (!g_pcnt[k]) continue;
        if (g_plast[k].fmt == PT_DISPATCH) o += snprintf(b + o, sizeof b - (size_t)o, " #%d %.2f ms (dispatch %ux%ux%u);", k, g_pacc[k] / g_pcnt[k], g_plast[k].w, g_plast[k].h, g_plast[k].draws);
        else o += snprintf(b + o, sizeof b - (size_t)o, " #%d %.2f ms (%ux%u fmt %u, %u draws over %u px wide);", k, g_pacc[k] / g_pcnt[k], g_plast[k].w, g_plast[k].h, g_plast[k].fmt, g_plast[k].draws & 0xffff, g_plast[k].draws >> 16); }
    { extern uint64_t g_nvn_discards[2]; static uint64_t pd0, pd1; o += snprintf(b + o, sizeof b - (size_t)o, " discards since: colour %llu, depth %llu", (unsigned long long)(g_nvn_discards[0] - pd0), (unsigned long long)(g_nvn_discards[1] - pd1)); pd0 = g_nvn_discards[0]; pd1 = g_nvn_discards[1]; }
    VKLOG("%s", b);
    memset(g_pacc, 0, sizeof g_pacc); memset(g_pcnt, 0, sizeof g_pcnt); g_pmax = 0;
}
// one submission at a time: the game's (hle_nvn.c holds its own lock around them) and the backend's own (texel readback, present)
static pthread_mutex_t g_sub_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_fence;   // fence of the last commit
static VkSemaphore g_timeline;   // submission f signals the value f (V.has_timeline), else g_fring[f % NFRING]
#define NFRING 16   // more than the submissions in flight (NSLOT: mtl_sub_begin's slot_recycle waits for the slot's last one)
static VkFence g_fring[NFRING];
static pthread_mutex_t g_done_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_done_cv = PTHREAD_COND_INITIALIZER;
static uint64_t g_done;
static void slots_init(void) {
    VkSemaphoreTypeCreateInfo ti = {VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, NULL, VK_SEMAPHORE_TYPE_TIMELINE, 0};
    VkSemaphoreCreateInfo si = {VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &ti};
    if (V.has_timeline) VKCHK(vkCreateSemaphore(V.dev, &si, NULL, &g_timeline));
    else for (int i = 0; i < NFRING; i++) { VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; VKCHK(vkCreateFence(V.dev, &fi, NULL, &g_fring[i])); }
    VkQueryPoolCreateInfo qi = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, NULL, 0, VK_QUERY_TYPE_TIMESTAMP, 2 * NSLOT};
    if (V.props.limits.timestampComputeAndGraphics && vkCreateQueryPool(V.dev, &qi, NULL, &g_tsq)) g_tsq = VK_NULL_HANDLE;
    VkQueryPoolCreateInfo cqi = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, NULL, 0, VK_QUERY_TYPE_TIMESTAMP, NSLOT * CQ};
    if (!g_tsq || vkCreateQueryPool(V.dev, &cqi, NULL, &g_cq)) g_cq = VK_NULL_HANDLE;
    { const char *e = getenv("DM_VK_PASS_TIMES"); if (e && atoi(e)) { VkQueryPoolCreateInfo pq = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, NULL, 0, VK_QUERY_TYPE_TIMESTAMP, NSLOT * PASSQ * 2}; if (vkCreateQueryPool(V.dev, &pq, NULL, &g_pq)) g_pq = VK_NULL_HANDLE; } }
    { const char *e = getenv("DM_VK_OCCLUSION"); int want = e ? atoi(e) : OQ_DEFAULT;
      const char *pe = getenv("DM_VK_OCCLUSION_PRECISE"); g_oq_precise = V.oq_precise && (!pe || atoi(pe));
      if (want && V.has_hqreset && vkCmdBeginQuery && vkCmdEndQuery && vkResetQueryPool) {
          VkQueryPoolCreateInfo oi = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, NULL, 0, VK_QUERY_TYPE_OCCLUSION, OQ_N};
          if (!vkCreateQueryPool(V.dev, &oi, NULL, &g_oqpool)) { vkResetQueryPool(V.dev, g_oqpool, 0, OQ_N); vk_oq_init(1, OQ_N);
              VKLOG("occlusion queries: counted on the GPU (%s; a ring of %d; DM_VK_OCCLUSION=0: the constant)", g_oq_precise ? "precise counts" : "not precise: a nonzero count for any sample", OQ_N); } }
      if (!g_oqpool) { vk_oq_init(0, OQ_N);
          if (want) VKLOG("occlusion queries: %s: every samples-passed report writes the constant", V.has_hqreset ? "no occlusion query pool" : "no hostQueryReset"); } }
    for (int i = 0; i < NSLOT; i++) {
        // not TRANSIENT, and reset by command buffer (see slot_recycle)
        VkCommandPoolCreateInfo ci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, V.qf};
        VKCHK(vkCreateCommandPool(V.dev, &ci, NULL, &g_slot[i].pool));
        VkCommandBuffer cb[2]; VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, g_slot[i].pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 2};
        VKCHK(vkAllocateCommandBuffers(V.dev, &ai, cb)); g_slot[i].up = g_slot[i].ups[0] = cb[0]; g_slot[i].main = g_slot[i].mains[0] = cb[1]; g_slot[i].nmain_alloc = 1; g_slot[i].nup_alloc = 1;
    }
}
uint64_t vk_fence_done(void) { return __atomic_load_n(&g_done, __ATOMIC_ACQUIRE); }   // written under g_done_mu (for the waiters) with a release store
int mtl_wait(uint64_t fence, uint64_t timeout_ns);
// Without timeline semaphores only the completion thread waits on the ring's fences, in submission order (a fence tells nothing of the submissions before
// it); everyone else waits for the completion thread to pass the fence (g_done), so a fence is never waited on while the commit resets it for reuse
static void wait_fence(uint64_t f) {
    if (!f) return;
    if (!V.has_timeline) { mtl_wait(f, ~0ull); return; }
    VkSemaphoreWaitInfo wi = {VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, NULL, 0, 1, &g_timeline, &f};
    VkResult r = vkWaitSemaphores(V.dev, &wi, UINT64_MAX); if (r != VK_SUCCESS) die("[vk] GPU timeline wait did not complete: %d", r);
}
// The slot's command buffers are reset on the completion thread once its submission is done (completion_main), not when the replay begins them again: an
// implicit reset at vkBeginCommandBuffer took 7% of Xenoblade Chronicles 3's replay thread at a submission's start and more at every part (its battles
// replay ~3,000 draws a frame on a thread that is the frame's limit). The slot is then taken only after the completion thread has passed it (mtl_wait, g_done)
// rather than as soon as the GPU has. DM_VK_X_NOPRERESET=1 (start-up): reset as they are begun
static int g_prereset = -1;
static void slot_recycle(vksub_t *s) {   // the GPU has passed this slot's last submission: free what it held, rewind its allocators
    if (g_prereset < 0) { const char *e = getenv("DM_VK_X_NOPRERESET"); g_prereset = !(e && atoi(e)); }
    if (g_prereset) mtl_wait(s->fence, ~0ull); else wait_fence(s->fence);
    pthread_mutex_lock(&g_df_mu); dfree_t *df = s->df; int ndf = s->ndf; s->df = NULL; s->ndf = s->capdf = 0; pthread_mutex_unlock(&g_df_mu);   // the list taken whole: a game thread may add to it meanwhile
    for (int i = 0; i < ndf; i++) {
        dfree_t *d = &df[i];
        if (d->kind == 0) { vkDestroyBuffer(V.dev, (VkBuffer)d->a, NULL); if (d->b) vkFreeMemory(V.dev, (VkDeviceMemory)d->b, NULL); }
        else if (d->kind == 1) { vkDestroyImage(V.dev, (VkImage)d->a, NULL); if (d->b) vkFreeMemory(V.dev, (VkDeviceMemory)d->b, NULL); }
        else if (d->kind == 4) { void img_sub_free_(void *); vkDestroyImage(V.dev, (VkImage)d->a, NULL); img_sub_free_(d->b); }
        else if (d->kind == 2) vkDestroyImageView(V.dev, (VkImageView)d->a, NULL);
        else if (d->kind == 3) vkDestroyBufferView(V.dev, (VkBufferView)d->a, NULL);
    }
    free(df);
    for (int i = 0; i < s->nblk; i++) s->blk[i].used = 0;
    for (int i = 0; i < s->ndp; i++) vkResetDescriptorPool(V.dev, s->dp[i], 0);
    s->dp_cur = 0; s->dp_counted = -1;
    // The pool is not reset: each command buffer is reset as it is begun again (the pool allows it). A reset of the transient pool made Adreno's driver free the
    // command memory and map it again as the next submission grew (ioctl, mmap and munmap): in Xenoblade Chronicles 3's battles the submission's start took 21%
    // of the replay thread, now 9%, and frames went from about 42 to 38 ms
}
static vksub_t *cur(void) { if (g_cur < 0) die("[vk] no open submission"); return &g_slot[g_cur]; }
// The submit thread (DM_VK_SUBMIT_THREAD, quirk submit_thread): the replay hands each finished submission to a FIFO and goes on recording; one thread calls
// vkQueueSubmit in FIFO order. Timeline semaphores only: the completion thread may then wait on a value whose submission is still in the FIFO.
// Anything else that uses the queue (present, device-idle waits) must call vk_sq_drain first, or it overtakes work it depends on
#define SUBQ 64
typedef struct { VkCommandBuffer cbs[1 + MAIN_CBS]; uint32_t ncb; uint64_t sig; } subjob;
static subjob g_sq[SUBQ]; static uint64_t g_sq_head, g_sq_tail;   // submitted / enqueued, under g_sq_mu
static pthread_mutex_t g_sq_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_sq_cv = PTHREAD_COND_INITIALIZER, g_sq_done = PTHREAD_COND_INITIALIZER;
static int g_sq_on = -1;
extern uint64_t g_ns_submit;
static void queue_submit(const VkSubmitInfo *si, VkFence fe, const char *what) {
    struct timespec t0, t1; clock_gettime(CLOCK_MONOTONIC, &t0);
    pthread_mutex_lock(&g_vk_queue_mu); VkResult r = vkQueueSubmit(V.q, 1, si, fe); pthread_mutex_unlock(&g_vk_queue_mu);
    clock_gettime(CLOCK_MONOTONIC, &t1); __atomic_fetch_add(&g_ns_submit, (uint64_t)((t1.tv_sec - t0.tv_sec) * 1000000000ll + (t1.tv_nsec - t0.tv_nsec)), __ATOMIC_RELAXED);
    if (r) { void vk_crumbs_report(void); vk_crumbs_report(); die("[vk] vkQueueSubmit%s: %d (device lost?)", what, r); }
}
static void *sq_main(void *a) {
    (void)a; pthread_setname_np(pthread_self(), "vk submit");
    for (;;) {
        pthread_mutex_lock(&g_sq_mu); while (g_sq_head == g_sq_tail) pthread_cond_wait(&g_sq_cv, &g_sq_mu);
        subjob j = g_sq[g_sq_head % SUBQ]; pthread_mutex_unlock(&g_sq_mu);
        VkTimelineSemaphoreSubmitInfo ts = {VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, NULL, 0, NULL, 1, &j.sig};
        VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, j.sig ? &ts : NULL, 0, NULL, NULL, j.ncb, j.cbs, j.sig ? 1u : 0u, &g_timeline};
        queue_submit(&si, VK_NULL_HANDLE, " (submit thread)");
        pthread_mutex_lock(&g_sq_mu); g_sq_head++; pthread_cond_broadcast(&g_sq_done); pthread_mutex_unlock(&g_sq_mu);
    }
    return NULL;
}
static int sq_on(void) {   // replay thread
    if (g_sq_on < 0) {
        const char *e = getenv("DM_VK_SUBMIT_THREAD"); int on = e && *e ? atoi(e) != 0 : vk_quirk(VQ_SUBMIT_THREAD);
        pthread_t t; if (on && V.has_timeline && !pthread_create(&t, NULL, sq_main, NULL)) pthread_detach(t); else on = 0;
        VKLOG("submit thread: %s (DM_VK_SUBMIT_THREAD%s)", on ? "on" : "off", V.has_timeline ? "" : "; needs timeline semaphores");
        __atomic_store_n(&g_sq_on, on, __ATOMIC_RELEASE);
    }
    return g_sq_on;
}
static void sq_push(const VkCommandBuffer *cbs, uint32_t n, uint64_t sig) {
    pthread_mutex_lock(&g_sq_mu); while (g_sq_tail - g_sq_head >= SUBQ) pthread_cond_wait(&g_sq_done, &g_sq_mu);
    subjob *j = &g_sq[g_sq_tail % SUBQ]; memcpy(j->cbs, cbs, n * sizeof *cbs); j->ncb = n; j->sig = sig;
    g_sq_tail++; pthread_cond_signal(&g_sq_cv); pthread_mutex_unlock(&g_sq_mu);
}
void vk_sq_drain(void) {   // returns once everything handed to the submit thread before the call is in the queue
    if (__atomic_load_n(&g_sq_on, __ATOMIC_ACQUIRE) <= 0) return;
    pthread_mutex_lock(&g_sq_mu); uint64_t t = g_sq_tail; while (g_sq_head < t) pthread_cond_wait(&g_sq_done, &g_sq_mu); pthread_mutex_unlock(&g_sq_mu);
}
int vk_sub_open(void) { return g_cur >= 0; }
// A long submission is recorded into several command buffers, submitted together in order: Adreno's driver refuses a command buffer past some size at
// vkEndCommandBuffer (VK_ERROR_OUT_OF_HOST_MEMORY), which NEO's handheld frames reached at about the 712th draw. The caller has ended the render pass.
static void vk_cmd_split_(void);
static void pools_readback_barrier(VkCommandBuffer cb);
void vk_cmd_split(void) { extern int g_prof_on; extern uint64_t g_prof_ns[8]; struct timespec a, b; if (g_prof_on) clock_gettime(CLOCK_MONOTONIC, &a);
    vk_cmd_split_(); if (g_prof_on) { clock_gettime(CLOCK_MONOTONIC, &b); g_prof_ns[6] += (uint64_t)((b.tv_sec - a.tv_sec) * 1000000000ll + (b.tv_nsec - a.tv_nsec)); } }
static void vk_cmd_split_(void) {
    vksub_t *s = cur(); if (s->nmain_used == MAIN_CBS || s->nup_used == MAIN_CBS) return;
    pools_readback_barrier(s->main);
    if (vkEndCommandBuffer(s->main) < 0) { s->cb_err = 1; static int n; if (n++ < 3) VKLOG("[RED] a part of a long submission was refused at its end (part %d)", s->nmain_used); }
    // what is recorded so far goes to the GPU now, as a submission of its own (with its uploads first): Adreno refuses a single submission past about
    // 700 draws (NEO's handheld frames: VK_ERROR_OUT_OF_HOST_MEMORY at vkEndCommandBuffer whatever the draws were, and in one command buffer or several)
    const char *se = getenv("DM_VK_SUBMIT_SPLIT"); int send = !(se && !atoi(se));   // on unless DM_VK_SUBMIT_SPLIT=0
    if (send && !s->cb_err) {
        VkCommandBuffer cbs[2]; uint32_t n = 0;
        if (s->up_used) { vk_img_barrier_all(s->up); if (vkEndCommandBuffer(s->up) < 0) s->cb_err = 1; cbs[n++] = s->up; }
        cbs[n++] = s->main;
        if (!s->cb_err) {
            if (sq_on()) sq_push(cbs, n, 0);
            else { VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, n, cbs, 0, NULL}; queue_submit(&si, VK_NULL_HANDLE, " (part)"); }
            { static int n; if (n++ < 3) VKLOG("a long submission: part %d sent early", s->nmain_used); }
            s->nmain_sent = s->nmain_used;
            if (s->up_used) {   // the next part records its uploads into a fresh upload buffer
                if (s->nup_used == s->nup_alloc) { VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, s->pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
                    VKCHK(vkAllocateCommandBuffers(V.dev, &ai, &s->ups[s->nup_alloc])); s->nup_alloc++; }
                s->up = s->ups[s->nup_used++]; s->up_used = 0;
            }
        }
    }
    if (s->nmain_used == s->nmain_alloc) { VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, s->pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        VKCHK(vkAllocateCommandBuffers(V.dev, &ai, &s->mains[s->nmain_alloc])); s->nmain_alloc++; }
    s->main = s->mains[s->nmain_used++];
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT}; VKCHK(vkBeginCommandBuffer(s->main, &bi)); g_cmd_gen++;
}   // outside a submission nothing may be recorded (present, a pool finalized between frames)
VkCommandBuffer vk_cmd(void) { return cur()->main; }
int vk_cmd_parts_left(void) { vksub_t *s = cur(); return MAIN_CBS - (s->nmain_used > s->nup_used ? s->nmain_used : s->nup_used); }   // parts vk_cmd_split can still begin (gfx_vk_exec.c pass splits)
uint64_t g_up_gen;   // upload command buffers begun (gfx_vk_tex.c lin_copy: once per upload buffer)
VkCommandBuffer vk_upload_cmd(void) {
    vksub_t *s = cur();
    if (!s->up_used) { VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT}; VKCHK(vkBeginCommandBuffer(s->up, &bi)); s->up_used = 1; g_up_gen++; }
    return s->up;
}
void *vk_scratch(VkDeviceSize n, VkDeviceSize align, VkBuffer *buf, VkDeviceSize *off) {
    vksub_t *s = cur(); if (!align) align = 16;
    for (int i = 0; i < s->nblk; i++) {
        scratch_blk *b = &s->blk[i]; VkDeviceSize o = (b->used + align - 1) & ~(align - 1);
        if (o + n <= b->size) { b->used = o + n; *buf = b->b; *off = o; return b->p + o; }
    }
    if (s->nblk == s->capblk) { s->capblk = s->capblk ? 2 * s->capblk : 8; s->blk = realloc(s->blk, s->capblk * sizeof *s->blk); }
    scratch_blk *b = &s->blk[s->nblk++]; memset(b, 0, sizeof *b);
    static VkDeviceSize blk = 0; if (!blk) { const char *e = getenv("DM_VK_SCRATCH_MB"); blk = e && atoi(e) > 0 ? (VkDeviceSize)atoi(e) << 20 : SCRATCH_BLOCK; }
    b->size = n > blk ? (n + 0xffff) & ~0xffffull : blk;
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, b->size, POOL_USAGE, VK_SHARING_MODE_EXCLUSIVE};
    VKCHK(vkCreateBuffer(V.dev, &bi, NULL, &b->b));
    VkMemoryRequirements req; vkGetBufferMemoryRequirements(V.dev, b->b, &req);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req.size, vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0)};
    VKCHK(vkAllocateMemory(V.dev, &ai, NULL, &b->m)); VKCHK(vkBindBufferMemory(V.dev, b->b, b->m, 0));
    void *m; VKCHK(vkMapMemory(V.dev, b->m, 0, VK_WHOLE_SIZE, 0, &m)); b->p = m;
    b->used = n; *buf = b->b; *off = 0; return b->p;
}
// The deferred frees have a lock of their own: the replay thread adds to its slot's list while it records (holding g_sub_lock for the whole submission), and a game
// thread that finalizes a pool (nvnMemoryPoolFinalize → mtl_pool_del) adds to the same list without g_sub_lock. Unlocked, two first adds to a recycled slot crashed
// Animal Crossing: New Horizons' release build (SIGSEGV in df_add: one thread had set capdf, the other wrote through the df still NULL). g_df_mu is above slot_recycle
static void df_add(int kind, void *a, void *b) {
    // DM_VK_X_LEAK=<mask> (live, debugging): the kinds whose bit is set (1 buffers, 2 images, 4 image views, 8 buffer views, 16 images in a block's slot) are never destroyed,
    // so no handle value is used twice (a cache keyed by a handle cannot meet a new object at an old address). Memory grows: for A/B runs only
    { const char *e = getenv("DM_VK_X_LEAK"); if (e && (atoi(e) >> kind & 1)) { static int n; if (!n++) VKLOG("[RED] DM_VK_X_LEAK=%s: freed Vulkan objects of those kinds are leaked", e); return; } }
    pthread_mutex_lock(&g_df_mu);
    if (g_cur >= 0) {
        vksub_t *s = &g_slot[g_cur]; if (s->ndf == s->capdf) { s->capdf = s->capdf ? 2 * s->capdf : 64; s->df = realloc(s->df, s->capdf * sizeof *s->df); }
        s->df[s->ndf++] = (dfree_t){kind, a, b};
        pthread_mutex_unlock(&g_df_mu); return;
    }
    pthread_mutex_unlock(&g_df_mu);
    {   // outside a submission (a pool finalized between frames): after everything submitted so far
        wait_fence(g_fence);
        if (kind == 0) { vkDestroyBuffer(V.dev, (VkBuffer)a, NULL); if (b) vkFreeMemory(V.dev, (VkDeviceMemory)b, NULL); }
        else if (kind == 1) { vkDestroyImage(V.dev, (VkImage)a, NULL); if (b) vkFreeMemory(V.dev, (VkDeviceMemory)b, NULL); }
        else if (kind == 4) { void img_sub_free_(void *); vkDestroyImage(V.dev, (VkImage)a, NULL); img_sub_free_(b); }
        else if (kind == 2) vkDestroyImageView(V.dev, (VkImageView)a, NULL);
        else vkDestroyBufferView(V.dev, (VkBufferView)a, NULL);
    }
}
// Image memory. Small images share blocks: each allocation the driver makes is a mapping of the process (Adreno maps them all), and a game with thousands of textures
// ran towards the kernel's per-process mapping limit (Xenoblade Chronicles 3: about 9,400 driver mappings in its first area, 2,216 of them 172 KB). Images up to
// IMG_SLOT_MAX take a slot of a block (64 slots, 2 MB to IMG_BLOCK bytes), in size classes 2^(k/2) x 4 KB apart (a slot is at most 41% larger than the image); larger ones, or
// ones that need more than 4 KB alignment, get memory of their own
enum { IMG_CLASSES = 18, IMG_BLOCK = 32 << 20 };
#define IMG_SLOT_MAX ((VkDeviceSize)2 << 20)
typedef struct imgblk { VkDeviceMemory m; uint32_t type, cls, nslot, nfree; uint64_t bits[128]; struct imgblk *next; } imgblk;   // bits: 1 = slot free
typedef struct { imgblk *b; uint32_t slot; } imgsub;
static imgblk *g_imgblk[IMG_CLASSES]; static pthread_mutex_t g_imgblk_mu = PTHREAD_MUTEX_INITIALIZER;
static VkDeviceSize img_class_size(int c) { return (c & 1 ? 6144ull : 4096ull) << (c >> 1); }   // 4K, 6K, 8K, 12K, 16K, 24K, ... 2M
VkDeviceMemory vk_image_memory(const VkMemoryRequirements *req, uint32_t type, VkDeviceSize *off, void **sub) {
    *off = 0; *sub = NULL;
    int c = 0; while (c < IMG_CLASSES && img_class_size(c) < req->size) c++;
    static int blocks = -1; if (blocks < 0) { const char *e = getenv("DM_VK_IMG_BLOCKS"); blocks = !(e && !atoi(e)); }   // DM_VK_IMG_BLOCKS=0 (start-up, A/B): every image gets memory of its own
    if (!blocks || c == IMG_CLASSES || req->size > IMG_SLOT_MAX || req->alignment > 4096) {   // memory of its own
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req->size, type}; VkDeviceMemory m;
        return vkAllocateMemory(V.dev, &ai, NULL, &m) ? VK_NULL_HANDLE : m;
    }
    pthread_mutex_lock(&g_imgblk_mu);
    imgblk *b = g_imgblk[c]; while (b && (b->type != type || !b->nfree)) b = b->next;
    if (!b) {
        b = calloc(1, sizeof *b); b->type = type; b->cls = (uint32_t)c; VkDeviceSize bs = img_class_size(c) * 64; if (bs < (2 << 20)) bs = 2 << 20; if (bs > IMG_BLOCK) bs = IMG_BLOCK; b->nslot = (uint32_t)(bs / img_class_size(c));   // 64 slots, 2 MB to 32 MB
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, (VkDeviceSize)b->nslot * img_class_size(c), type};
        if (vkAllocateMemory(V.dev, &ai, NULL, &b->m)) { pthread_mutex_unlock(&g_imgblk_mu); free(b); return VK_NULL_HANDLE; }
        for (uint32_t i = 0; i < b->nslot; i++) b->bits[i >> 6] |= 1ull << (i & 63);
        b->nfree = b->nslot; b->next = g_imgblk[c]; g_imgblk[c] = b;
    }
    uint32_t i = 0; while (!b->bits[i >> 6]) i += 64; i += (uint32_t)__builtin_ctzll(b->bits[i >> 6]);
    b->bits[i >> 6] &= ~(1ull << (i & 63)); b->nfree--;
    pthread_mutex_unlock(&g_imgblk_mu);
    imgsub *s = malloc(sizeof *s); s->b = b; s->slot = i; *sub = s; *off = (VkDeviceSize)i * img_class_size(c);
    return b->m;
}
static void img_sub_free(imgsub *s) {   // the slot is free again; blocks are kept (the next images of the class take them)
    pthread_mutex_lock(&g_imgblk_mu); s->b->bits[s->slot >> 6] |= 1ull << (s->slot & 63); s->b->nfree++; pthread_mutex_unlock(&g_imgblk_mu); free(s);
}
void vk_defer_free_buffer(VkBuffer b, VkDeviceMemory m) { df_add(0, (void *)b, (void *)m); }
void vk_defer_free_image_sub(VkImage i, void *sub) { df_add(4, (void *)i, sub); }
void img_sub_free_(void *s) { img_sub_free((imgsub *)s); }
void vk_defer_free_image(VkImage i, VkDeviceMemory m) { df_add(1, (void *)i, (void *)m); }
void vk_defer_free_view(VkImageView v) { df_add(2, (void *)v, NULL); }
void vk_defer_free_bview(VkBufferView v) { df_add(3, (void *)v, NULL); }
// Descriptor pools: the allocator counts what each set takes and moves to a new pool before any count runs out. Adreno's driver does not refuse an
// allocation past a pool's sizes: it succeeds and the submission then fails as a whole at vkEndCommandBuffer (VK_ERROR_OUT_OF_HOST_MEMORY; NEO's
// handheld frames with 32-slot texture arrays crossed the old 8192 combined-sampler limit at about the 712th draw)
enum { DP_SETS = 4096 };
static const uint32_t DP_CAP[9] = {[VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC] = 16384, [VK_DESCRIPTOR_TYPE_SAMPLER] = 1024, [VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER] = 65536, [VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE] = 1024,
    [VK_DESCRIPTOR_TYPE_STORAGE_IMAGE] = 2048, [VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER] = 4096, [VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER] = 2048,
    [VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER] = 32768, [VK_DESCRIPTOR_TYPE_STORAGE_BUFFER] = 4096};
static nvn_hmap g_dsl_need = {.klen = sizeof(VkDescriptorSetLayout)}; static pthread_mutex_t g_dsl_mu = PTHREAD_MUTEX_INITIALIZER;
void vk_dsl_register(VkDescriptorSetLayout l, const VkDescriptorSetLayoutBinding *b, uint32_t n) {   // what one set of this layout takes, by type
    uint32_t *need = calloc(9, sizeof *need);
    for (uint32_t i = 0; i < n; i++) if ((uint32_t)b[i].descriptorType < 9) need[b[i].descriptorType] += b[i].descriptorCount;
    pthread_mutex_lock(&g_dsl_mu); uint32_t *old = nvn_hm_put(&g_dsl_need, &l, need); pthread_mutex_unlock(&g_dsl_mu);
    free(old);   // (a non-dispatchable handle may be the same value for two identical layouts: the counts are the same, the older array goes)
}
VkDescriptorSet vk_alloc_set(VkDescriptorSetLayout l) {
    vksub_t *s = cur();
    pthread_mutex_lock(&g_dsl_mu); const uint32_t *need = nvn_hm_get(&g_dsl_need, &l); pthread_mutex_unlock(&g_dsl_mu);
    for (;;) {
        if (s->dp_cur == s->ndp) {
            VkDescriptorPoolSize sz[9]; uint32_t nz = 0;
            for (int t = 0; t < 9; t++) if (DP_CAP[t]) sz[nz++] = (VkDescriptorPoolSize){(VkDescriptorType)t, DP_CAP[t]};
            VkDescriptorPoolCreateInfo pi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, NULL, 0, DP_SETS, nz, sz};
            if (s->ndp == s->capdp) { s->capdp = s->capdp ? 2 * s->capdp : 4; s->dp = realloc(s->dp, s->capdp * sizeof *s->dp); }
            VKCHK(vkCreateDescriptorPool(V.dev, &pi, NULL, &s->dp[s->ndp++]));
        }
        if (s->dp_cur != s->dp_counted) { memset(s->dp_used, 0, sizeof s->dp_used); s->dp_sets = 0; s->dp_counted = s->dp_cur; }
        int fits = s->dp_sets < DP_SETS;
        if (need) for (int t = 0; t < 9 && fits; t++) if (need[t] && s->dp_used[t] + need[t] > DP_CAP[t]) fits = 0;
        if (!fits) { s->dp_cur++; continue; }
        VkDescriptorSetAllocateInfo ai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, s->dp[s->dp_cur], 1, &l};
        VkDescriptorSet set; VkResult r = vkAllocateDescriptorSets(V.dev, &ai, &set);
        if (r == VK_SUCCESS) { s->dp_sets++; if (need) for (int t = 0; t < 9; t++) s->dp_used[t] += need[t]; return set; }
        if (r != VK_ERROR_OUT_OF_POOL_MEMORY && r != VK_ERROR_FRAGMENTED_POOL) die("[vk] vkAllocateDescriptorSets: %d", r);
        s->dp_cur++;
    }
}

// ---------------- submissions: begin, CPU-visible effects, commit ----------------
static void post(post_op o) { vksub_t *s = cur(); if (s->npost == s->cappost) { s->cappost = s->cappost ? 2 * s->cappost : 64; s->post = realloc(s->post, s->cappost * sizeof *s->post); } s->post[s->npost++] = o; }
void mtl_init(void) { vk_init(); }
static int g_shadow_pools;
static void pools_readback_barrier(VkCommandBuffer cb) {
    if (!g_shadow_pools) return;
    // The last part can be dropped after earlier ones were sent; each part must publish its writes for the CPU merge.
    VkMemoryBarrier b = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &b, 0, NULL, 0, NULL);
}
static void begin_segment(int continuing) {
    vk_init();
    pthread_mutex_lock(&g_sub_lock);
    // the next slot of the ring (g_cur is -1 between submissions, so it cannot say where the ring is: every submission took slot 0 and waited in slot_recycle
    // for the one before to finish on the GPU, which kept the replay of a frame from overlapping the GPU work of the last)
    static int next; g_cur = next; next = (next + 1) % NSLOT; vksub_t *s = &g_slot[g_cur];
    slot_recycle(s);
    s->npost = 0; s->up_used = 0; s->ngw = 0;
    { const char *e = getenv("DM_VK_POOL_READBACK_RANGES"); s->readback_ranges = e && atoi(e); }
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    s->main = s->mains[0]; s->nmain_used = 1; s->cb_err = 0; s->up = s->ups[0]; s->nup_used = 1; s->nmain_sent = 0;
    VKCHK(vkBeginCommandBuffer(s->main, &bi)); g_cmd_gen++;
    // copied pools: what the game wrote before submitting goes into the GPU copy before any part of the submission can reach the GPU (DM_VK_CB_DRAWS sends
    // parts early; synced at the commit, those parts read the copy as the last submission left it), and only once no earlier submission still reads it
    pthread_rwlock_rdlock(&g_pool_mu); int shadow = 0; for (int i = 0; i < g_npool; i++) shadow |= g_pool[i].shadow != NULL; pthread_rwlock_unlock(&g_pool_mu);
    g_shadow_pools = shadow;
    if (shadow) {
        int diag = mem_diag_on(); uint64_t t = diag ? mem_diag_ns() : 0;
        mtl_wait(g_fence, ~0ull); if (diag) mem_diag_note(0, t, 0);
        vk_pools_sync(NULL);
    } else if (vk_quirk(VQ_ZC_FLUSH)) {
        vk_pools_sync(NULL);
    }   // (after the completion thread's copy-back of the last submission, not only its GPU work)
    if (g_tsq) { vkCmdResetQueryPool(s->main, g_tsq, 2 * (uint32_t)g_cur, 2); vkCmdWriteTimestamp(s->main, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, g_tsq, 2 * (uint32_t)g_cur); }
    if (g_cq) vkCmdResetQueryPool(s->main, g_cq, (uint32_t)g_cur * CQ, CQ);
    s->ncq = 0;
    g_npass[g_cur] = 0; if (pass_times_on()) vkCmdResetQueryPool(s->main, g_pq, (uint32_t)(g_cur * PASSQ * 2), PASSQ * 2);
    if (continuing) vk_exec_resume(); else vk_exec_reset();
}
void mtl_sub_begin(void) { begin_segment(0); }
void vk_sub_resume(void) { begin_segment(1); }
void mtl_sub_event(volatile uint32_t *val, uint32_t mode, uint32_t v) { post((post_op){1, val, mode, v, 0, 0, -1}); }
void mtl_sub_counter(uint64_t addr, uint32_t type) {
    vksub_t *s = cur(); int q = -1;
    if (g_cq && (type == 0 || type == 0x10) && s->ncq < CQ) { q = g_cur * CQ + s->ncq++; vkCmdWriteTimestamp(vk_cmd(), VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_cq, (uint32_t)q); }
    post((post_op){2, NULL, 0, 0, addr, type, q});
}
// ---- samples-passed (occlusion) counting: the replay records the queries here, the completion thread adds them up (gfx_vk_occlusion.inc) ----
// A committed draw: begins the query its run of draws counts into, if none is open in this pass. Off, or a segment no report reads, this does nothing
void vk_oq_begin_draw(void) { int q = vk_oq_draw(); if (q >= 0) vkCmdBeginQuery(vk_cmd(), g_oqpool, (uint32_t)q, g_oq_precise ? VK_QUERY_CONTROL_PRECISE_BIT : 0); }
// A query lives inside one render pass instance: it ends at the pass end, and at a report or reset that falls inside the pass
void vk_oq_end_pass(void) { int q = vk_oq_close(); if (q >= 0) vkCmdEndQuery(vk_cmd(), g_oqpool, (uint32_t)q); }
void vk_oq_draw_skipped(void) { vk_oq_lost(); }   // a draw the replay left out while counting: what is not known reads as visible
int vk_oq_enabled(void) { return vk_oq_on(); }   // the walker's gate: off, a samples-passed reset stays the no-op it was and no extra post op is made
int vk_oq_stats_line(char *b, size_t n, double frames) { int r = vk_oq_stats(b, n, frames); vk_oq_stats_clear(); return r; }   // the replay statistics' occlusion line, per window (gfx_vk_present.c)
void vk_sub_samples_reset(void) {   // OP_RESET_COUNTER(SAMPLES_PASSED): only its unread queries need an op; the zero rides the next report
    vk_oq_end_pass();
    oq_seg s; vk_oq_reset(&s);
    if (s.nq) post((post_op){4, NULL, 0, 0, 0, NVN_COUNTER_TYPE_SAMPLES_PASSED, -1, s.q0, s.nq, 0});
}
int vk_sub_samples_passed(uint64_t addr) {   // OP_REPORT_COUNTER(SAMPLES_PASSED): 1 counted, 0 the constant (the render condition's kind depends on it)
    vk_oq_end_pass();
    oq_seg s;
    if (vk_oq_report(&s)) { post((post_op){3, NULL, s.fresh, 0, addr, NVN_COUNTER_TYPE_SAMPLES_PASSED, -1, s.q0, s.nq, s.lost}); return 1; }
    post((post_op){2, NULL, 0, 0, addr, NVN_COUNTER_TYPE_SAMPLES_PASSED, -1, 0, 0, 0});   // the constant, as before (off, or no reset before it)
    return 0;
}
static VkMemoryBarrier2 full_barrier(void) {
    return (VkMemoryBarrier2){VK_STRUCTURE_TYPE_MEMORY_BARRIER_2, NULL, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                              VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT};
}
void vk_img_barrier_all(VkCommandBuffer cb) {
    VkMemoryBarrier b = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &b, 0, NULL, 0, NULL);
}
void vk_gpu_wrote(uint64_t a, uint64_t n);
static int pool_range_ok(uint64_t a, uint64_t n, uint64_t *first_ser, uint64_t *last_ser) {
    if (!n || n > UINT64_MAX - a) return 0;
    vkpool_t *p0 = vk_pool_of(a, 1); if (!p0 || !p0->buf || n > p0->end - a) return 0;
    uint64_t fser = p0->serial, lser = p0->serial, done = p0->hi - a;
    while (done < n) {
        vkpool_t *p = vk_pool_of(a + done, 1);
        if (!p || !p->buf || p->base != p0->base) return 0;
        lser = p->serial;
        done += p->hi - (a + done);
    }
    if (first_ser) *first_ser = fser;
    if (last_ser) *last_ser = lser;
    return 1;
}
void mtl_sub_copy(uint64_t src, uint64_t dst, uint64_t n) {
    VkBuffer sb, db; VkDeviceSize so, dof;
    if (!n) return;
    if (vk_buf_at(src, n, &sb, &so) && vk_buf_at(dst, n, &db, &dof)) {
        vk_end_pass_land();
        VkCommandBuffer cb = vk_cmd(); vk_img_barrier_all(cb);
        VkBufferCopy r = {so, dof, n}; vkCmdCopyBuffer(cb, sb, db, 1, &r);
        vk_img_barrier_all(cb); vk_gpu_wrote(dst, n);
        return;
    }
    if (!pool_range_ok(src, n, NULL, NULL) || !pool_range_ok(dst, n, NULL, NULL) || (dst > src && dst < src + n)) {
        VKRED_ONCE(1, "buffer copy outside the memory pools (%#llx → %#llx, %llu bytes)", (unsigned long long)src, (unsigned long long)dst, (unsigned long long)n); return;
    }
    vk_end_pass_land();
    VkCommandBuffer cb = vk_cmd(); vk_img_barrier_all(cb);
    uint64_t done = 0;
    while (done < n) {
        vkpool_t *sp = vk_pool_of(src + done, 1), *dp = vk_pool_of(dst + done, 1);
        if (!sp || !dp || !sp->buf || !dp->buf) break;
        uint64_t sa = sp->hi - (src + done), da = dp->hi - (dst + done);
        uint64_t step = n - done; if (sa < step) step = sa; if (da < step) step = da;
        VkBufferCopy r = {(VkDeviceSize)(src + done - sp->lo + sp->boff), (VkDeviceSize)(dst + done - dp->lo + dp->boff), step};
        vkCmdCopyBuffer(cb, sp->buf, dp->buf, 1, &r);
        done += step;
    }
    vk_img_barrier_all(cb); vk_gpu_wrote(dst, n);
}
void mtl_sub_fill(uint64_t dst, uint64_t n, uint32_t value) {
    VkBuffer db; VkDeviceSize dof;
    if (!n) return;
    if (vk_buf_at(dst, n, &db, &dof)) {
        vk_end_pass_land();
        VkCommandBuffer cb = vk_cmd(); vk_img_barrier_all(cb);
        vkCmdFillBuffer(cb, db, dof, n & ~3ull, value);
        vk_img_barrier_all(cb); vk_gpu_wrote(dst, n);
        return;
    }
    if (!pool_range_ok(dst, n, NULL, NULL)) { VKRED_ONCE(2, "buffer fill outside the memory pools"); return; }
    vk_end_pass_land();
    VkCommandBuffer cb = vk_cmd(); vk_img_barrier_all(cb);
    uint64_t done = 0, rem = n & ~3ull;
    while (done < rem) {
        vkpool_t *dp = vk_pool_of(dst + done, 1); if (!dp || !dp->buf) break;
        uint64_t avail = dp->hi - (dst + done);
        uint64_t step = rem - done < avail ? rem - done : avail;
        if (step >= 4) vkCmdFillBuffer(cb, dp->buf, (VkDeviceSize)(dst + done - dp->lo + dp->boff), step & ~3ull, value);
        done += step;
    }
    vk_img_barrier_all(cb); vk_gpu_wrote(dst, n);
}
// an inline uniform update (UpdateUniformBuffer): the bytes are taken at record time, copied in GPU order from scratch memory
// Inline uniform updates (UpdateUniformBuffer) are deferred instead of ending the render pass (as nvn_mtl.m's ubd_*): a copy cannot run inside a pass, and
// ending it stores every attachment and loads it again in the next pass, which on a tiler is a round trip of the whole tile memory per update (Unity updates
// before nearly every draw: NEO had about 145 passes for 148 draws a frame). NVN applies the update in command order, so a draw after it whose uniform
// binding overlaps it reads a shadow: memory with the deferred updates applied in order (vk_ubd_shadow). The real copies are made in order when a pass
// ends anyway, and at the end of the submission (vk_ubd_land), so later passes, copies, dispatches and the CPU see them as before.
typedef struct { uint64_t lo, hi; VkBuffer sb; VkDeviceSize so; const uint8_t *p; uint8_t *own; } ubd_t;   // p: the bytes for CPU readers (own, or the scratch copy); own: their heap copy, freed with the entry
enum { UBD_MAX = 512 };
static ubd_t g_ubd[UBD_MAX]; static int g_nubd; extern int g_ubd_heap; uint64_t g_ubd_gen = 1, g_ubd_landed, g_ubd_shadows, g_ubd_bytes, g_ns_submit, g_ubd_superseded;
void vk_end_pass_land(void);
void vk_sub_update(uint64_t dst, const void *data, uint64_t n) {
    VkBuffer db, sb; VkDeviceSize dof, so;
    if (!n) return;
    if (!vk_buf_at(dst, n, &db, &dof)) {
        vkpool_t *p0 = n <= UINT64_MAX - dst ? vk_pool_of(dst, 1) : NULL;
        int ok = p0 && p0->buf && n <= p0->end - dst;
        for (uint64_t d = ok ? p0->hi - dst : n; ok && d < n; ) { vkpool_t *p = vk_pool_of(dst + d, 1); if (!p || !p->buf || p->base != p0->base) ok = 0; else d += p->hi - (dst + d); }
        if (!ok) { VKRED_ONCE(3, "uniform update outside the memory pools"); return; }
    }
    // an update of exactly the range of a deferred one supersedes it: the older one goes (Unity rewrites the same few constant buffers before every draw,
    // so the list keeps about one entry per buffer region, which keeps the landing to a few copies and the shadows cheap to build)
    for (int i = g_nubd - 1; i >= 0; i--) if (g_ubd[i].lo == dst && g_ubd[i].hi == dst + n) { free(g_ubd[i].own); memmove(&g_ubd[i], &g_ubd[i + 1], sizeof *g_ubd * (size_t)(g_nubd - i - 1)); g_nubd--; g_ubd_superseded++; break; }
    if (g_nubd == UBD_MAX) vk_end_pass_land();   // too many distinct ranges: they land now
    uint8_t *p = vk_scratch(n, 4, &sb, &so); memcpy(p, data, n);
    // The shadows read the update's bytes again (vk_ubd_read), and the scratch copy is the wrong place to read them from: it is mapped GPU memory, host-visible and
    // coherent but on Adreno not cached (write-combined), where a read costs many times a write. Breath of the Wild rewrites the same 64 bytes of a block about 460
    // times a frame and builds about 280 shadows from them: the memcpy calls that read those bytes back were 17 to 33% of a Galaxy S25 Ultra's replay thread
    // (DM_VK_PROF: 12-27% for the in-flight list, 5-6% for this one), against 3-4% for the 18 MB a frame of bindings copied out of pool memory. An update of up
    // to 4 KB keeps a copy in ordinary memory for them, freed with its entry; a larger one is read from scratch as before (its second copy would cost more than its
    // few reads). Switched within one run, standing in that game's woods (4,850 draws, Turnip 26.2.3): descriptor sets 7.0 -> 4.7 ms a frame, the replay 12.8 ->
    // 11.3 ms, vk_ubd_read 25-39% -> 6% of the samples. DM_VK_UBD_HEAP=0 (live): none, as before
    uint8_t *own = g_ubd_heap && n <= 4096 ? malloc(n) : NULL; if (own) memcpy(own, data, n);
    g_ubd[g_nubd++] = (ubd_t){dst, dst + n, sb, so, own ? own : p, own}; g_ubd_gen++;
}
// the draw bisection (gfx_vk_exec.c draw_allowed): the outcome of this submission
extern int g_bis_on, g_bis_lo, g_bis_hi, g_bis_trace, g_bis_var; void vk_bisect_reset_count(void);
static void vk_bisect_result(int ok) {
    static int done, draws_seen; extern uint32_t g_sub_ops[64]; int nd = (int)(g_sub_ops[25] + g_sub_ops[26]);
    if (done) {   // the found draw: one change per submission, then the draw is no longer traced
        if (g_bis_trace >= 0) {
            static const char *what[] = {"as recorded", "depth bias values 0", "no depth bias", "dummy textures", "vertex offset 0", "zero vertex buffer", "in a new pass", "skipped alone (the rest drawn)", "without their fragment shader", "with zero uniform buffers", "with their quad draws skipped", "with all but their quad draws skipped"};
            VKLOG("bisection: draws from %d on %s: %s", g_bis_trace, what[g_bis_var], ok ? "ACCEPTED" : "refused");
            if (++g_bis_var > 11) { g_bis_trace = -1; g_bis_var = 0; }
        }
        vk_bisect_reset_count(); return; }
    if (!g_bis_on) { if (!ok) { g_bis_on = 1; g_bis_lo = 0; g_bis_hi = nd + 1; draws_seen = nd; VKLOG("bisecting the refused submission's %d draws", nd); } vk_bisect_reset_count(); return; }
    int mid = (g_bis_lo + g_bis_hi) / 2;
    if (ok) g_bis_lo = mid; else g_bis_hi = mid;
    if (g_bis_hi - g_bis_lo <= 1) { done = 1; g_bis_on = 0; g_bis_trace = g_bis_lo; VKLOG("bisection: draw %d of %d is the first the driver refuses (traced in the next submission)", g_bis_lo, draws_seen); }
    vk_bisect_reset_count();
}
void vk_ubd_land_drop(void) { for (int i = 0; i < g_nubd; i++) free(g_ubd[i].own); g_nubd = 0; g_ubd_gen++; }
// Landed updates still in flight: their copies are queued but the GPU may not have run them, so memory may not hold them yet; a shadow built on the
// CPU (vk_ubd_read) applies them over memory until their submission completes. Without this a shadow mixed the newest update with the frame before's
// memory (shadows detached from moving characters, far pedestrians flickering).
typedef struct { uint64_t lo, hi, fence; const uint8_t *data; uint8_t *own; } ubd_infl_t;   // data: the update's bytes: its heap copy (own, freed when the entry goes), or its submission's scratch memory, which is not reused before that submission completes
static ubd_infl_t *g_infl; static int g_ninfl, g_capinfl;
static void infl_prune(void) {
    uint64_t done = vk_fence_done(); int o = 0;
    for (int i = 0; i < g_ninfl; i++) if (g_infl[i].fence > done) g_infl[o++] = g_infl[i]; else free(g_infl[i].own);
    g_ninfl = o;
}
static void sub_gpu_wrote(uint64_t a, uint64_t n);
extern int g_x_inflkeep;
void vk_ubd_land(VkCommandBuffer cb) {   // outside a render pass
    if (!g_nubd) return;
    infl_prune();
    for (int i = 0; i < g_nubd; i++) {
        if (g_ninfl == g_capinfl) { g_capinfl = g_capinfl ? 2 * g_capinfl : 256; g_infl = realloc(g_infl, sizeof *g_infl * (size_t)g_capinfl); }
        // (the bytes used to be copied into the heap here: a malloc, memcpy and free of up to 64 KB per update, for bytes the scratch memory keeps anyway)
        // An in-flight update of exactly this range goes: this one is applied after it and covers all of it, and completes no earlier, so no reader sees the older
        // one again (at most one such entry, as every landing does this). Breath of the Wild lands the same ranges of one 64 KB block at each pass's end, about 55
        // updates a frame, and they stayed listed until their submissions completed: vk_ubd_read copied every one of them over each shadow it built, 27% of a
        // Galaxy S25 Ultra's replay thread in that loop's memcpy calls and 12% with this (DM_VK_PROF; before vk_sub_update's heap copies, which took most of the
        // rest: switched within one run the replay was 12.9 ms with this and 13.1 without). DM_VK_UBD_KEEP=1 (live): all kept, as before
        for (int k = g_x_inflkeep ? -1 : g_ninfl - 1; k >= 0; k--) if (g_infl[k].lo == g_ubd[i].lo && g_infl[k].hi == g_ubd[i].hi) { free(g_infl[k].own); memmove(&g_infl[k], &g_infl[k + 1], sizeof *g_infl * (size_t)(g_ninfl - k - 1)); g_ninfl--; break; }
        g_infl[g_ninfl++] = (ubd_infl_t){g_ubd[i].lo, g_ubd[i].hi, g_fence + 1, g_ubd[i].p, g_ubd[i].own};   // the fence of the submission being recorded; the heap copy goes with it
    }
    vk_img_barrier_all(cb);
    for (int i = 0; i < g_nubd; i++) {
        uint64_t dst = g_ubd[i].lo, n = g_ubd[i].hi - dst; VkBuffer db; VkDeviceSize dof;
        if (nvn_sparse_address_pool(dst, n) && !nvn_sparse_address_translate(dst, n, &dst)) { vk_readback_unknown(); continue; }
        if (vk_buf_at(dst, n, &db, &dof)) {
            VkBufferCopy r = {g_ubd[i].so, dof, n}; vkCmdCopyBuffer(cb, g_ubd[i].sb, db, 1, &r); sub_gpu_wrote(dst, n); vk_cross_invalidate(dst, n);
        } else {
            uint64_t done = 0; vkpool_t *p0 = vk_pool_of(dst, 1);
            if (p0 && p0->buf && n <= p0->end - dst) {
                while (done < n) {
                    vkpool_t *p = vk_pool_of(dst + done, 1); if (!p || !p->buf || p->base != p0->base) break;
                    uint64_t avail = p->hi - (dst + done), step = n - done < avail ? n - done : avail;
                    VkBufferCopy r = {g_ubd[i].so + done, (VkDeviceSize)(dst + done - p->lo + p->boff), step};
                    vkCmdCopyBuffer(cb, g_ubd[i].sb, p->buf, 1, &r);
                    done += step;
                }
                if (done) { sub_gpu_wrote(dst, done); vk_cross_invalidate(dst, done); }
            }
        }
    }
    vk_img_barrier_all(cb);
    g_ubd_landed += (uint64_t)g_nubd; g_nubd = 0; g_ubd_gen++;
}
int vk_ubd_overlaps(uint64_t a, uint64_t n) { for (int i = 0; i < g_nubd; i++) if (g_ubd[i].lo < a + n && a < g_ubd[i].hi) return 1; return 0; }
// Pools over ZC_CHUNK are split into separate VkBuffers (chunks). Ranges that span a chunk boundary cannot be bound directly from one chunk:
// Adreno / Turnip vertex fetch returns zeros past the first chunk's VkBuffer end (e.g. a mega-buffer's normal stream reading (0,0,0) -> normalize(0) = NaN).
// A small LRU cache of device-local bridge buffers stitches the chunks via GPU vkCmdCopyBuffer, staying coherent with CPU writes (nvn_dirty write-protect
// for static meshes; per-submission GPU refresh after repeated writes for streaming rings), GPU writes (vk_cross_invalidate), deferred inline updates
// (vk_ubd_land), and pool finalization (cross_drop_pool).
enum { CROSS_CAP = 16 };
// Caps: one bridge up to 128 MiB, all of them up to 256 MiB. MH Rise binds a 111 MB read-only storage buffer across a 256 MB chunk of its sparse heap's window
// when a field loads (Shrine Ruins): with a 64 MiB cap it was bound cut at the chunk's end and the GPU was lost (vkQueueSubmit -4)
#define CROSS_MAX_ENTRY (128ull << 20)
#define CROSS_MAX_TOTAL (256ull << 20)
typedef struct {
    uint64_t addr, len, pool_base, pool_end, first_serial, last_serial;
    uint32_t pool_gen;
    const void *dirty_span; uint64_t dirty_stamp;
    int dirty_prot, dynamic, dirty_hits, gpu_dirty;
    uint64_t sync_fence, last_use;
    VkBuffer buf; VkDeviceMemory mem; VkDeviceSize cap;
} cross_ent_t;
static cross_ent_t g_cross[CROSS_CAP];
static uint64_t g_cross_bytes, g_cross_seq, g_cross_copies, g_cross_hits;
static int g_cross_live;
static pthread_mutex_t g_cross_mu = PTHREAD_MUTEX_INITIALIZER;
static int cross_copy_chunks(VkCommandBuffer cb, uint64_t addr, uint64_t len, VkBuffer dst, VkDeviceSize dst_off) {
    uint64_t done = 0;
    while (done < len) {
        vkpool_t *p = vk_pool_of(addr + done, 1);
        if (!p || !p->buf) return 0;
        uint64_t avail = p->hi - (addr + done);
        uint64_t step = len - done < avail ? len - done : avail;
        VkBufferCopy r = {(VkDeviceSize)(addr + done - p->lo + p->boff), dst_off + done, step};
        vkCmdCopyBuffer(cb, p->buf, dst, 1, &r);
        done += step;
    }
    return 1;
}
static void cross_recount(void) {
    int n = 0; for (int i = 0; i < CROSS_CAP; i++) if (g_cross[i].buf) n++;
    __atomic_store_n(&g_cross_live, n, __ATOMIC_RELEASE);
}
static void cross_drop_pool(uint64_t base) {
    if (!__atomic_load_n(&g_cross_live, __ATOMIC_ACQUIRE)) return;
    VkBuffer fb[CROSS_CAP]; VkDeviceMemory fm[CROSS_CAP]; int nf = 0;
    pthread_mutex_lock(&g_cross_mu);
    for (int i = 0; i < CROSS_CAP; i++) if (g_cross[i].buf && g_cross[i].pool_base == base) {
        fb[nf] = g_cross[i].buf; fm[nf] = g_cross[i].mem; nf++;
        g_cross_bytes -= (uint64_t)g_cross[i].cap;
        memset(&g_cross[i], 0, sizeof g_cross[i]);
    }
    cross_recount();
    pthread_mutex_unlock(&g_cross_mu);
    for (int i = 0; i < nf; i++) vk_defer_free_buffer(fb[i], fm[i]);
}
void vk_cross_invalidate(uint64_t a, uint64_t n) {
    if (!n || a > UINT64_MAX - n || !__atomic_load_n(&g_cross_live, __ATOMIC_ACQUIRE)) return;
    pthread_mutex_lock(&g_cross_mu);
    for (int i = 0; i < CROSS_CAP; i++) {
        cross_ent_t *e = &g_cross[i];
        if (e->buf && e->addr < a + n && a < e->addr + e->len) e->gpu_dirty = 1;
    }
    pthread_mutex_unlock(&g_cross_mu);
}
static int cross_alloc_buf(VkDeviceSize cap, VkBuffer *ob, VkDeviceMemory *om) {
    VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, cap, POOL_USAGE, VK_SHARING_MODE_EXCLUSIVE};
    VkBuffer b = VK_NULL_HANDLE; if (vkCreateBuffer(V.dev, &bi, NULL, &b)) return 0;
    VkMemoryRequirements req; vkGetBufferMemoryRequirements(V.dev, b, &req);
    uint32_t mt = vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, 0);
    VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req.size, mt};
    VkDeviceMemory m = VK_NULL_HANDLE;
    if (vkAllocateMemory(V.dev, &ai, NULL, &m) || vkBindBufferMemory(V.dev, b, m, 0)) {
        if (m) vkFreeMemory(V.dev, m, NULL);
        vkDestroyBuffer(V.dev, b, NULL);
        return 0;
    }
    *ob = b; *om = m; return 1;
}
int vk_cross_buf(uint64_t addr, uint64_t len, VkBuffer *buf, VkDeviceSize *off) {
    if (!addr || !len || len > UINT64_MAX - addr) return 0;
    vkpool_t *p = vk_pool_of(addr, 1);
    if (!p || !p->buf || p->hi >= p->end || len <= p->hi - addr) return 0;
    if (len > p->end - addr) len = p->end - addr;
    if (len <= p->hi - addr) return 0;
    // Align the cached entry's base down to 16 bytes (still >= p->lo, same host page) so sub-range offsets preserve 2/4/8/16-byte alignment.
    uint64_t a0 = (addr & ~15ull) >= p->lo ? (addr & ~15ull) : addr;
    uint64_t len0 = len + (addr - a0);
    if (len0 > p->end - a0) len0 = p->end - a0;
    if (len0 > CROSS_MAX_ENTRY) {
        VKRED_ONCE(178, "cross-chunk buffer %#llx +%#llx exceeds the %llu MiB bridge cap: not bridged",
                   (unsigned long long)addr, (unsigned long long)len, (unsigned long long)(CROSS_MAX_ENTRY >> 20));
        return 0;
    }
    uint64_t fser = 0, lser = 0;
    if (!pool_range_ok(a0, len0, &fser, &lser)) return 0;
    uint32_t pgen = vk_pool_gen();
    uint64_t sub_f = g_fence + 1;
    VkBuffer fb[CROSS_CAP]; VkDeviceMemory fm[CROSS_CAP]; int nf = 0;
    uint64_t rel_a[CROSS_CAP], rel_n[CROSS_CAP]; int nrel = 0;
    int idx = -1, need_full = 0; uint64_t old_len = 0, tail_len = 0;
    uint64_t pbase = p->base, pend = p->end, phi = p->hi;
    pthread_mutex_lock(&g_cross_mu);
    // 1. Existing covering entry (exact or sub-range)
    for (int i = 0; i < CROSS_CAP; i++) {
        cross_ent_t *e = &g_cross[i];
        if (e->buf && e->pool_base == pbase && e->addr <= addr && addr + len <= e->addr + e->len) { idx = i; break; }
    }
    // 2. Existing same-base entry that can be extended/grown in place
    if (idx < 0) {
        for (int i = 0; i < CROSS_CAP; i++) {
            cross_ent_t *e = &g_cross[i];
            if (e->buf && e->pool_base == pbase && e->addr == a0) { idx = i; break; }
        }
    }
    if (idx >= 0) {
        cross_ent_t *e = &g_cross[idx];
        uint64_t need_len = a0 == e->addr && len0 > e->len ? len0 : e->len;
        // Verify chunk serials if the pool table changed since this entry was built
        if (e->pool_gen != pgen) {
            uint64_t ef = 0, el = 0;
            int same = pool_range_ok(e->addr, need_len, &ef, &el) && ef == e->first_serial && el == e->last_serial;
            e->pool_gen = pgen;
            if (!same) { e->first_serial = ef; e->last_serial = el; need_full = 1; }
        }
        if (need_len > (uint64_t)e->cap) {
            // Reallocate with headroom so minor size increments reuse one buffer
            VkDeviceSize ncap = (VkDeviceSize)((need_len + (need_len >> 3) + 0xffffull) & ~0xffffull);
            if (ncap > CROSS_MAX_ENTRY) ncap = CROSS_MAX_ENTRY;
            if (ncap < need_len) ncap = need_len;
            if (e->dirty_prot && e->len) { rel_a[nrel] = e->addr; rel_n[nrel] = e->len; nrel++; e->dirty_prot = 0; }
            fb[nf] = e->buf; fm[nf] = e->mem; nf++;
            g_cross_bytes -= (uint64_t)e->cap;
            e->buf = VK_NULL_HANDLE; e->mem = VK_NULL_HANDLE; e->cap = 0;
            // Evict LRU siblings if total cap would be exceeded
            while (g_cross_bytes + (uint64_t)ncap > CROSS_MAX_TOTAL) {
                int vic = -1;
                for (int j = 0; j < CROSS_CAP; j++) if (j != idx && g_cross[j].buf && (vic < 0 || g_cross[j].last_use < g_cross[vic].last_use)) vic = j;
                if (vic < 0) break;
                if (g_cross[vic].dirty_prot && g_cross[vic].len) { rel_a[nrel] = g_cross[vic].addr; rel_n[nrel] = g_cross[vic].len; nrel++; }
                fb[nf] = g_cross[vic].buf; fm[nf] = g_cross[vic].mem; nf++;
                g_cross_bytes -= (uint64_t)g_cross[vic].cap;
                memset(&g_cross[vic], 0, sizeof g_cross[vic]);
            }
            VkBuffer nb; VkDeviceMemory nm;
            if (!cross_alloc_buf(ncap, &nb, &nm)) { memset(e, 0, sizeof *e); cross_recount(); pthread_mutex_unlock(&g_cross_mu); goto fail_cleanup; }
            e->buf = nb; e->mem = nm; e->cap = ncap; g_cross_bytes += (uint64_t)ncap;
            e->len = need_len; e->first_serial = fser; e->last_serial = lser; e->pool_gen = pgen;
            need_full = 1;
        } else {
            if (e->gpu_dirty || vk_ubd_overlaps(e->addr, need_len)) need_full = 1;
            else if (e->dynamic || !e->dirty_span) { if (e->sync_fence != sub_f) need_full = 1; }
            else if (nvn_dirty_since_span(e->dirty_span, (const void *)(uintptr_t)e->addr, e->len, e->dirty_stamp)) {
                need_full = 1;
                if (++e->dirty_hits >= 3) {
                    e->dynamic = 1;
                    if (e->dirty_prot) { rel_a[nrel] = e->addr; rel_n[nrel] = e->len; nrel++; e->dirty_prot = 0; }
                }
            }
            if (!need_full && need_len > e->len) { old_len = e->len; tail_len = need_len - e->len; }
            e->len = need_len;
            if (tail_len || need_full) { e->first_serial = fser; e->last_serial = lser; }
        }
    } else {
        VkDeviceSize ncap = (VkDeviceSize)((len0 + (len0 >> 3) + 0xffffull) & ~0xffffull);
        if (ncap > CROSS_MAX_ENTRY) ncap = CROSS_MAX_ENTRY;
        if (ncap < len0) ncap = len0;
        for (int i = 0; i < CROSS_CAP; i++) if (!g_cross[i].buf) { idx = i; break; }
        if (idx < 0) {
            for (int i = 0; i < CROSS_CAP; i++) if (idx < 0 || g_cross[i].last_use < g_cross[idx].last_use) idx = i;
            if (g_cross[idx].dirty_prot && g_cross[idx].len) { rel_a[nrel] = g_cross[idx].addr; rel_n[nrel] = g_cross[idx].len; nrel++; }
            fb[nf] = g_cross[idx].buf; fm[nf] = g_cross[idx].mem; nf++;
            g_cross_bytes -= (uint64_t)g_cross[idx].cap;
            memset(&g_cross[idx], 0, sizeof g_cross[idx]);
        }
        while (g_cross_bytes + (uint64_t)ncap > CROSS_MAX_TOTAL) {
            int vic = -1;
            for (int j = 0; j < CROSS_CAP; j++) if (j != idx && g_cross[j].buf && (vic < 0 || g_cross[j].last_use < g_cross[vic].last_use)) vic = j;
            if (vic < 0) break;
            if (g_cross[vic].dirty_prot && g_cross[vic].len) { rel_a[nrel] = g_cross[vic].addr; rel_n[nrel] = g_cross[vic].len; nrel++; }
            fb[nf] = g_cross[vic].buf; fm[nf] = g_cross[vic].mem; nf++;
            g_cross_bytes -= (uint64_t)g_cross[vic].cap;
            memset(&g_cross[vic], 0, sizeof g_cross[vic]);
        }
        VkBuffer nb; VkDeviceMemory nm;
        if (!cross_alloc_buf(ncap, &nb, &nm)) { cross_recount(); pthread_mutex_unlock(&g_cross_mu); goto fail_cleanup; }
        g_cross[idx] = (cross_ent_t){.addr = a0, .len = len0, .pool_base = pbase, .pool_end = pend, .first_serial = fser, .last_serial = lser,
            .pool_gen = pgen, .buf = nb, .mem = nm, .cap = ncap};
        g_cross_bytes += (uint64_t)ncap;
        need_full = 1;
        cross_recount();
        static int nlog; if (nlog++ < 8)
            VKLOG("cross-chunk buffer bridge #%d: %#llx +%#llx across chunk end %#llx (%.1f MiB buffer, %.1f MiB cached)",
                  nlog, (unsigned long long)a0, (unsigned long long)len0, (unsigned long long)phi,
                  (double)ncap / 1048576.0, (double)g_cross_bytes / 1048576.0);
    }
    cross_ent_t snap = g_cross[idx];
    g_cross[idx].last_use = ++g_cross_seq;
    pthread_mutex_unlock(&g_cross_mu);
    for (int i = 0; i < nrel; i++) nvn_dirty_release((const void *)(uintptr_t)rel_a[i], rel_n[i]);
    for (int i = 0; i < nf; i++) vk_defer_free_buffer(fb[i], fm[i]);
    if (need_full || tail_len) {
        vk_end_pass_land();
        VkCommandBuffer cb = vk_cmd();
        vk_img_barrier_all(cb);
        // Take the stamp before protecting and copy after, so any concurrent CPU write during or after protect bumps gen > stamp and triggers a refresh next bind.
        const void *sp = snap.dirty_span; uint64_t ts = snap.dirty_stamp; int prot = snap.dirty_prot;
        if (need_full && !snap.dynamic) {
            sp = nvn_dirty_span((const void *)(uintptr_t)snap.addr, snap.len);
            if (sp) { uint64_t now = nvn_dirty_now(); nvn_dirty_protect((const void *)(uintptr_t)snap.addr, snap.len); ts = now; prot = 1; }
        } else if (tail_len && !snap.dynamic && sp) {
            uint64_t nts = nvn_dirty_now();
            nvn_dirty_protect((const void *)(uintptr_t)(snap.addr + old_len), tail_len);
            if (!nvn_dirty_since_span(sp, (const void *)(uintptr_t)snap.addr, old_len, ts)) ts = nts;
            prot = 1;
        }
        uint64_t cp_addr = need_full ? snap.addr : snap.addr + old_len;
        uint64_t cp_len = need_full ? snap.len : tail_len;
        VkDeviceSize cp_off = need_full ? 0 : (VkDeviceSize)old_len;
        int ok = cross_copy_chunks(cb, cp_addr, cp_len, snap.buf, cp_off);
        vk_img_barrier_all(cb);
        pthread_mutex_lock(&g_cross_mu);
        if (g_cross[idx].buf == snap.buf) {
            if (ok) {
                g_cross[idx].dirty_span = sp; g_cross[idx].dirty_stamp = ts; g_cross[idx].dirty_prot = prot;
                g_cross[idx].gpu_dirty = 0; g_cross[idx].sync_fence = sub_f;
                g_cross_copies++;
            } else {
                g_cross[idx].gpu_dirty = 1;
            }
        }
        pthread_mutex_unlock(&g_cross_mu);
        if (!ok) return 0;
    } else {
        g_cross_hits++;
    }
    *buf = snap.buf; *off = (VkDeviceSize)(addr - snap.addr);
    return 1;
fail_cleanup:
    for (int i = 0; i < nrel; i++) nvn_dirty_release((const void *)(uintptr_t)rel_a[i], rel_n[i]);
    for (int i = 0; i < nf; i++) vk_defer_free_buffer(fb[i], fm[i]);
    return 0;
}
// GPU writes to pool memory (buffer copies and fills, texture → buffer copies, storage buffers of dispatches) whose submission may not have completed:
// until it has, a CPU read of that memory (vk_ubd_read: a shadow, a handle in a uniform buffer) may see the bytes from before them or after them
typedef struct { uint64_t lo, hi, fence; } gpuw_t;
static gpuw_t *g_gw; static size_t g_ngw, g_cgw; uint64_t g_ubd_racy;
int g_vk_cpu_ready = 1;   // refreshed by replay at each submission (DM_VK_CPU_READY)
static void (*g_tp_hook)(uint64_t a, uint64_t n, uint64_t fence, const void *pc);   // DM_VK_X_TBUF_PROBE (below vk_ubd_read): set once it watches a table
static void (*g_tw_hook)(uint64_t a, uint64_t n, uint64_t fence, const void *pc);   // vk_tbuf_land (below vk_ubd_read): set once a buffer texture is read from a copy (#707)
static void sub_gpu_wrote(uint64_t a, uint64_t n) {   // into the open submission's list (pools_copy_back)
    if (g_cur < 0 || !n) return;
    vksub_t *s = &g_slot[g_cur]; uint64_t lo = a, hi = a + n, bd = ~0ull; int best = -1;
    for (int k = 0; k < s->ngw; k++) { uint64_t d = lo > s->gw[k].hi ? lo - s->gw[k].hi : s->gw[k].lo > hi ? s->gw[k].lo - hi : 0; if (d < bd) { bd = d; best = k; } }
    if (best >= 0 && (bd <= 65536 || s->ngw == GW_SUB)) { if (lo < s->gw[best].lo) s->gw[best].lo = lo; if (hi > s->gw[best].hi) s->gw[best].hi = hi; }
    else { s->gw[s->ngw].lo = lo; s->gw[s->ngw].hi = hi; s->ngw++; }
}
static int gpu_physical_range(uint64_t *a, uint64_t n) {
    if (!nvn_sparse_address_pool(*a, n)) return 1;
    uint64_t physical;
    if (!nvn_sparse_address_translate(*a, n, &physical)) return 0;
    *a = physical; return 1;
}
void vk_gpu_wrote(uint64_t a, uint64_t n) {
    if (!n || a > UINT64_MAX - n) return;
    if (!gpu_physical_range(&a, n)) { vk_readback_unknown(); return; }   // a fragmented sparse write cannot be narrowed to one physical interval
    uint64_t f = g_fence + 1;
    if (g_tp_hook) g_tp_hook(a, n, f, __builtin_return_address(0));
    if (g_tw_hook) g_tw_hook(a, n, f, NULL);
    for (size_t i = g_ngw; i-- > 0 && g_gw[i].fence == f;) if (g_gw[i].lo <= a && a + n <= g_gw[i].hi) return;
    if (g_ngw == g_cgw) {
        uint64_t done = vk_fence_done(); size_t o = 0;
        for (size_t i = 0; i < g_ngw; i++) if (g_gw[i].fence > done) g_gw[o++] = g_gw[i];
        g_ngw = o;
    }
    // nxnative gw_add: never evict live writes. The old bounded diagnostic
    // history was allowed to forget a dependency; a readiness check cannot.
    if (g_ngw == g_cgw) {
        if (g_cgw > SIZE_MAX / 2 / sizeof *g_gw) die("[vk] GPU write tracking size overflow");
        size_t capacity = g_cgw ? g_cgw * 2 : 512;
        gpuw_t *next = realloc(g_gw, capacity * sizeof *next);
        if (!next) die("[vk] cannot track live GPU buffer writes");
        g_gw = next; g_cgw = capacity;
    }
    g_gw[g_ngw++] = (gpuw_t){a, a + n, f};
    sub_gpu_wrote(a, n);
    vk_cross_invalidate(a, n);
}
int vk_gpu_pending(uint64_t a, uint64_t n) {
    if (!n || a > UINT64_MAX - n || !g_ngw) return 0;
    int mapped = gpu_physical_range(&a, n);
    uint64_t done = vk_fence_done();
    if (!mapped) {   // a fragmented sparse read can overlap any mapped physical run
        for (size_t i = g_ngw; i-- > 0 && g_gw[i].fence > done;) return 1;
        return 0;
    }
    for (size_t i = g_ngw; i-- > 0 && g_gw[i].fence > done;) if (g_gw[i].lo < a + n && a < g_gw[i].hi) return 1;
    return 0;
}
// Port of nxnative 26c898e4e / 1f01e28c cpu_access_ready and gw_wait_prior.
// Called only by replay, before this command allocates descriptors or scratch.
// Target inline updates are already visible through vk_ubd_read. Any updates
// still deferred are later than all tracked GPU writes (GPU producers land
// them first), so they are the donor's later cpu_known ranges. Fills and
// already-landed updates conservatively retain the GPU wait on this backend.
void vk_cpu_ready(uint64_t a, uint64_t n) {
    if (!g_vk_cpu_ready || !n || a > UINT64_MAX - n) return;
    uint64_t guest_a = a;
    int mapped = gpu_physical_range(&a, n);
    uint64_t done = vk_fence_done();
    if (!mapped) {   // a fragmented sparse read cannot be narrowed to one physical interval; wait conservatively
        for (size_t i = g_ngw; i-- > 0 && g_gw[i].fence > done;) {
            const gpuw_t *w = &g_gw[i];
            if (w->fence <= g_fence) mtl_wait(w->fence, UINT64_MAX);
            else { mtl_wait(mtl_sub_commit(), UINT64_MAX); vk_sub_resume(); }
            return;
        }
        return;
    }
    // Appends and compaction preserve fence order. Only the live suffix matters;
    // waiting for its newest uncovered overlap also completes every older one.
    for (size_t i = g_ngw; i-- > 0 && g_gw[i].fence > done;) {
        const gpuw_t *w = &g_gw[i];
        if (w->lo >= a + n || a >= w->hi) continue;
        uint64_t at = a > w->lo ? a : w->lo;
        uint64_t end = a + n < w->hi ? a + n : w->hi;
        uint64_t guest_at = guest_a + (at - a), guest_end = guest_at + (end - at);
        while (guest_at < guest_end) {
            uint64_t covered = guest_at;
            for (int j = 0; j < g_nubd; j++) {
                const ubd_t *k = &g_ubd[j];
                if (guest_at >= k->lo && guest_at < k->hi && k->hi > covered) covered = k->hi;
            }
            if (covered == guest_at) break;
            guest_at = covered < guest_end ? covered : guest_end;
        }
        if (guest_at == guest_end) continue;   // deferred bytes cover prior and open producers alike
        if (w->fence <= g_fence) mtl_wait(w->fence, UINT64_MAX);
        else { mtl_wait(mtl_sub_commit(), UINT64_MAX); vk_sub_resume(); }
        return;
    }
}
// what a GPU read of [a, a + n) sees at this point of the command stream, into dst (memory, then the deferred updates in order)
void vk_ubd_read(uint64_t a, uint64_t n, uint8_t *dst) {
    if (vk_gpu_pending(a, n)) { static int k; g_ubd_racy++; if (k < 20) { k++; int cov = 0; for (int i = 0; i < g_nubd; i++) if (g_ubd[i].lo <= a && a + n <= g_ubd[i].hi) cov = 1;
        VKLOG("[RED] a CPU read of %#llx +%llu (%s) overlaps a GPU write not known to be complete", (unsigned long long)a, (unsigned long long)n, cov ? "covered by a deferred update" : "partly from memory"); } }
    if (nvn_sparse_address_pool(a, n)) nvn_sparse_address_copy(a, dst, n);
    else memcpy(dst, (const void *)(uintptr_t)a, n);
    if (g_ninfl) { uint64_t done = vk_fence_done();
        for (int i = 0; i < g_ninfl; i++) { if (g_infl[i].fence <= done) continue; uint64_t lo = g_infl[i].lo > a ? g_infl[i].lo : a, hi = g_infl[i].hi < a + n ? g_infl[i].hi : a + n;
            if (lo < hi) memcpy(dst + (lo - a), g_infl[i].data + (lo - g_infl[i].lo), hi - lo); } }
    for (int i = 0; i < g_nubd; i++) { uint64_t lo = g_ubd[i].lo > a ? g_ubd[i].lo : a, hi = g_ubd[i].hi < a + n ? g_ubd[i].hi : a + n;
        if (lo < hi) memcpy(dst + (lo - a), g_ubd[i].p + (lo - g_ubd[i].lo), hi - lo); }
}
static uint64_t gw_pending_fence(uint64_t a, uint64_t n) {   // the newest fence of a GPU write not complete over [a, a + n), 0: none
    uint64_t done = vk_fence_done(), f = 0;
    for (size_t i = g_ngw; i-- > 0 && g_gw[i].fence > done;) if (g_gw[i].lo < a + n && a < g_gw[i].hi && g_gw[i].fence > f) f = g_gw[i].fence;
    return f;
}
// Buffer textures read from a copy that the GPU writes (#707). A buffer texture at an offset the driver's texel buffer views do not allow (Adreno 830 and 840: a multiple
// of 64 bytes, no single-texel offsets) is read from a copy in scratch memory (gfx_vk_tex.c vk_tbuf_view). The bind is inside the draw's render pass, where no copy can be
// recorded, so that copy was made on the CPU when the bind was recorded. Fire Emblem: Three Houses' compute shaders write its face and eye tables (format 0xb, 4 MB; 0x2e)
// in the same submission, before the draws that read them, and the CPU copy had the bytes from before those dispatches (DM_VK_X_TBUF_PROBE on the Y700: each copy of the
// 4 MB tables raced a dispatch of its own submission; 257 of 6,104 checked were stale). Some tables are written several times a frame, so a draw could read another
// character's data. Black squares on the faces and noise in the eyes on the Adreno 840.
// Now each table read from a copy is listed (TBW_MAX, the oldest dropped). A GPU write over a listed table (vk_gpu_wrote) marks it. Before the next render pass begins
// (gfx_vk_exec_passes.inc pass_commit), or the next dispatch or copy (vk_end_pass_land), the GPU copies each marked table into scratch memory (vk_tbuf_land), in command
// order after the write, and the binds of this submission take a view over that copy. A table written in an earlier submission that is not known to be complete is copied
// in the part's upload buffer, which runs after the earlier submissions and before this part. The CPU copy stays for a table with no GPU write pending (memory is current,
// and it sees CPU writes), for one that deferred updates overlap (vk_ubd_read applies them), and for one written in this submission with no copy recorded since (the
// first bind, or a write while the pass is open).
// DM_VK_X_TBUF_GPUCOPY=0 (start-up, debug): always the CPU copy, as before
enum { TBW_MAX = 256 };
typedef struct { uint64_t a, n, serial, fence, used; uint32_t fmt; VkFormat vf; VkDeviceSize al; int dirty; VkBuffer cb; VkDeviceSize co; VkBufferView view; } tbw_t;   // fence: the submission of the copy (cb, co)
static tbw_t g_tbw[TBW_MAX]; static int g_ntbw, g_tbw_dirty; static uint64_t g_tbw_tick; static pthread_mutex_t g_tbw_mu = PTHREAD_MUTEX_INITIALIZER;
uint64_t g_tbw_copies, g_tbw_bytes, g_tbw_cpu_racy;   // GPU copies made, their bytes; CPU copies made with a GPU write of this submission pending (no copy could be recorded)
static int tbw_on(void) {
    static int v = -1;
    if (v < 0) { const char *e = getenv("DM_VK_X_TBUF_GPUCOPY"); v = !(e && *e && atoi(e) == 0); if (!v) VKLOG("buffer textures read from a copy: always a CPU copy (DM_VK_X_TBUF_GPUCOPY=0)"); }
    return v;
}
static void tbw_wrote(uint64_t a, uint64_t n, uint64_t fence, const void *pc) {   // vk_gpu_wrote (g_tw_hook)
    (void)fence; (void)pc;
    pthread_mutex_lock(&g_tbw_mu);
    for (int i = 0; i < g_ntbw; i++) { tbw_t *t = &g_tbw[i]; if (!t->dirty && t->a < a + n && a < t->a + t->n) { t->dirty = 1; g_tbw_dirty++; } }
    pthread_mutex_unlock(&g_tbw_mu);
}
static int tbw_copy(VkCommandBuffer cb, tbw_t *t, int *barrier) {   // g_tbw_mu held: a GPU copy of the table into scratch, recorded in cb
    t->fence = 0; t->view = VK_NULL_HANDLE;
    VkBuffer src; VkDeviceSize so; if (!vk_buf_at(t->a, t->n, &src, &so)) return 0;
    if (!*barrier) { vk_img_barrier_all(cb); *barrier = 1; }   // after the writes before it (a dispatch's storage buffers, copies)
    VkBuffer db; VkDeviceSize dof; vk_scratch(t->n, t->al, &db, &dof);
    VkBufferCopy r = {so, dof, t->n}; vkCmdCopyBuffer(cb, src, db, 1, &r);
    t->cb = db; t->co = dof; t->fence = g_fence + 1; g_tbw_copies++; g_tbw_bytes += t->n;
    return 1;
}
// before a render pass begins, a dispatch or a copy (outside a render pass): the listed tables a GPU write marked are copied in cb
void vk_tbuf_land(VkCommandBuffer cb) {
    if (!g_tbw_dirty || !vk_sub_open()) return;
    pthread_mutex_lock(&g_tbw_mu);
    int barrier = 0;
    for (int i = 0; i < g_ntbw; i++) { tbw_t *t = &g_tbw[i]; if (t->dirty) { t->dirty = 0; tbw_copy(cb, t, &barrier); } }
    g_tbw_dirty = 0;
    if (barrier) vk_img_barrier_all(cb);   // the copies before the draws' and dispatches' reads
    pthread_mutex_unlock(&g_tbw_mu);
}
// vk_tbuf_view, for a buffer texture [a, a + n) read from a copy (al: the copy's alignment): a view over a GPU copy that has what this bind reads, or VK_NULL_HANDLE
// for the CPU copy
VkBufferView vk_tbuf_gpu_view(uint64_t a, uint64_t n, uint32_t fmt, VkFormat vf, uint64_t serial, VkDeviceSize al) {
    if (!tbw_on() || !vk_sub_open() || !n || nvn_sparse_address_pool(a, n)) return VK_NULL_HANDLE;
    pthread_mutex_lock(&g_tbw_mu);
    tbw_t *t = NULL; uint64_t open = g_fence + 1;
    for (int i = 0; i < g_ntbw && !t; i++) if (g_tbw[i].a == a && g_tbw[i].n == n && g_tbw[i].fmt == fmt && g_tbw[i].serial == serial) t = &g_tbw[i];
    if (!t) {
        if (g_ntbw < TBW_MAX) t = &g_tbw[g_ntbw++];
        else { t = &g_tbw[0]; for (int i = 1; i < TBW_MAX; i++) if (g_tbw[i].used < t->used) t = &g_tbw[i]; if (t->dirty) g_tbw_dirty--; }   // the one bound longest ago
        memset(t, 0, sizeof *t); t->a = a; t->n = n; t->fmt = fmt; t->vf = vf; t->serial = serial; t->al = al;
        g_tw_hook = tbw_wrote;
        static unsigned nl; if (nl++ < 16) VKLOG("buffer texture read from a copy listed: %#llx +%llu, format %#x (GPU writes over it are copied on the GPU)", (unsigned long long)a, (unsigned long long)n, fmt);
    }
    t->used = ++g_tbw_tick;
    VkBufferView v = VK_NULL_HANDLE;
    uint64_t pf = gw_pending_fence(a, n);
    if (t->dirty || (t->fence != open && pf >= open)) {   // written in this submission after its last GPU copy, and no copy can be recorded inside the pass
        g_tbw_cpu_racy++; static unsigned nr; if (nr++ < 8) VKLOG("[RED] buffer texture %#llx +%llu (format %#x) written on the GPU in this submission with no copy since: read from a CPU copy", (unsigned long long)a, (unsigned long long)n, fmt);
        goto out;
    }
    if (vk_ubd_overlaps(a, n)) goto out;   // deferred updates over it: vk_ubd_read applies them to the CPU copy
    if (t->fence != open) {
        if (!pf) goto out;   // no GPU write pending: memory is what the GPU reads
        VkCommandBuffer ub = vk_upload_cmd(); int barrier = 0;   // written in an earlier submission not known to be complete
        if (!tbw_copy(ub, t, &barrier)) goto out;
        vk_img_barrier_all(ub);
    }
    if (!t->view) {
        VkBufferViewCreateInfo ci = {VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO, NULL, 0, t->cb, vf, t->co, n};
        if (vkCreateBufferView(V.dev, &ci, NULL, &t->view)) t->view = VK_NULL_HANDLE; else vk_defer_free_bview(t->view);   // (until this submission completes, as the copy)
    }
    v = t->view;
out:
    pthread_mutex_unlock(&g_tbw_mu);
    return v;
}
void vk_tbuf_gpu_forget(uint64_t serial) {   // a pool chunk goes (vk_tbuf_drop_pool): its tables leave the list
    pthread_mutex_lock(&g_tbw_mu);
    int o = 0; for (int i = 0; i < g_ntbw; i++) { if (g_tbw[i].serial == serial) { if (g_tbw[i].dirty) g_tbw_dirty--; continue; } g_tbw[o++] = g_tbw[i]; }
    g_ntbw = o;
    pthread_mutex_unlock(&g_tbw_mu);
}
// DM_VK_X_TBUF_PROBE=1 (start-up, debug; #707): checks of the buffer textures that vk_tbuf_view reads from a per-bind CPU copy (an offset under the texel buffer
// alignment). Each table (address, size, format) gets a line with its pool, a line for each new GPU writer over it (the caller of vk_gpu_wrote), and three checks:
//  - stale, prior: a GPU write of an earlier submission that is not complete was pending over the table at the copy. This part's upload buffer runs after every
//    earlier submission and before this part's draws, so a GPU copy of a window of the table recorded there is what the draw reads on the Switch. If it is not
//    the CPU copy's bytes, the copy was stale or torn.
//  - stale, open: the pending write is in the submission being recorded, so no GPU copy before the pass can show it. After the submission completes, a sample of
//    the table in memory is compared with the copy's; a later GPU write over the table makes the check unknown (the memory then holds that write too).
//  - coherence: no GPU write pending, no deferred or in-flight update over the window. The upload buffer copies the window; the CPU reads it at the record (S0)
//    and when the submission is complete (S1). S0 == S1 and the GPU's bytes differ: the CPU and the GPU do not see the same memory. S0 != S1: unstable, not counted.
// A summary every 2 s while copies are made. The checks cost a 64 KB hash per copy and a 64 KB GPU copy at most every 50 ms (stale) or 250 ms (coherence) a table.
enum { TP_TABLES = 16, TP_SLOTS = 8, TP_WIN = 65536, TP_SAMPLES = 64, TP_SAMPLE = 1024, TP_WRITERS = 8, TP_STALE_PRIOR = 1, TP_STALE_OPEN, TP_COH };
typedef struct { uint64_t a, n; uint32_t fmt, win; uint64_t copies, racy_open, racy_prior, cpu_changes, gpu_writes, last_hash, stale_ns, coh_ns; int has_hash, gpu_since, nwriter; const void *writer[TP_WRITERS]; } tp_table;
typedef struct { int kind, t, busy, overwritten; uint64_t a, n, fence, hash; uint8_t *want, *s0, *rp; VkBuffer rb; VkDeviceMemory rm; } tp_slot;   // a: the window's address, n its length (the whole table for stale, open)
static tp_table g_tp[TP_TABLES]; static int g_tp_ntab; static tp_slot g_tps[TP_SLOTS]; static pthread_mutex_t g_tp_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_tp_copies, g_tp_bytes, g_tp_noslot, g_tp_chk[4], g_tp_bad[4], g_tp_unk[4], g_tp_log_ns, g_tp_log_copies;
static const char *const g_tp_kind[4] = {"", "stale, prior", "stale, open", "coherence"};
int vk_tbuf_probe_on(void) {
    static int v = -1;
    if (v < 0) { const char *e = getenv("DM_VK_X_TBUF_PROBE"); v = e && atoi(e) != 0; if (v) VKLOG("[tbuf probe] on (DM_VK_X_TBUF_PROBE=1): buffer textures read from a copy are checked"); }
    return v;
}
static uint64_t tp_ns(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec; }
static uint64_t tp_mix(uint64_t h, const uint8_t *p, size_t n) {
    size_t i = 0;
    for (; i + 8 <= n; i += 8) { uint64_t w; memcpy(&w, p + i, 8); h = (h ^ w) * 0x100000001b3ull; h ^= h >> 29; }
    for (; i < n; i++) h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}
static uint64_t tp_hash(const uint8_t *p, uint64_t n) {   // a sample: TP_SAMPLES pieces of TP_SAMPLE bytes spread over the table (all of it when it is small)
    uint64_t h = 0xcbf29ce484222325ull;
    if (n <= (uint64_t)TP_SAMPLES * TP_SAMPLE) return tp_mix(h, p, (size_t)n);
    uint64_t step = n / TP_SAMPLES;
    for (int i = 0; i < TP_SAMPLES; i++) h = tp_mix(h, p + (uint64_t)i * step, TP_SAMPLE);
    return h;
}
static int tp_updates_over(uint64_t a, uint64_t n) {   // a deferred update, or one in flight, over [a, a + n): the CPU copy has bytes that memory may not have yet
    uint64_t done = vk_fence_done();
    for (int i = 0; i < g_ninfl; i++) if (g_infl[i].fence > done && g_infl[i].lo < a + n && a < g_infl[i].hi) return 1;
    return vk_ubd_overlaps(a, n);
}
static tp_slot *tp_slot_get(void) {
    for (int i = 0; i < TP_SLOTS; i++) {
        tp_slot *s = &g_tps[i]; if (s->busy) continue;
        if (!s->rb) {
            VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, TP_WIN, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE};
            if (vkCreateBuffer(V.dev, &bi, NULL, &s->rb)) { s->rb = VK_NULL_HANDLE; return NULL; }
            VkMemoryRequirements req; vkGetBufferMemoryRequirements(V.dev, s->rb, &req);
            VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req.size, vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0)};
            void *m = NULL;
            if (vkAllocateMemory(V.dev, &ai, NULL, &s->rm)) { vkDestroyBuffer(V.dev, s->rb, NULL); s->rb = VK_NULL_HANDLE; return NULL; }
            if (vkBindBufferMemory(V.dev, s->rb, s->rm, 0) || vkMapMemory(V.dev, s->rm, 0, VK_WHOLE_SIZE, 0, &m)) {
                vkDestroyBuffer(V.dev, s->rb, NULL); vkFreeMemory(V.dev, s->rm, NULL); s->rb = VK_NULL_HANDLE; s->rm = VK_NULL_HANDLE; return NULL; }
            s->rp = m; s->want = malloc(TP_WIN); s->s0 = malloc(TP_WIN);
        }
        return s;
    }
    g_tp_noslot++; return NULL;
}
static int tp_readback(tp_slot *s, uint64_t a, uint64_t n) {   // a GPU copy of [a, a + n) into s's buffer, in this part's upload buffer (after every earlier submission)
    VkBuffer b; VkDeviceSize off;
    if (!vk_buf_at(a, n, &b, &off)) return 0;
    VkCommandBuffer cb = vk_upload_cmd();
    vk_img_barrier_all(cb);
    VkBufferCopy r = {off, 0, n}; vkCmdCopyBuffer(cb, b, s->rb, 1, &r);
    VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
    return 1;
}
static uint64_t tp_diff(const uint8_t *x, const uint8_t *y, uint64_t n, uint64_t *first) {
    uint64_t d = 0; *first = n;
    for (uint64_t i = 0; i < n; i++) if (x[i] != y[i]) { if (!d) *first = i; d++; }
    return d;
}
static void tp_bad(const tp_slot *s, const uint8_t *cpu, const uint8_t *gpu, const char *cpu_name) {
    uint64_t first, d = tp_diff(cpu, gpu, s->n, &first), w = first & ~3ull; uint32_t cw = 0, gw = 0;
    if (w + 4 <= s->n) { memcpy(&cw, cpu + w, 4); memcpy(&gw, gpu + w, 4); }
    static int nlog[4]; if (nlog[s->kind]++ < 12) VKLOG("[tbuf probe] [RED] %s: table #%d, window %#llx +%llu: %llu bytes differ, first at +%llu (%s %08x, GPU %08x)", g_tp_kind[s->kind], s->t,
        (unsigned long long)s->a, (unsigned long long)s->n, (unsigned long long)d, (unsigned long long)first, cpu_name, cw, gw);
}
static void tp_poll(void) {   // the checks whose submission is complete
    uint64_t done = vk_fence_done();
    for (int i = 0; i < TP_SLOTS; i++) {
        tp_slot *s = &g_tps[i]; if (!s->busy || s->fence > done) continue;
        int k = s->kind; const uint8_t *mem = (const uint8_t *)(uintptr_t)s->a;
        if (k == TP_STALE_OPEN) {
            if (s->overwritten) g_tp_unk[k]++;
            else if (g_tp_chk[k]++, tp_hash(mem, s->n) != s->hash) { g_tp_bad[k]++; static int nlog; if (nlog++ < 12) VKLOG("[tbuf probe] [RED] %s: table #%d: the copy's sample is not memory's after its submission", g_tp_kind[k], s->t); }
        } else if (k == TP_STALE_PRIOR) {
            g_tp_chk[k]++; if (memcmp(s->want, s->rp, s->n)) { g_tp_bad[k]++; tp_bad(s, s->want, s->rp, "copy"); }
        } else if (memcmp(mem, s->s0, s->n)) g_tp_unk[k]++;
        else { g_tp_chk[k]++; if (memcmp(s->s0, s->rp, s->n)) { g_tp_bad[k]++; tp_bad(s, s->s0, s->rp, "CPU"); } }
        s->busy = 0;
    }
}
static void tp_gpu_write(uint64_t a, uint64_t n, uint64_t f, const void *pc) {
    pthread_mutex_lock(&g_tp_mu);
    tp_poll();
    for (int i = 0; i < g_tp_ntab; i++) {
        tp_table *t = &g_tp[i]; if (!(t->a < a + n && a < t->a + t->n)) continue;
        t->gpu_writes++; t->gpu_since = 1;
        int seen = 0; for (int j = 0; j < t->nwriter; j++) if (t->writer[j] == pc) seen = 1;
        if (!seen && t->nwriter < TP_WRITERS) {
            t->writer[t->nwriter++] = pc;
            Dl_info di; const char *sym = "?"; uintptr_t so = 0, lo = 0;
            if (dladdr(pc, &di)) { if (di.dli_sname) { sym = di.dli_sname; so = (uintptr_t)pc - (uintptr_t)di.dli_saddr; } lo = (uintptr_t)pc - (uintptr_t)di.dli_fbase; }
            VKLOG("[tbuf probe] table #%d: GPU write %#llx +%llu (fence %llu) by %s+%#lx (library offset %#lx)", i, (unsigned long long)a, (unsigned long long)n, (unsigned long long)f, sym, (unsigned long)so, (unsigned long)lo);
        }
        for (int j = 0; j < TP_SLOTS; j++) { tp_slot *s = &g_tps[j]; if (s->busy && s->kind == TP_STALE_OPEN && s->t == i) s->overwritten = 1; }
    }
    pthread_mutex_unlock(&g_tp_mu);
}
// called by vk_tbuf_view after it made the copy of [a, a + n) (copy: its bytes)
void vk_tbuf_probe_copy(uint64_t a, uint64_t n, uint32_t fmt, const uint8_t *copy) {
    if (!n || nvn_sparse_address_pool(a, n)) return;
    pthread_mutex_lock(&g_tp_mu);
    tp_poll();
    int ti = -1; for (int i = 0; i < g_tp_ntab; i++) if (g_tp[i].a == a && g_tp[i].n == n && g_tp[i].fmt == fmt) ti = i;
    if (ti < 0 && g_tp_ntab < TP_TABLES) {
        ti = g_tp_ntab; tp_table *t = &g_tp[ti]; memset(t, 0, sizeof *t); t->a = a; t->n = n; t->fmt = fmt;
        g_tp_ntab++; g_tp_hook = tp_gpu_write;
        vkpool_t *p = vk_pool_of(a, 1);
        if (p) VKLOG("[tbuf probe] table #%d: %#llx +%llu, format %#x; pool chunk %#llx-%#llx of %#llx-%#llx: %s%s%s%s, NVN flags %#x", ti, (unsigned long long)a, (unsigned long long)n, fmt,
            (unsigned long long)p->lo, (unsigned long long)p->hi, (unsigned long long)p->base, (unsigned long long)p->end, p->zero_copy ? "zero-copy" : "copied", p->noncoherent ? ", non-coherent" : "",
            p->shadow ? ", GPU copy merged back" : "", p->slab ? ", a slab slot" : "", p->flags);
        else VKLOG("[tbuf probe] table #%d: %#llx +%llu, format %#x; no pool", ti, (unsigned long long)a, (unsigned long long)n, fmt);
    }
    uint64_t now = tp_ns();
    if (ti >= 0) {
        tp_table *t = &g_tp[ti]; tp_slot *s;
        t->copies++; g_tp_copies++; g_tp_bytes += n;
        uint64_t h = tp_hash(copy, n);
        if (t->has_hash && h != t->last_hash && !t->gpu_since) t->cpu_changes++;   // changed with no GPU write over it since the last copy: the CPU wrote it
        t->last_hash = h; t->has_hash = 1; t->gpu_since = 0;
        uint64_t pf = gw_pending_fence(a, n), open = g_fence + 1, nwin = (n + TP_WIN - 1) / TP_WIN, woff = (t->win++ % nwin) * TP_WIN, wlen = n - woff < TP_WIN ? n - woff : TP_WIN;
        if (pf >= open) {
            t->racy_open++;
            if (now >= t->stale_ns && (s = tp_slot_get())) { s->kind = TP_STALE_OPEN; s->t = ti; s->a = a; s->n = n; s->hash = h; s->fence = open; s->overwritten = 0; s->busy = 1; t->stale_ns = now + 50000000ull; }
        } else if (pf) {
            t->racy_prior++;
            if (now >= t->stale_ns && !tp_updates_over(a + woff, wlen) && (s = tp_slot_get()) && tp_readback(s, a + woff, wlen)) {
                s->kind = TP_STALE_PRIOR; s->t = ti; s->a = a + woff; s->n = wlen; memcpy(s->want, copy + woff, wlen); s->fence = open; s->busy = 1; t->stale_ns = now + 50000000ull; }
        } else if (now >= t->coh_ns && !tp_updates_over(a + woff, wlen) && (s = tp_slot_get())) {
            memcpy(s->s0, (const void *)(uintptr_t)(a + woff), wlen);
            if (tp_readback(s, a + woff, wlen)) { s->kind = TP_COH; s->t = ti; s->a = a + woff; s->n = wlen; s->fence = open; s->busy = 1; t->coh_ns = now + 250000000ull; }
        }
    }
    if (now >= g_tp_log_ns && g_tp_copies != g_tp_log_copies) {
        g_tp_log_ns = now + 2000000000ull; g_tp_log_copies = g_tp_copies;
        VKLOG("[tbuf probe] %llu copies (%.1f MB); stale, prior: %llu of %llu checked; stale, open: %llu of %llu checked (%llu unknown); coherence: %llu of %llu checked (%llu unstable); %llu not checked (no free slot); GPU copies %llu (%.1f MB), CPU copies racing this submission %llu",
            (unsigned long long)g_tp_copies, g_tp_bytes / 1048576.0, (unsigned long long)g_tp_bad[TP_STALE_PRIOR], (unsigned long long)g_tp_chk[TP_STALE_PRIOR], (unsigned long long)g_tp_bad[TP_STALE_OPEN],
            (unsigned long long)g_tp_chk[TP_STALE_OPEN], (unsigned long long)g_tp_unk[TP_STALE_OPEN], (unsigned long long)g_tp_bad[TP_COH], (unsigned long long)g_tp_chk[TP_COH], (unsigned long long)g_tp_unk[TP_COH],
            (unsigned long long)g_tp_noslot, (unsigned long long)g_tbw_copies, g_tbw_bytes / 1048576.0, (unsigned long long)g_tbw_cpu_racy);
        for (int i = 0; i < g_tp_ntab; i++) { const tp_table *t = &g_tp[i];
            VKLOG("[tbuf probe]   table #%d (%#llx +%llu, format %#x): %llu copies, %llu racy (open submission), %llu racy (earlier submission), %llu GPU writes, %llu changes by the CPU", i,
                (unsigned long long)t->a, (unsigned long long)t->n, t->fmt, (unsigned long long)t->copies, (unsigned long long)t->racy_open, (unsigned long long)t->racy_prior, (unsigned long long)t->gpu_writes,
                (unsigned long long)t->cpu_changes); }
    }
    pthread_mutex_unlock(&g_tp_mu);
}
// a uniform binding [a, a + n) that deferred updates overlap: its shadow (0 when none overlaps). Shadows are kept per (address, size) until the next update.
int vk_ubd_shadow(uint64_t a, uint64_t n, VkBuffer *buf, VkDeviceSize *off) {
    if (!g_nubd || !vk_ubd_overlaps(a, n)) return 0;   // (a binding no deferred update touches reads memory on the GPU, after the in-flight copies: no shadow needed)
    enum { NC = 64 }; static struct { uint64_t a, n, gen; VkBuffer b; VkDeviceSize o; } c[NC];
    unsigned k = (unsigned)((a ^ n * 0x9E3779B97F4A7C15ull) >> 6) % NC;
    extern int g_x_noshc; if (c[k].a == a && c[k].n == n && c[k].gen == g_ubd_gen && !g_x_noshc) { *buf = c[k].b; *off = c[k].o; return 1; }
    uint8_t *d = vk_scratch(n, V.props.limits.minUniformBufferOffsetAlignment, buf, off); vk_ubd_read(a, n, d); g_ubd_bytes += n;
    c[k].a = a; c[k].n = n; c[k].gen = g_ubd_gen; c[k].b = *buf; c[k].o = *off; g_ubd_shadows++;
    return 1;
}
void mtl_sub_index(const uint64_t *h, int n) { (void)h; (void)n; }
void mtl_exec_rest(const uint64_t *h, int n) { (void)h; (void)n; }

// completion: a queue of committed submissions, each with its CPU-visible effects
typedef struct cpend { uint64_t fence, frame; post_op *ops; int n; int slot, rslot; int npass; pass_meta pmeta[PASSQ]; struct cpend *next; } cpend;
static cpend *g_ch, *g_ct; static pthread_mutex_t g_cmu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_ccv = PTHREAD_COND_INITIALIZER;
uint64_t guest_ns(void);
static uint64_t gpu_ticks(void) { uint64_t g = guest_ns(); if (!g) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); g = (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; } return g * DM_GAME_GPU_TICK_NUM / 625; }   // profile gpu_tick_rate: 19.2 MHz (12 per 625 ns) or 614.4 MHz (384)
// GPU time per NVN frame (the sum of its submissions' timestamp spans), for the timing line's GPU column: the frame a submission belongs to is the one being replayed
static uint64_t g_cur_frame, g_frame_gpu[64], g_frame_gpu_of[64];
void mtl_set_frame(uint64_t f) { __atomic_store_n(&g_cur_frame, f, __ATOMIC_RELAXED); }
double mtl_gpu_ms(uint64_t f) { return g_frame_gpu_of[f % 64] == f + 1 ? g_frame_gpu[f % 64] / 1e6 : -1; }
double vk_gpu_ms_recent(void) {   // the latest finished frame's GPU time among the last 8 (-1: none known)
    uint64_t f = __atomic_load_n(&g_cur_frame, __ATOMIC_RELAXED);
    for (uint64_t k = 2; k < 8 && k <= f; k++) { double g = mtl_gpu_ms(f - k); if (g >= 0) return g; }
    return -1;
}
// DM_VK_PASS_SPIKE=<ms> (read at start-up, with DM_VK_PASS_TIMES; default 25): a frame whose timed passes and dispatches, or whose submissions, take more than that lists its costliest
// ones, to find what a one-frame GPU spike drew (Tears of the Kingdom: 25-180 ms frames among 10-13 ms ones while fighting). Completion thread only
static uint64_t g_sf_frame = ~0ull; static struct { double ms; pass_meta m; } g_sf[PASSQ * 4]; static int g_nsf; static double g_sf_tot;
static void pass_spike_add(double ms, const pass_meta *m) { g_sf_tot += ms; if (g_nsf < PASSQ * 4) { g_sf[g_nsf].ms = ms; g_sf[g_nsf].m = *m; g_nsf++; } }
static void pass_spike_flush(void) {
    static double lim = -1; if (lim < 0) { const char *e = getenv("DM_VK_PASS_SPIKE"); lim = e && atof(e) > 0 ? atof(e) : 25; }
    double fg = g_sf_frame != ~0ull ? mtl_gpu_ms(g_sf_frame) : -1;   // the frame's submissions end to end: a spike outside the timed passes shows as the difference
    if (g_sf_frame != ~0ull && (g_sf_tot > lim || fg > lim)) {
        for (int i = 0; i < g_nsf && i < 6; i++) for (int j = i + 1; j < g_nsf; j++) if (g_sf[j].ms > g_sf[i].ms) { __typeof__(g_sf[0]) x = g_sf[i]; g_sf[i] = g_sf[j]; g_sf[j] = x; }
        char b[1200]; int o = snprintf(b, sizeof b, "GPU spike: frame %llu, %.2f ms in %d passes and dispatches (frame GPU %.2f ms, %.2f outside them):", (unsigned long long)g_sf_frame, g_sf_tot, g_nsf, fg, fg - g_sf_tot);
        for (int i = 0; i < g_nsf && i < 6 && o < (int)sizeof b - 100; i++) { const pass_meta *m = &g_sf[i].m;
            if (m->fmt == PT_DISPATCH) o += snprintf(b + o, sizeof b - (size_t)o, " #%u %.2f ms (dispatch %ux%ux%u);", m->fidx, g_sf[i].ms, m->w, m->h, m->draws);
            else o += snprintf(b + o, sizeof b - (size_t)o, " #%u %.2f ms (%ux%u fmt %u, %u draws);", m->fidx, g_sf[i].ms, m->w, m->h, m->fmt, m->draws & 0xffff); }
        VKLOG("%s", b);
    }
    g_nsf = 0; g_sf_tot = 0;
}
// ---- occlusion queries at completion: read a segment's results (no wait) and give its slots back to the ring ----
enum { OQ_RB = 64 };   // queries read and reset per call: the ring wraps, so a segment is taken in contiguous runs of its slots
static void oq_slots_back(uint64_t q0, uint32_t nq) {
    for (uint64_t q = q0; q < q0 + nq;) {
        uint32_t s = (uint32_t)(q % OQ_N), k = (uint32_t)(q0 + nq - q < OQ_N - s ? q0 + nq - q : OQ_N - s); if (k > OQ_RB) k = OQ_RB;
        vkResetQueryPool(V.dev, g_oqpool, s, k); q += k;
    }
    vk_oq_give(q0, nq);
}
static uint64_t oq_take(uint64_t q0, uint32_t nq, uint32_t *unav) {
    uint64_t sum = 0; *unav = 0;
    for (uint64_t q = q0; q < q0 + nq;) {
        uint32_t s = (uint32_t)(q % OQ_N), k = (uint32_t)(q0 + nq - q < OQ_N - s ? q0 + nq - q : OQ_N - s); if (k > OQ_RB) k = OQ_RB;
        uint64_t r[2 * OQ_RB];
        VkResult e = vkGetQueryPoolResults(V.dev, g_oqpool, s, k, 16 * (size_t)k, r, 16, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
        for (uint32_t i = 0; i < k; i++) { if (e != VK_SUCCESS || !r[2 * i + 1]) { sum++; (*unav)++; } else sum += r[2 * i]; }   // unavailable after its fence: one sample, visible
        q += k;
    }
    oq_slots_back(q0, nq);
    return sum;
}
static void *completion_main(void *a) {
    (void)a; pthread_setname_np(pthread_self(), "dm-vk-complete");
    for (;;) {
        pthread_mutex_lock(&g_cmu);
        while (!g_ch) pthread_cond_wait(&g_ccv, &g_cmu);
        cpend *c = g_ch; pthread_mutex_unlock(&g_cmu);
        if (V.has_timeline) wait_fence(c->fence); else { VkResult r = vkWaitForFences(V.dev, 1, &g_fring[c->fence % NFRING], VK_TRUE, UINT64_MAX); if (r != VK_SUCCESS) die("[vk] GPU fence wait did not complete: %d", r); }
        if (g_shadow_pools && c->rslot >= 0) pools_copy_back(&g_slot[c->rslot]);
        if (g_tsq && c->slot >= 0) { uint64_t t[2]; if (vkGetQueryPoolResults(V.dev, g_tsq, 2 * (uint32_t)c->slot, 2, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && t[1] > t[0])
            { uint64_t ns = (uint64_t)((double)(t[1] - t[0]) * V.props.limits.timestampPeriod); g_gpu_ns += ns; int k = (int)(c->frame % 64);
              if (g_frame_gpu_of[k] != c->frame + 1) { g_frame_gpu[k] = 0; g_frame_gpu_of[k] = c->frame + 1; } g_frame_gpu[k] += ns; } }
        if (g_pq && pass_times_on() && c->slot >= 0) {   // this submission's passes
            int np = c->npass; uint64_t t[PASSQ * 2];
            if (c->frame != g_sf_frame) { pass_spike_flush(); g_sf_frame = c->frame; }
            if (np && vkGetQueryPoolResults(V.dev, g_pq, (uint32_t)(c->slot * PASSQ * 2), (uint32_t)np * 2, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS)
                for (int i = 0; i < np; i++) if (t[2 * i + 1] > t[2 * i]) { pass_spike_add((double)(t[2 * i + 1] - t[2 * i]) * V.props.limits.timestampPeriod / 1e6, &c->pmeta[i]); int f = (int)c->pmeta[i].fidx; g_pacc[f] += (double)(t[2 * i + 1] - t[2 * i]) * V.props.limits.timestampPeriod / 1e6; g_pcnt[f]++; g_plast[f] = c->pmeta[i]; if (f + 1 > g_pmax) g_pmax = f + 1; }
        }
        uint64_t now = gpu_ticks(), tend = 0;
        if (g_tsq && c->slot >= 0) { uint64_t t[2]; if (vkGetQueryPoolResults(V.dev, g_tsq, 2 * (uint32_t)c->slot, 2, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) tend = t[1]; }
        // Counter timestamps: one affine map of the GPU clock onto the guest's unit, anchored at the submission's end and at its completion.
        // The guest clock freezes while the game is held (pause menu, background, the system keyboard: guest_clock_freeze_for) and the GPU
        // counter keeps running, so the map is re-anchored when its end leads now. Now leading the map's end by 100 ms also catches a counter
        // wrap (a driver with fewer valid timestamp bits) and slow drift; a report then never lands past the guest clock.
        static uint64_t g_ts_o; static int g_ts_set; uint64_t ts_end = now;
        if (tend) {
            uint64_t qe = (uint64_t)((double)tend * V.props.limits.timestampPeriod * DM_GAME_GPU_TICK_NUM / 625);   // GPU ticks → NVN ticks, the guest's 625/12 ns unit (625/384 with gpu_tick_rate 614.4)
            if (!g_ts_set || g_ts_o + qe > now || now - (g_ts_o + qe) > 100000000ull * DM_GAME_GPU_TICK_NUM / 625) { g_ts_o = now - qe; g_ts_set = 1; }   // 100 ms in NVN ticks
            ts_end = g_ts_o + qe;
        }
        for (int i = 0; i < c->n; i++) {
            post_op *o = &c->ops[i];
            if (o->kind == 1) { if (o->mode == 1) *o->val += o->v; else *o->val = o->v; continue; }
            if (o->kind == 4) { oq_slots_back(o->oq0, o->oqn); continue; }   // a samples-passed reset: its queries go back unread (the zero rides the next report)
            if (o->kind == 3) {   // a samples-passed report: its segment added to the running count, in submission order
                uint32_t unav; uint64_t sum = oq_take(o->oq0, o->oqn, &unav);
                oq_seg s = {o->oq0, o->oqn, o->oql, o->mode}; uint64_t rec[2] = {vk_oq_add(&s, sum, unav), ts_end};
                memcpy((void *)(uintptr_t)o->addr, rec, sizeof rec); continue;
            }
            // The guest measures frame time as the difference of two reports; back-dating each to its own submission's completion compressed
            // that difference (the completion thread drains several submissions in one burst), so Unreal's automatic resolution read 17 ms of a
            // frame that took 33 ms and raised the resolution. A report without a usable query takes the submission's end on the same map.
            uint64_t ts = ts_end, tq = 0;
            if (o->q >= 0 && tend && vkGetQueryPoolResults(V.dev, g_cq, (uint32_t)o->q, 1, 8, &tq, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && tq && tq <= tend)
                ts = g_ts_o + (uint64_t)((double)tq * V.props.limits.timestampPeriod * DM_GAME_GPU_TICK_NUM / 625);
            // render_cond: a timestamp report's counter field is 0, as on the GPU (gfx_vk_exec.c render_cond evaluates conditions on it)
            uint64_t rec[2] = {o->type == 0 || o->type == 0x10 ? (DM_GAME_RENDER_COND ? 0 : ts) : o->type == NVN_COUNTER_TYPE_SAMPLES_PASSED ? (1u << 20) : 0, ts}; memcpy((void *)(uintptr_t)o->addr, rec, sizeof rec);
        }
        pthread_mutex_lock(&g_cmu); g_ch = c->next; if (!g_ch) g_ct = NULL; pthread_mutex_unlock(&g_cmu);
        if (g_prereset > 0 && c->rslot >= 0) { vksub_t *s = &g_slot[c->rslot];   // its command buffers reset here (slot_recycle); the slot is not taken before g_done passes this fence
            if (s->fence == c->fence) { for (int i = 0; i < s->nmain_alloc; i++) vkResetCommandBuffer(s->mains[i], 0); for (int i = 0; i < s->nup_alloc; i++) vkResetCommandBuffer(s->ups[i], 0); } }
        pthread_mutex_lock(&g_done_mu); if (c->fence > g_done) __atomic_store_n(&g_done, c->fence, __ATOMIC_RELEASE); pthread_cond_broadcast(&g_done_cv); pthread_mutex_unlock(&g_done_mu);
        free(c->ops); free(c);
    }
    return NULL;
}
static void completion_start(void) { pthread_t t; if (pthread_create(&t, NULL, completion_main, NULL)) die("[vk] completion thread"); pthread_detach(t); }

// DM_VK_MEMLOG=<s>: every s seconds a line with the process's memory (/proc/self/status: resident anonymous / file / shared, swapped), the system's (/proc/meminfo, memory pressure
// from /proc/pressure/memory) and the pools made zero-copy (hardware buffers: never swapped) or copied. Android's low-memory killer ends a game with SIGKILL and nothing in its log;
// sampling from outside (dumpsys meminfo, run-as) stalled for half a minute under that pressure on an AYN Thor (Pokemon Pokopia, 2026-11-02), and these reads do not
static long kb_of(const char *buf, const char *key) { const char *p = strstr(buf, key); return p ? strtol(p + strlen(key), NULL, 10) : -1; }
static int slurp_small(const char *path, char *buf, size_t n) {
    FILE *f = fopen(path, "r"); if (!f) return 0;
    size_t k = fread(buf, 1, n - 1, f); fclose(f); buf[k] = 0; return 1;
}
static void *memlog_main(void *arg) {
    unsigned s = (unsigned)(uintptr_t)arg; char st[4096], mi[4096], ps[256];
    for (;;) {
        sleep(s);
        if (!slurp_small("/proc/self/status", st, sizeof st) || !slurp_small("/proc/meminfo", mi, sizeof mi)) continue;
        const char *some = slurp_small("/proc/pressure/memory", ps, sizeof ps) ? strstr(ps, "avg10=") : NULL;
        VKLOG("[mem] process: anon %ld MB, file %ld MB, shared %ld MB, swapped %ld MB | system: available %ld MB, free %ld MB, swap free %ld MB, pressure %.*s | pools: zero-copy %.0f MB (%.0f MB of it backed when first used, %.0f MB not used yet), copied %.0f MB, used %.0f MB",
              kb_of(st, "RssAnon:") >> 10, kb_of(st, "RssFile:") >> 10, kb_of(st, "RssShmem:") >> 10, kb_of(st, "VmSwap:") >> 10,
              kb_of(mi, "MemAvailable:") >> 10, kb_of(mi, "MemFree:") >> 10, kb_of(mi, "SwapFree:") >> 10, some ? 11 : 1, some ? some : "?", (g_zc_bytes + g_lazy_bytes) / 1048576.0, g_lazy_bytes / 1048576.0, (g_lazy_total - g_lazy_bytes) / 1048576.0, g_cp_bytes / 1048576.0, g_used_bytes / 1048576.0);
    }
    return NULL;
}
static void memlog_start(void) {
    const char *e = getenv("DM_VK_MEMLOG"); int s = e ? atoi(e) : 0; if (s <= 0) return;
    pthread_t t; if (!pthread_create(&t, NULL, memlog_main, (void *)(uintptr_t)s)) pthread_detach(t);
}
uint64_t mtl_sub_commit(void) {
    { void vk_prof_end(void); vk_prof_end(); }
    vksub_t *s = cur();
    vk_end_pass_land();
    pools_readback_barrier(s->main);
    if (g_tsq) vkCmdWriteTimestamp(s->main, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, g_tsq, 2 * (uint32_t)g_cur + 1);
    VkResult er = vkEndCommandBuffer(s->main); if (s->cb_err && er >= 0) er = VK_ERROR_OUT_OF_HOST_MEMORY;
    if (er < 0) {   // the driver refused something recorded in it: logged with what the submission held, then it is dropped and the game goes on
        extern uint32_t g_sub_ops[64]; char ops[600]; int o = 0;
        for (int i = 0; i < 64 && o < (int)sizeof ops - 16; i++) if (g_sub_ops[i]) o += snprintf(ops + o, sizeof ops - (size_t)o, " %d:%u", i, g_sub_ops[i]);
        static int n; if (n++ < 3) VKLOG("[RED] vkEndCommandBuffer failed (%d): submission dropped; record ops (op:count)%s", er, ops);
        vk_bisect_result(0);
        if (s->nmain_sent) {   // parts already sent may still run: nothing more is submitted (the submission below only signals its fence)
            s->nmain_sent = s->nmain_used; s->up_used = 0; s->cb_err = 0; s->no_ts = 1; vk_ubd_land_drop();
        } else {
            vkResetCommandPool(V.dev, s->pool, 0); VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
            s->main = s->mains[0]; s->nmain_used = 1; s->cb_err = 0; s->no_ts = 1;   // no timestamps: the slot's queries still hold an older submission's
            if (s->nup_used > 1) { s->up = s->ups[0]; s->nup_used = 1; }
            VKCHK(vkBeginCommandBuffer(s->main, &bi)); g_cmd_gen++; s->up_used = 0; vk_ubd_land_drop();
            pools_readback_barrier(s->main);
            VKCHK(vkEndCommandBuffer(s->main));
        }
    }
    else vk_bisect_result(1);
    { extern uint32_t g_sub_ops[64]; memset(g_sub_ops, 0, sizeof g_sub_ops); }
    if (s->up_used) { vk_img_barrier_all(s->up); VKCHK(vkEndCommandBuffer(s->up)); }
    uint64_t f = ++g_fence;
    VkCommandBuffer cbs[1 + MAIN_CBS]; uint32_t ncb = 0; if (s->up_used) cbs[ncb++] = s->up; for (int i = s->nmain_sent; i < s->nmain_used; i++) cbs[ncb++] = s->mains[i];
    VkTimelineSemaphoreSubmitInfo ts = {VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO, NULL, 0, NULL, 1, &f};
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, &ts, 0, NULL, NULL, ncb, cbs, 1, &g_timeline};
    VkFence fe = VK_NULL_HANDLE;
    if (!V.has_timeline) {   // the ring's fence for f: free once the completion thread has passed f - NFRING (already so: slot_recycle waited for f - NSLOT)
        if (f > NFRING) mtl_wait(f - NFRING, ~0ull);
        fe = g_fring[f % NFRING]; VKCHK(vkResetFences(V.dev, 1, &fe)); si.pNext = NULL; si.signalSemaphoreCount = 0;
    }
    if (sq_on()) sq_push(cbs, ncb, f);   // (fe is null: the submit thread runs with timeline semaphores only)
    else queue_submit(&si, fe, "");
    s->fence = f;
    cpend *c = calloc(1, sizeof *c); c->fence = f; c->frame = __atomic_load_n(&g_cur_frame, __ATOMIC_RELAXED); c->n = s->npost; c->rslot = g_cur; c->slot = s->no_ts ? -1 : g_cur; s->no_ts = 0;
    c->npass = g_npass[g_cur]; memcpy(c->pmeta, g_pmeta[g_cur], sizeof(pass_meta) * (size_t)c->npass);
    if (s->npost) { c->ops = malloc(s->npost * sizeof *c->ops); memcpy(c->ops, s->post, s->npost * sizeof *c->ops); }
    pthread_mutex_lock(&g_cmu); if (g_ct) g_ct->next = c; else g_ch = c; g_ct = c; pthread_cond_signal(&g_ccv); pthread_mutex_unlock(&g_cmu);
    s->npost = 0; g_cur = -1;
    pthread_mutex_unlock(&g_sub_lock);
    return f;
}
uint64_t mtl_last_fence(void) { return g_fence; }
int mtl_wait(uint64_t fence, uint64_t timeout_ns) {
    struct timespec dl; clock_gettime(CLOCK_REALTIME, &dl);
    uint64_t ns = (uint64_t)dl.tv_nsec + (timeout_ns > 3600ull * 1000000000ull ? 3600ull * 1000000000ull : timeout_ns);
    dl.tv_sec += (time_t)(ns / 1000000000ull); dl.tv_nsec = (long)(ns % 1000000000ull);
    pthread_mutex_lock(&g_done_mu);
    while (g_done < fence) if (pthread_cond_timedwait(&g_done_cv, &g_done_mu, &dl)) break;
    int ok = g_done >= fence; pthread_mutex_unlock(&g_done_mu);
    return ok;
}
void mtl_finish(void) { mtl_wait(g_fence, ~0ull); }
void mtl_drain(void) { mtl_finish(); vk_pipeline_cache_save(); }
