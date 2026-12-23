// vk_android.c: a game that draws with Vulkan itself (it imports the vk* entry points by name, as The Forge's Switch builds do) runs on the device's Vulkan driver.
// The game's NVN-free Vulkan has nothing for gfx_vk_*.c to replay: its calls go to the driver the host already loaded (gfx_vk_core.c vk_loader_gipa: the system
// loader, or Turnip through adrenotools), and only what the Switch has and Android has not is made here. Model:
//   · Switch and Android are both AArch64 with the same data model (LP64), so the game's structures, handles and pointers pass to the driver as they are
//   · every call runs on the calling thread's big host stack (hle_bigstack.c), as a GL game's calls do (gl_android.c): the game gets a stub of a table here (the driver
//     function's address in x16, then dm_bigstack_enter). The few functions with more than 8 integer arguments read stack arguments, which dm_bigstack_enter does not
//     carry: their stubs jump to the driver on the game's stack
//   · the table's entries are filled from the instance once it exists, then from the device: one table, refilled, serves the imports made before either
//   · the VK_NN_vi_surface window and its swapchain are made here: the swapchain's images are images of the game's own device, and a present copies the one shown
//     into an AHardwareBuffer that the host shows as it shows a GL game's frames (gfx_vk_present.c vk_present_vkimg). A worker thread waits for the copy and hands it on,
//     so the game thread never waits for its own GPU work
//   · what the driver must not see is taken out: the game's allocation callbacks (the driver would call guest code on its own threads), debug layers, extensions and
//     structures, extensions and features the driver lacks
//   · the shader compiler, device and swapchain calls run with FPCR 0: the game's rounding and flush-to-zero modes are its own, and the driver's compiler is not built for them
//   · Hades (The Forge) passes a command buffer where vkResetCommandPool takes a pool; that call resets the command buffer it names
#include "../host/hle.h"
#include "gfx_vk.h"
#include <android/hardware_buffer.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

vkimg_t *vk_image_from_ahb(AHardwareBuffer *b, uint32_t w, uint32_t h);   // gfx_vk_present.c
uint64_t vk_present_vkimg(vkimg_t *im, const int crop[4], double period);
void mtl_present_wait(uint64_t tk);
void dm_guest_frame_tick(void);                                            // host/hle_os.c
int dm_pacing_target(const char **src);                                    // host/dm_pacing.c
int dm_opmode(void);                                                       // host/hle_oe.c: 0 handheld, 1 console

#define VGLOG(...) LOG("[vk guest] " __VA_ARGS__)
#define VGRED(...) do { static int once_; if (!once_) { once_ = 1; LOG("[vk guest] [RED] " __VA_ARGS__); } } while (0)

// The game's FPCR is put aside for a driver call that compiles shaders or builds driver state, and put back after it
static inline uint64_t fpcr_enter(void) { uint64_t v; __asm__ volatile("mrs %0, fpcr" : "=r"(v)); if (v) __asm__ volatile("msr fpcr, %0" ::"r"((uint64_t)0)); return v; }
static inline void fpcr_leave(uint64_t v) { if (v) __asm__ volatile("msr fpcr, %0" ::"r"(v)); }

// ---------- the driver ----------
static PFN_vkGetInstanceProcAddr gipa;
static PFN_vkCreateInstance x_vkCreateInstance;
static PFN_vkEnumerateInstanceExtensionProperties x_vkEnumerateInstanceExtensionProperties;
static VkInstance g_inst;
static VkPhysicalDevice g_pd;
static VkDevice g_dev;
static int g_ndev;
static int has_fmt_list, has_foreign;
static VkPhysicalDeviceMemoryProperties g_mem;
static VkQueueFlags g_fam_flags[16];
static uint32_t g_nfam;

#define INST_FNS(X) X(vkDestroyInstance) X(vkEnumerateDeviceExtensionProperties) X(vkGetPhysicalDeviceFeatures) X(vkGetPhysicalDeviceFeatures2)               \
    X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkGetPhysicalDeviceMemoryProperties) X(vkGetPhysicalDeviceFormatProperties) X(vkCreateDevice)          \
    X(vkGetDeviceProcAddr)
#define DEV_FNS(X) X(vkDestroyDevice) X(vkGetDeviceQueue) X(vkGetDeviceQueue2) X(vkQueueSubmit) X(vkQueueSubmit2) X(vkQueueWaitIdle) X(vkQueueBindSparse) \
    X(vkDeviceWaitIdle) X(vkCreateCommandPool) X(vkDestroyCommandPool) X(vkResetCommandPool) X(vkResetCommandBuffer) X(vkAllocateCommandBuffers)          \
    X(vkFreeCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkCmdPipelineBarrier) X(vkCmdCopyImage) X(vkCmdBlitImage)                    \
    X(vkGetImageMemoryRequirements) X(vkAllocateMemory) X(vkFreeMemory) X(vkBindImageMemory) X(vkResetFences) X(vkWaitForFences)                         \
    X(vkGetAndroidHardwareBufferPropertiesANDROID) X(vkCreateShaderModule) X(vkDestroyShaderModule) X(vkCreateGraphicsPipelines)                         \
    X(vkCreateComputePipelines) X(vkDestroyPipeline) X(vkCreateRenderPass2)
// Objects made and destroyed by (device, create info, allocator, out) and (device, object, allocator): only the allocator is changed
#define PLAIN_OBJS(X) X(Buffer) X(BufferView) X(Image) X(ImageView) X(Sampler) X(Fence) X(Semaphore) X(Event) X(QueryPool) X(RenderPass) X(Framebuffer)    \
    X(DescriptorPool) X(DescriptorSetLayout) X(PipelineLayout) X(PipelineCache) X(DescriptorUpdateTemplate) X(SamplerYcbcrConversion)
#define FN_DECL(n) static PFN_##n x_##n;
#define OBJ_DECL(T) static PFN_vkCreate##T x_vkCreate##T; static PFN_vkDestroy##T x_vkDestroy##T;
INST_FNS(FN_DECL)
DEV_FNS(FN_DECL)
PLAIN_OBJS(OBJ_DECL)

// A function of the instance or the device; the KHR name when the core one is missing (a 1.1 instance has no 1.2 names)
static PFN_vkVoidFunction inst_fn(const char *name) {
    PFN_vkVoidFunction f = gipa(g_inst, name); char k[128];
    if (!f && snprintf(k, sizeof k, "%sKHR", name) < (int)sizeof k) f = gipa(g_inst, k);
    return f;
}
static PFN_vkVoidFunction dev_fn(VkDevice d, const char *name) {
    PFN_vkVoidFunction f = x_vkGetDeviceProcAddr(d, name); char k[128];
    if (!f && snprintf(k, sizeof k, "%sKHR", name) < (int)sizeof k) f = x_vkGetDeviceProcAddr(d, k);
    return f;
}
// What a name the game asks for runs: the device's own function while there is one device, the instance's otherwise; a vendor or KHR name the driver has under its
// promoted name (vkCmdDrawIndirectCountAMD as vkCmdDrawIndirectCount) is that
static PFN_vkVoidFunction driver_fn(const char *name) {
    PFN_vkVoidFunction f = NULL;
    if (g_dev && g_ndev == 1 && x_vkGetDeviceProcAddr) f = x_vkGetDeviceProcAddr(g_dev, name);
    if (!f && gipa && g_inst) f = gipa(g_inst, name);   // before the instance there is nothing to ask: the global functions are wrappers
    return f;
}
static PFN_vkVoidFunction driver_alias(const char *name) {
    PFN_vkVoidFunction f = driver_fn(name); char k[128]; size_t n = strlen(name);
    if (f || n < 6 || n >= sizeof k) return f;
    const char *sfx = name + n - 3;
    if (strcmp(sfx, "KHR") && strcmp(sfx, "EXT") && strcmp(sfx, "AMD")) return NULL;
    memcpy(k, name, n - 3); k[n - 3] = 0;
    if ((f = driver_fn(k))) return f;
    if (!strcmp(sfx, "AMD")) { memcpy(k + n - 3, "KHR", 4); f = driver_fn(k); }
    return f;
}

// ---------- the stub table ----------
#define NSLOT 512
void *g_vk_slot_fn[NSLOT];   // read by the stubs (not static: the assembly names it)
static const char *slot_name[NSLOT];
static uint8_t slot_said[NSLOT];
static int g_nslot;
static pthread_mutex_t slot_mu = PTHREAD_MUTEX_INITIALIZER;
extern const char vk_slot_big[], vk_slot_direct[];
__asm__(".text\n.p2align 3\n.globl vk_slot_big\n.hidden vk_slot_big\nvk_slot_big:\n.set vk_sb, 0\n.rept 512\n"
        "    adrp x16, g_vk_slot_fn\n    add x16, x16, :lo12:g_vk_slot_fn\n    ldr x16, [x16, #(vk_sb * 8)]\n    b dm_bigstack_enter\n.set vk_sb, vk_sb + 1\n.endr\n");   // 16 bytes a stub
__asm__(".text\n.p2align 3\n.globl vk_slot_direct\n.hidden vk_slot_direct\nvk_slot_direct:\n.set vk_sd, 0\n.rept 512\n"
        "    adrp x16, g_vk_slot_fn\n    add x16, x16, :lo12:g_vk_slot_fn\n    ldr x16, [x16, #(vk_sd * 8)]\n    br x16\n.set vk_sd, vk_sd + 1\n.endr\n");

// A function the driver has none of: what the game gets for it until the driver has it (the [vk guest] log names it once the device exists)
static VkResult vk_missing(void) { VGRED("a Vulkan function the driver has none of was called (its name is in the log)"); return VK_ERROR_EXTENSION_NOT_PRESENT; }

static void *slot_target(int k) {
    PFN_vkVoidFunction f = driver_alias(slot_name[k]);
    if (!f && g_dev && !slot_said[k]) { slot_said[k] = 1; VGLOG("the driver has no %s: a call returns VK_ERROR_EXTENSION_NOT_PRESENT", slot_name[k]); }
    return f ? (void *)f : (void *)vk_missing;
}
static void slots_refill(void) {
    pthread_mutex_lock(&slot_mu);
    for (int k = 0; k < g_nslot; k++) g_vk_slot_fn[k] = slot_target(k);
    pthread_mutex_unlock(&slot_mu);
}
// Functions with more than 8 integer arguments
static int is_wide(const char *name) {
    static const char *const wide[] = {"vkCmdPipelineBarrier", "vkCmdWaitEvents", "vkCmdTraceRaysNV", "vkCmdBuildAccelerationStructureNV"};
    for (size_t i = 0; i < sizeof wide / sizeof *wide; i++) if (!strcmp(name, wide[i])) return 1;
    return 0;
}
static void *slot_stub(const char *name) {
    int k;
    pthread_mutex_lock(&slot_mu);
    for (k = 0; k < g_nslot; k++) if (!strcmp(slot_name[k], name)) break;
    if (k == g_nslot && g_nslot < NSLOT) { slot_name[k] = strdup(name); g_nslot++; g_vk_slot_fn[k] = slot_target(k); }
    pthread_mutex_unlock(&slot_mu);
    if (k == NSLOT) { VGRED("more than %d Vulkan functions: %s and later ones run without a stub", NSLOT, name); PFN_vkVoidFunction f = driver_alias(name); return f ? (void *)f : (void *)vk_missing; }
    return (void *)((is_wide(name) ? vk_slot_direct : vk_slot_big) + 16 * k);
}

// ---------- wrappers (registered by name, looked up before the table) ----------
typedef struct { const char *name; void *fn; } vkw_ent;
#define VKW(name, ret, ...)                                                                                                         \
    static ret vw_##name(__VA_ARGS__) __attribute__((used));                                                                       \
    extern const char vw_##name##_bs[];                                                                                             \
    __asm__(".text\n.p2align 2\n.globl vw_" #name "_bs\n.hidden vw_" #name "_bs\nvw_" #name "_bs:\n    adrp x16, vw_" #name "\n    add x16, x16, :lo12:vw_" #name "\n    b dm_bigstack_enter\n"); \
    __attribute__((used, section("swvkw"))) static const vkw_ent ve_##name = {#name, (void *)vw_##name##_bs};                     \
    static ret vw_##name(__VA_ARGS__)
// A wrapper that calls nothing (a debug name or label): it runs on the game's stack
#define VKW_LIGHT(name, ret, ...)                                                                                                   \
    static ret vw_##name(__VA_ARGS__);                                                                                              \
    __attribute__((used, section("swvkw"))) static const vkw_ent ve_##name = {#name, (void *)vw_##name};                           \
    static ret vw_##name(__VA_ARGS__)
extern const vkw_ent __start_swvkw[], __stop_swvkw[];

// The wrapper of a name; a KHR name has its core name's (vkQueueSubmit2KHR is vkQueueSubmit2)
static void *wrapper_of(const char *name) {
    for (const vkw_ent *e = __start_swvkw; e < __stop_swvkw; e++) if (!strcmp(e->name, name)) return e->fn;
    size_t n = strlen(name);
    if (n > 3 && !strcmp(name + n - 3, "KHR"))
        for (const vkw_ent *e = __start_swvkw; e < __stop_swvkw; e++) if (!strncmp(e->name, name, n - 3) && !e->name[n - 3]) return e->fn;
    return NULL;
}
// What vkGetInstanceProcAddr and vkGetDeviceProcAddr hand out: NULL for a function the driver has none of (The Forge tests extensions by these pointers)
static int loader_ready(void);
static PFN_vkVoidFunction proc_for(const char *name) {
    if (!name || !loader_ready()) return NULL;
    void *w = wrapper_of(name);
    if (w) return (PFN_vkVoidFunction)w;
    return driver_alias(name) ? (PFN_vkVoidFunction)slot_stub(name) : NULL;
}

static void alloc_note(const VkAllocationCallbacks *a, const char *fn) {
    static atomic_int said;
    if (a && !atomic_exchange(&said, 1)) VGLOG("%s: the game's allocation callbacks are dropped here and in every later call (the driver allocates for itself)", fn);
}
static int is_debug_ext(const char *n) {
    return strstr(n, "debug") || !strcmp(n, "VK_EXT_validation_features") || !strcmp(n, "VK_EXT_validation_flags") || !strcmp(n, "VK_EXT_layer_settings");
}
static int ext_in(const VkExtensionProperties *l, uint32_t n, const char *name) {
    for (uint32_t i = 0; i < n; i++) if (!strcmp(l[i].extensionName, name)) return 1;
    return 0;
}
static int name_in(const char *const *l, uint32_t n, const char *name) {
    for (uint32_t i = 0; i < n; i++) if (!strcmp(l[i], name)) return 1;
    return 0;
}
static VkResult hand_out(const VkExtensionProperties *l, uint32_t m, uint32_t *n, VkExtensionProperties *p) {
    if (!p) { *n = m; return VK_SUCCESS; }
    uint32_t k = *n < m ? *n : m;
    memcpy(p, l, k * sizeof *l); *n = k;
    return k < m ? VK_INCOMPLETE : VK_SUCCESS;
}
static void ext_add(VkExtensionProperties *l, uint32_t *m, const char *name, uint32_t spec) {
    if (ext_in(l, *m, name)) return;
    snprintf(l[*m].extensionName, sizeof l[*m].extensionName, "%s", name); l[*m].specVersion = spec; (*m)++;
}

// ---------- the loader ----------
static int loader_ready(void) {
    static int state;   // 0 not tried, 1 ready, -1 no driver
    if (!state) {
        gipa = vk_loader_gipa();
        if (gipa) {
            x_vkCreateInstance = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
            x_vkEnumerateInstanceExtensionProperties = (PFN_vkEnumerateInstanceExtensionProperties)gipa(NULL, "vkEnumerateInstanceExtensionProperties");
        }
        state = gipa && x_vkCreateInstance && x_vkEnumerateInstanceExtensionProperties ? 1 : -1;
        if (state > 0) VGLOG("the game's Vulkan calls go to the device's driver");
        else VGRED("no Vulkan driver: the game's vk* imports stay unimplemented");
    }
    return state > 0;
}
// hle.c resolve_import asks here for a vk* name the game imports, before it makes an unimplemented stub. Only in a port the porter marked as a Vulkan game (DM_VK_GUEST=1
// in env.txt, pipeline.py vk_guest): in any other game every vk* import keeps its unimplemented stub, so an NVN or GL game that probes Vulkan never gets a driver instance
// Nothing is loaded here: a game that imports a Vulkan name and never calls it (SDL's vkGetInstanceProcAddr in an NVN or GL game) runs as before; the driver
// is loaded by the game's first vkEnumerateInstance*, vkCreateInstance or vk*ProcAddr call (loader_ready), and the slots point at vk_missing until the instance exists
void *dm_vk_import(const char *name) {
    if (!name || name[0] != 'v' || name[1] != 'k' || name[2] < 'A' || name[2] > 'Z') return NULL;
    static int guest = -1;
    if (guest < 0) { const char *e = getenv("DM_VK_GUEST"); guest = e && e[0] == '1'; }
    if (!guest) return NULL;
    if (!strcmp(name, "vkCreateInstance")) setenv("DM_VK_GUEST_ACTIVE", "1", 1);   // a game that renders with Vulkan: gfx_vk_shader.c needs no shader bundle for it
    void *w = wrapper_of(name);
    return w ? w : slot_stub(name);
}

VKW(vkGetInstanceProcAddr, PFN_vkVoidFunction, VkInstance i, const char *name) { (void)i; return proc_for(name); }
VKW(vkGetDeviceProcAddr, PFN_vkVoidFunction, VkDevice d, const char *name) { (void)d; return proc_for(name); }

// ---------- instance ----------
static int instance_drops(VkStructureType s) {
    return s == VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT || s == VK_STRUCTURE_TYPE_DEBUG_REPORT_CALLBACK_CREATE_INFO_EXT ||
           s == VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT || s == VK_STRUCTURE_TYPE_VALIDATION_FLAGS_EXT || s == VK_STRUCTURE_TYPE_LAYER_SETTINGS_CREATE_INFO_EXT;
}
typedef struct { const void **field; const void *old; } relink_t;
// Takes the structures drops() names out of the chain at *head (a copy's pNext): the game's own links it changes are kept in undo, to be put back after the call
static int chain_skip(const void **head, int (*drops)(VkStructureType), relink_t *undo, int max) {
    int nu = 0; const void **link = head;
    while (*link) {
        const VkBaseInStructure *n = *link;
        if (!drops(n->sType)) { link = (const void **)&((VkBaseInStructure *)n)->pNext; continue; }
        if (link != head) { if (nu == max) break; undo[nu].field = link; undo[nu].old = *link; nu++; }
        *link = n->pNext;
        VGLOG("structure %d left out of the create info (a debug or validation one)", (int)n->sType);
    }
    return nu;
}
static void chain_restore(relink_t *undo, int nu) { while (nu--) *undo[nu].field = undo[nu].old; }

VKW(vkCreateInstance, VkResult, const VkInstanceCreateInfo *ci, const VkAllocationCallbacks *a, VkInstance *out) {
    if (!loader_ready()) return VK_ERROR_INITIALIZATION_FAILED;
    uint64_t fp = fpcr_enter(); alloc_note(a, "vkCreateInstance");
    VkInstanceCreateInfo c = *ci;
    if (c.enabledLayerCount) VGLOG("vkCreateInstance: %u layers left out", c.enabledLayerCount);
    c.enabledLayerCount = 0; c.ppEnabledLayerNames = NULL;
    VkApplicationInfo app = ci->pApplicationInfo ? *ci->pApplicationInfo : (VkApplicationInfo){VK_STRUCTURE_TYPE_APPLICATION_INFO};
    if (app.apiVersion < VK_API_VERSION_1_1) app.apiVersion = VK_API_VERSION_1_1;   // vkGetPhysicalDeviceFeatures2 and the 1.1 structures the device create uses
    c.pApplicationInfo = &app;
    uint32_t nd = 0; x_vkEnumerateInstanceExtensionProperties(NULL, &nd, NULL);
    VkExtensionProperties *dx = calloc(nd + 1, sizeof *dx); x_vkEnumerateInstanceExtensionProperties(NULL, &nd, dx);
    const char **ext = calloc(ci->enabledExtensionCount + 1, sizeof *ext); uint32_t ne = 0;
    for (uint32_t i = 0; i < ci->enabledExtensionCount; i++) {
        const char *e = ci->ppEnabledExtensionNames[i];
        if (ext_in(dx, nd, e) && !is_debug_ext(e) && !name_in(ext, ne, e)) ext[ne++] = e;
        else if (strcmp(e, "VK_NN_vi_surface")) VGLOG("instance extension %s left out", e);   // the window is made here
    }
    c.enabledExtensionCount = ne; c.ppEnabledExtensionNames = ext;
    relink_t undo[8]; int nu = chain_skip(&c.pNext, instance_drops, undo, 8);
    VkResult r = x_vkCreateInstance(&c, NULL, out);
    chain_restore(undo, nu);
    free(ext); free(dx);
    if (r == VK_SUCCESS) {
        g_inst = *out;
#define LOAD_INST(n) x_##n = (PFN_##n)inst_fn(#n);
        INST_FNS(LOAD_INST)
        slots_refill();
        VGLOG("instance made (API %u.%u, %u extensions)", VK_API_VERSION_MAJOR(app.apiVersion), VK_API_VERSION_MINOR(app.apiVersion), ne);
    } else VGLOG("vkCreateInstance failed: %d", r);
    fpcr_leave(fp);
    return r;
}
VKW(vkDestroyInstance, void, VkInstance i, const VkAllocationCallbacks *a) {
    (void)a;
    if (x_vkDestroyInstance) x_vkDestroyInstance(i, NULL);
    if (i == g_inst) g_inst = NULL;
}
VKW(vkEnumerateInstanceVersion, VkResult, uint32_t *v) {
    PFN_vkEnumerateInstanceVersion f = loader_ready() ? (PFN_vkEnumerateInstanceVersion)gipa(NULL, "vkEnumerateInstanceVersion") : NULL;
    if (f) return f(v);
    *v = VK_API_VERSION_1_0; return VK_SUCCESS;   // a 1.0 loader has no such function
}
VKW(vkEnumerateInstanceExtensionProperties, VkResult, const char *layer, uint32_t *n, VkExtensionProperties *p) {
    if (!loader_ready()) { *n = 0; return VK_ERROR_INITIALIZATION_FAILED; }
    if (layer) { *n = 0; return VK_ERROR_LAYER_NOT_PRESENT; }
    uint32_t nd = 0; x_vkEnumerateInstanceExtensionProperties(NULL, &nd, NULL);
    VkExtensionProperties *l = calloc(nd + 4, sizeof *l); x_vkEnumerateInstanceExtensionProperties(NULL, &nd, l);
    uint32_t m = 0;
    for (uint32_t i = 0; i < nd; i++) if (!is_debug_ext(l[i].extensionName)) l[m++] = l[i];
    ext_add(l, &m, "VK_KHR_surface", 25); ext_add(l, &m, "VK_NN_vi_surface", 1);
    // The debug extensions are answered here (vkCreateInstance leaves them out, the wrappers below make their objects): Defold's Switch build (Perky Little Things)
    // always asks for VK_EXT_debug_report and gives up on Vulkan before vkCreateInstance when the list lacks it
    ext_add(l, &m, "VK_EXT_debug_report", 10); ext_add(l, &m, "VK_EXT_debug_utils", 2);
    VkResult r = hand_out(l, m, n, p); free(l);
    return r;
}
VKW_LIGHT(vkEnumerateInstanceLayerProperties, VkResult, uint32_t *n, VkLayerProperties *p) { (void)p; *n = 0; return VK_SUCCESS; }
VKW_LIGHT(vkEnumerateDeviceLayerProperties, VkResult, VkPhysicalDevice pd, uint32_t *n, VkLayerProperties *p) { (void)pd; (void)p; *n = 0; return VK_SUCCESS; }
VKW(vkEnumerateDeviceExtensionProperties, VkResult, VkPhysicalDevice pd, const char *layer, uint32_t *n, VkExtensionProperties *p) {
    if (layer) { *n = 0; return VK_ERROR_LAYER_NOT_PRESENT; }
    uint32_t nd = 0; x_vkEnumerateDeviceExtensionProperties(pd, NULL, &nd, NULL);
    VkExtensionProperties *l = calloc(nd + 1, sizeof *l); x_vkEnumerateDeviceExtensionProperties(pd, NULL, &nd, l);
    uint32_t m = 0;
    for (uint32_t i = 0; i < nd; i++) if (!is_debug_ext(l[i].extensionName)) l[m++] = l[i];
    ext_add(l, &m, "VK_KHR_swapchain", 70);
    // At most DEV_EXT_MAX: the Switch's driver lists far fewer device extensions than Turnip, and games size fixed arrays by that (Defold's Switch build, Perky
    // Little Things, asserts fewer than 128 in GetPhysicalDevices). Kept in order of rank: KHR, then EXT, then vendor extensions, which a Switch game cannot know
    enum { DEV_EXT_MAX = 127 };
    if (m > DEV_EXT_MAX) {
        VkExtensionProperties *k = calloc(m, sizeof *k); uint32_t q = 0;
        for (int r = 0; r < 3; r++)
            for (uint32_t i = 0; i < m; i++) {
                const char *e = l[i].extensionName; int r0 = !strncmp(e, "VK_KHR_", 7) ? 0 : !strncmp(e, "VK_EXT_", 7) ? 1 : 2;
                if (r0 == r && q < DEV_EXT_MAX) k[q++] = l[i];
            }
        static atomic_int said; if (!atomic_exchange(&said, 1)) VGLOG("vkEnumerateDeviceExtensionProperties: %u device extensions, %u handed out (KHR, then EXT, then vendor ones)", m, q);
        memcpy(l, k, q * sizeof *k); m = q; free(k);
    }
    VkResult r = hand_out(l, m, n, p); free(l);
    return r;
}

// ---------- debug extensions: nothing reaches the driver ----------
static void *fake_handle(void) { static atomic_uintptr_t n; return (void *)(0x10000 + 16 * atomic_fetch_add(&n, 1)); }
VKW_LIGHT(vkCreateDebugUtilsMessengerEXT, VkResult, VkInstance i, const void *ci, const VkAllocationCallbacks *a, VkDebugUtilsMessengerEXT *out) { (void)i; (void)ci; (void)a; *out = (VkDebugUtilsMessengerEXT)fake_handle(); return VK_SUCCESS; }
VKW_LIGHT(vkDestroyDebugUtilsMessengerEXT, void, VkInstance i, VkDebugUtilsMessengerEXT m, const VkAllocationCallbacks *a) { (void)i; (void)m; (void)a; }
VKW_LIGHT(vkSubmitDebugUtilsMessageEXT, void, VkInstance i, uint32_t s, uint32_t t, const void *d) { (void)i; (void)s; (void)t; (void)d; }
VKW_LIGHT(vkSetDebugUtilsObjectNameEXT, VkResult, VkDevice d, const void *info) { (void)d; (void)info; return VK_SUCCESS; }
VKW_LIGHT(vkSetDebugUtilsObjectTagEXT, VkResult, VkDevice d, const void *info) { (void)d; (void)info; return VK_SUCCESS; }
VKW_LIGHT(vkCmdBeginDebugUtilsLabelEXT, void, VkCommandBuffer cb, const void *l) { (void)cb; (void)l; }
VKW_LIGHT(vkCmdEndDebugUtilsLabelEXT, void, VkCommandBuffer cb) { (void)cb; }
VKW_LIGHT(vkCmdInsertDebugUtilsLabelEXT, void, VkCommandBuffer cb, const void *l) { (void)cb; (void)l; }
VKW_LIGHT(vkQueueBeginDebugUtilsLabelEXT, void, VkQueue q, const void *l) { (void)q; (void)l; }
VKW_LIGHT(vkQueueEndDebugUtilsLabelEXT, void, VkQueue q) { (void)q; }
VKW_LIGHT(vkQueueInsertDebugUtilsLabelEXT, void, VkQueue q, const void *l) { (void)q; (void)l; }
VKW_LIGHT(vkCreateDebugReportCallbackEXT, VkResult, VkInstance i, const void *ci, const VkAllocationCallbacks *a, VkDebugReportCallbackEXT *out) { (void)i; (void)ci; (void)a; *out = (VkDebugReportCallbackEXT)fake_handle(); return VK_SUCCESS; }
VKW_LIGHT(vkDestroyDebugReportCallbackEXT, void, VkInstance i, VkDebugReportCallbackEXT c, const VkAllocationCallbacks *a) { (void)i; (void)c; (void)a; }
VKW_LIGHT(vkDebugReportMessageEXT, void, VkInstance i, VkDebugReportFlagsEXT f, VkDebugReportObjectTypeEXT t, uint64_t o, size_t l, int32_t c, const char *p, const char *m) { (void)i; (void)f; (void)t; (void)o; (void)l; (void)c; (void)p; (void)m; }
VKW_LIGHT(vkDebugMarkerSetObjectNameEXT, VkResult, VkDevice d, const void *info) { (void)d; (void)info; return VK_SUCCESS; }
VKW_LIGHT(vkDebugMarkerSetObjectTagEXT, VkResult, VkDevice d, const void *info) { (void)d; (void)info; return VK_SUCCESS; }
VKW_LIGHT(vkCmdDebugMarkerBeginEXT, void, VkCommandBuffer cb, const void *m) { (void)cb; (void)m; }
VKW_LIGHT(vkCmdDebugMarkerEndEXT, void, VkCommandBuffer cb) { (void)cb; }
VKW_LIGHT(vkCmdDebugMarkerInsertEXT, void, VkCommandBuffer cb, const void *m) { (void)cb; (void)m; }

// ---------- the window (VK_NN_vi_surface) ----------
static void screen_size(uint32_t *w, uint32_t *h) { int con = dm_opmode() == 1; *w = con ? 1920 : 1280; *h = con ? 1080 : 720; }
static void fill_caps(VkSurfaceCapabilitiesKHR *c) {
    uint32_t w, h; screen_size(&w, &h);
    memset(c, 0, sizeof *c);
    c->minImageCount = 2; c->maxImageCount = 4;
    c->currentExtent = c->minImageExtent = c->maxImageExtent = (VkExtent2D){w, h};
    c->maxImageArrayLayers = 1;
    c->supportedTransforms = c->currentTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
    c->supportedCompositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    c->supportedUsageFlags = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
}
// R8G8B8A8 first: its frames are copied to the screen's buffer, a B8G8R8A8 one is blitted (converted)
static const VkFormat surf_fmts[] = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB, VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB};
#define NSURF_FMT (uint32_t)(sizeof surf_fmts / sizeof *surf_fmts)

VKW_LIGHT(vkCreateViSurfaceNN, VkResult, VkInstance i, const void *ci, const VkAllocationCallbacks *a, VkSurfaceKHR *out) {
    (void)i; (void)ci; (void)a; *out = (VkSurfaceKHR)fake_handle(); return VK_SUCCESS;
}
VKW_LIGHT(vkDestroySurfaceKHR, void, VkInstance i, VkSurfaceKHR s, const VkAllocationCallbacks *a) { (void)i; (void)s; (void)a; }
// Only a graphics family shows the window: Turnip's other family runs no commands, and a game that picks it to present would submit there
VKW(vkGetPhysicalDeviceSurfaceSupportKHR, VkResult, VkPhysicalDevice pd, uint32_t fam, VkSurfaceKHR s, VkBool32 *ok) {
    (void)s; uint32_t n = 0; x_vkGetPhysicalDeviceQueueFamilyProperties(pd, &n, NULL);
    VkQueueFamilyProperties *f = calloc(n + 1, sizeof *f); x_vkGetPhysicalDeviceQueueFamilyProperties(pd, &n, f);
    *ok = fam < n && (f[fam].queueFlags & VK_QUEUE_GRAPHICS_BIT); free(f);
    return VK_SUCCESS;
}
VKW_LIGHT(vkGetPhysicalDeviceSurfaceCapabilitiesKHR, VkResult, VkPhysicalDevice pd, VkSurfaceKHR s, VkSurfaceCapabilitiesKHR *c) { (void)pd; (void)s; fill_caps(c); return VK_SUCCESS; }
VKW_LIGHT(vkGetPhysicalDeviceSurfaceCapabilities2KHR, VkResult, VkPhysicalDevice pd, const void *info, VkSurfaceCapabilities2KHR *c) { (void)pd; (void)info; fill_caps(&c->surfaceCapabilities); return VK_SUCCESS; }
VKW_LIGHT(vkGetPhysicalDeviceSurfaceFormatsKHR, VkResult, VkPhysicalDevice pd, VkSurfaceKHR s, uint32_t *n, VkSurfaceFormatKHR *p) {
    (void)pd; (void)s;
    if (!p) { *n = NSURF_FMT; return VK_SUCCESS; }
    uint32_t k = *n < NSURF_FMT ? *n : NSURF_FMT;
    for (uint32_t i = 0; i < k; i++) p[i] = (VkSurfaceFormatKHR){surf_fmts[i], VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
    *n = k; return k < NSURF_FMT ? VK_INCOMPLETE : VK_SUCCESS;
}
VKW_LIGHT(vkGetPhysicalDeviceSurfaceFormats2KHR, VkResult, VkPhysicalDevice pd, const void *info, uint32_t *n, VkSurfaceFormat2KHR *p) {
    (void)pd; (void)info;
    if (!p) { *n = NSURF_FMT; return VK_SUCCESS; }
    uint32_t k = *n < NSURF_FMT ? *n : NSURF_FMT;
    for (uint32_t i = 0; i < k; i++) p[i].surfaceFormat = (VkSurfaceFormatKHR){surf_fmts[i], VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
    *n = k; return k < NSURF_FMT ? VK_INCOMPLETE : VK_SUCCESS;
}
VKW_LIGHT(vkGetPhysicalDeviceSurfacePresentModesKHR, VkResult, VkPhysicalDevice pd, VkSurfaceKHR s, uint32_t *n, VkPresentModeKHR *p) {
    (void)pd; (void)s;
    if (!p) { *n = 1; return VK_SUCCESS; }
    if (!*n) return VK_INCOMPLETE;
    p[0] = VK_PRESENT_MODE_FIFO_KHR; *n = 1; return VK_SUCCESS;   // the host paces the screen (gfx_vk_present.c)
}
VKW_LIGHT(vkGetPhysicalDevicePresentRectanglesKHR, VkResult, VkPhysicalDevice pd, VkSurfaceKHR s, uint32_t *n, VkRect2D *p) {
    (void)pd; (void)s;
    if (!p) { *n = 1; return VK_SUCCESS; }
    if (!*n) return VK_INCOMPLETE;
    uint32_t w, h; screen_size(&w, &h); p[0] = (VkRect2D){{0, 0}, {w, h}}; *n = 1; return VK_SUCCESS;
}

// ---------- device ----------
// The feature structures a device create can chain, by size: their members from offset 16 on are all VkBool32
static const struct { VkStructureType s; uint32_t size; } feat_structs[] = {
    {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, sizeof(VkPhysicalDeviceVulkan11Features)},
    {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, sizeof(VkPhysicalDeviceVulkan12Features)},
    {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, sizeof(VkPhysicalDeviceVulkan13Features)},
    {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES, sizeof(VkPhysicalDeviceDescriptorIndexingFeatures)},
    {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES, sizeof(VkPhysicalDevice16BitStorageFeatures)},
    {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_8BIT_STORAGE_FEATURES, sizeof(VkPhysicalDevice8BitStorageFeatures)},
    {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES, sizeof(VkPhysicalDeviceShaderFloat16Int8Features)},
    {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES, sizeof(VkPhysicalDeviceBufferDeviceAddressFeatures)},
    {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES, sizeof(VkPhysicalDeviceTimelineSemaphoreFeatures)},
    {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SCALAR_BLOCK_LAYOUT_FEATURES, sizeof(VkPhysicalDeviceScalarBlockLayoutFeatures)},
    {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_QUERY_RESET_FEATURES, sizeof(VkPhysicalDeviceHostQueryResetFeatures)},
    {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLER_YCBCR_CONVERSION_FEATURES, sizeof(VkPhysicalDeviceSamplerYcbcrConversionFeatures)},
    {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES, sizeof(VkPhysicalDeviceMultiviewFeatures)},
    {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES, sizeof(VkPhysicalDeviceShaderDrawParametersFeatures)},
    {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VARIABLE_POINTERS_FEATURES, sizeof(VkPhysicalDeviceVariablePointersFeatures)},
    {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGELESS_FRAMEBUFFER_FEATURES, sizeof(VkPhysicalDeviceImagelessFramebufferFeatures)},
    {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_UNIFORM_BUFFER_STANDARD_LAYOUT_FEATURES, sizeof(VkPhysicalDeviceUniformBufferStandardLayoutFeatures)},
    {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SEPARATE_DEPTH_STENCIL_LAYOUTS_FEATURES, sizeof(VkPhysicalDeviceSeparateDepthStencilLayoutsFeatures)},
    {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_SUBGROUP_EXTENDED_TYPES_FEATURES, sizeof(VkPhysicalDeviceShaderSubgroupExtendedTypesFeatures)},
    {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_ATOMIC_INT64_FEATURES, sizeof(VkPhysicalDeviceShaderAtomicInt64Features)},
    {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_MEMORY_MODEL_FEATURES, sizeof(VkPhysicalDeviceVulkanMemoryModelFeatures)},
    {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES, sizeof(VkPhysicalDeviceDynamicRenderingFeatures)},
    {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES, sizeof(VkPhysicalDeviceSynchronization2Features)},
    {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT, sizeof(VkPhysicalDeviceExtendedDynamicStateFeaturesEXT)},
};
// Clears what the game asks for and the driver has not; the number cleared
static int mask_bools(void *want, const void *have, size_t from, size_t size) {
    VkBool32 *w = (VkBool32 *)((char *)want + from); const VkBool32 *h = (const VkBool32 *)((const char *)have + from); int n = 0;
    for (size_t i = 0; i < (size - from) / sizeof(VkBool32); i++) if (w[i] && !h[i]) { w[i] = VK_FALSE; n++; }
    return n;
}
static void mask_chain(VkPhysicalDevice pd, const void *chain) {
    for (VkBaseOutStructure *p = (VkBaseOutStructure *)chain; p; p = p->pNext) {
        if (p->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2) {
            VkPhysicalDeviceFeatures have; x_vkGetPhysicalDeviceFeatures(pd, &have);
            int n = mask_bools(&((VkPhysicalDeviceFeatures2 *)p)->features, &have, 0, sizeof have);
            if (n) VGLOG("device create: %d features the driver lacks left out (VkPhysicalDeviceFeatures2)", n);
            continue;
        }
        uint32_t size = 0;
        for (size_t i = 0; i < sizeof feat_structs / sizeof *feat_structs; i++) if (feat_structs[i].s == p->sType) size = feat_structs[i].size;
        if (!size) { VGLOG("device create: structure %d passed as it is", (int)p->sType); continue; }
        _Alignas(8) uint8_t have[512] = {0};
        ((VkBaseOutStructure *)have)->sType = p->sType;
        VkPhysicalDeviceFeatures2 q = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, have};
        x_vkGetPhysicalDeviceFeatures2(pd, &q);
        int n = mask_bools(p, have, 16, size);
        if (n) VGLOG("device create: %d features the driver lacks left out (structure %d)", n, (int)p->sType);
    }
}
// Extensions a present needs (the screen's buffer imported as an image), added when the driver has them; VK_KHR_swapchain for the PRESENT_SRC layout the game uses
static const char *const dev_wants[] = {
    "VK_ANDROID_external_memory_android_hardware_buffer", "VK_EXT_queue_family_foreign", "VK_KHR_external_memory", "VK_KHR_dedicated_allocation",
    "VK_KHR_get_memory_requirements2", "VK_KHR_sampler_ycbcr_conversion", "VK_KHR_maintenance1", "VK_KHR_bind_memory2", "VK_KHR_image_format_list",
    "VK_KHR_swapchain"};
#define NWANT (uint32_t)(sizeof dev_wants / sizeof *dev_wants)

typedef struct { VkQueue q; uint32_t fam; pthread_mutex_t mu; } vq_t;
static vq_t g_q[16], g_q_spill = {NULL, UINT32_MAX, PTHREAD_MUTEX_INITIALIZER};
static int g_nq;
static pthread_mutex_t q_mu = PTHREAD_MUTEX_INITIALIZER;
// A queue's lock (the driver's queue calls need the caller to serialize them; the game submits from several threads); fam UINT32_MAX: not known here
static vq_t *queue_of(VkQueue q, uint32_t fam) {
    vq_t *e = NULL;
    pthread_mutex_lock(&q_mu);
    for (int i = 0; i < g_nq; i++) if (g_q[i].q == q) { e = &g_q[i]; break; }
    if (!e && g_nq < 16) { e = &g_q[g_nq++]; e->q = q; e->fam = UINT32_MAX; pthread_mutex_init(&e->mu, NULL); }
    if (e && e->fam == UINT32_MAX) e->fam = fam;
    pthread_mutex_unlock(&q_mu);
    if (!e) { VGRED("more than 16 queues: the rest share one lock"); e = &g_q_spill; }
    return e;
}

typedef struct vframe vframe_t;
static void frames_drop(void);

VKW(vkCreateDevice, VkResult, VkPhysicalDevice pd, const VkDeviceCreateInfo *ci, const VkAllocationCallbacks *a, VkDevice *out) {
    uint64_t fp = fpcr_enter(); alloc_note(a, "vkCreateDevice");
    VkDeviceCreateInfo c = *ci;
    c.enabledLayerCount = 0; c.ppEnabledLayerNames = NULL;
    uint32_t nd = 0; x_vkEnumerateDeviceExtensionProperties(pd, NULL, &nd, NULL);
    VkExtensionProperties *dx = calloc(nd + 1, sizeof *dx); x_vkEnumerateDeviceExtensionProperties(pd, NULL, &nd, dx);
    const char **ext = calloc(ci->enabledExtensionCount + NWANT + 1, sizeof *ext); uint32_t ne = 0;
    for (uint32_t i = 0; i < ci->enabledExtensionCount; i++) {
        const char *e = ci->ppEnabledExtensionNames[i];
        if (ext_in(dx, nd, e) && !is_debug_ext(e) && !name_in(ext, ne, e)) ext[ne++] = e;
        else VGLOG("device extension %s left out", e);
    }
    for (uint32_t i = 0; i < NWANT; i++) if (ext_in(dx, nd, dev_wants[i]) && !name_in(ext, ne, dev_wants[i])) ext[ne++] = dev_wants[i];
    c.enabledExtensionCount = ne; c.ppEnabledExtensionNames = ext;
    has_fmt_list = name_in(ext, ne, "VK_KHR_image_format_list");
    has_foreign = name_in(ext, ne, "VK_EXT_queue_family_foreign");
    if (!name_in(ext, ne, "VK_ANDROID_external_memory_android_hardware_buffer")) VGRED("the driver cannot import an AHardwareBuffer: nothing the game draws can be shown");
    uint32_t nf = 0; x_vkGetPhysicalDeviceQueueFamilyProperties(pd, &nf, NULL);
    VkQueueFamilyProperties *fam = calloc(nf + 1, sizeof *fam); x_vkGetPhysicalDeviceQueueFamilyProperties(pd, &nf, fam);
    VkDeviceQueueCreateInfo *qc = calloc(ci->queueCreateInfoCount + 1, sizeof *qc);
    for (uint32_t i = 0; i < ci->queueCreateInfoCount; i++) {
        qc[i] = ci->pQueueCreateInfos[i];
        uint32_t f = qc[i].queueFamilyIndex;
        if (f < nf && qc[i].queueCount > fam[f].queueCount) { VGLOG("device create: family %u has %u queues, not %u", f, fam[f].queueCount, qc[i].queueCount); qc[i].queueCount = fam[f].queueCount; }
    }
    c.pQueueCreateInfos = qc;
    VkPhysicalDeviceFeatures ef;
    if (ci->pEnabledFeatures) {
        VkPhysicalDeviceFeatures have; x_vkGetPhysicalDeviceFeatures(pd, &have);
        ef = *ci->pEnabledFeatures;
        int n = mask_bools(&ef, &have, 0, sizeof ef);
        if (n) VGLOG("device create: %d features the driver lacks left out", n);
        c.pEnabledFeatures = &ef;
    }
    mask_chain(pd, ci->pNext);
    VkResult r = x_vkCreateDevice(pd, &c, NULL, out);
    if (r == VK_SUCCESS) {
        VkDevice d = *out;
        g_pd = pd; g_dev = d; g_ndev++;
#define LOAD_DEV(n) x_##n = (PFN_##n)dev_fn(d, #n);
#define LOAD_OBJ(T) x_vkCreate##T = (PFN_vkCreate##T)dev_fn(d, "vkCreate" #T); x_vkDestroy##T = (PFN_vkDestroy##T)dev_fn(d, "vkDestroy" #T);
        DEV_FNS(LOAD_DEV)
        PLAIN_OBJS(LOAD_OBJ)
        x_vkGetPhysicalDeviceMemoryProperties(pd, &g_mem);
        g_nfam = nf < 16 ? nf : 16;
        for (uint32_t i = 0; i < g_nfam; i++) g_fam_flags[i] = fam[i].queueFlags;
        slots_refill();
        VGLOG("device made: %u extensions, %u queue families asked for", ne, ci->queueCreateInfoCount);
        for (uint32_t i = 0; i < ne; i++) VGLOG("  device extension %s", ext[i]);
    } else VGLOG("vkCreateDevice failed: %d", r);
    free(qc); free(fam); free(ext); free(dx);
    fpcr_leave(fp);
    return r;
}
VKW(vkDestroyDevice, void, VkDevice d, const VkAllocationCallbacks *a) {
    (void)a;
    if (d == g_dev) frames_drop();
    x_vkDestroyDevice(d, NULL);
    g_ndev--;
    if (d == g_dev) g_dev = NULL;
    pthread_mutex_lock(&q_mu); g_nq = 0; pthread_mutex_unlock(&q_mu);
}
VKW(vkGetDeviceQueue, void, VkDevice d, uint32_t fam, uint32_t idx, VkQueue *q) {
    x_vkGetDeviceQueue(d, fam, idx, q);
    if (*q) queue_of(*q, fam);
}
VKW(vkGetDeviceQueue2, void, VkDevice d, const VkDeviceQueueInfo2 *info, VkQueue *q) {
    x_vkGetDeviceQueue2(d, info, q);
    if (*q) queue_of(*q, info->queueFamilyIndex);
}

// ---------- queues ----------
static void submit_failed(const char *fn, VkResult r) { VGRED("%s failed: %d (later failures are not logged)", fn, r); }
VKW(vkQueueSubmit, VkResult, VkQueue q, uint32_t n, const VkSubmitInfo *s, VkFence f) {
    vq_t *e = queue_of(q, UINT32_MAX);
    pthread_mutex_lock(&e->mu); VkResult r = x_vkQueueSubmit(q, n, s, f); pthread_mutex_unlock(&e->mu);
    if (r < 0) submit_failed("vkQueueSubmit", r);
    return r;
}
VKW(vkQueueSubmit2, VkResult, VkQueue q, uint32_t n, const VkSubmitInfo2 *s, VkFence f) {
    if (!x_vkQueueSubmit2) return VK_ERROR_EXTENSION_NOT_PRESENT;
    vq_t *e = queue_of(q, UINT32_MAX);
    pthread_mutex_lock(&e->mu); VkResult r = x_vkQueueSubmit2(q, n, s, f); pthread_mutex_unlock(&e->mu);
    if (r < 0) submit_failed("vkQueueSubmit2", r);
    return r;
}
VKW(vkQueueBindSparse, VkResult, VkQueue q, uint32_t n, const VkBindSparseInfo *b, VkFence f) {
    vq_t *e = queue_of(q, UINT32_MAX);
    pthread_mutex_lock(&e->mu); VkResult r = x_vkQueueBindSparse(q, n, b, f); pthread_mutex_unlock(&e->mu);
    return r;
}
VKW(vkQueueWaitIdle, VkResult, VkQueue q) {
    vq_t *e = queue_of(q, UINT32_MAX);
    pthread_mutex_lock(&e->mu); VkResult r = x_vkQueueWaitIdle(q); pthread_mutex_unlock(&e->mu);
    return r;
}
VKW(vkDeviceWaitIdle, VkResult, VkDevice d) {
    pthread_mutex_lock(&q_mu); int n = g_nq; pthread_mutex_unlock(&q_mu);
    for (int i = 0; i < n; i++) pthread_mutex_lock(&g_q[i].mu);
    VkResult r = x_vkDeviceWaitIdle(d);
    for (int i = n; i--;) pthread_mutex_unlock(&g_q[i].mu);
    return r;
}

// ---------- command buffers ----------
// Every command buffer the game has, with its pool: vkResetCommandPool tells a command buffer from a pool by it
#define CBSET 16384
typedef struct { VkCommandBuffer cb; VkCommandPool pool; } cbent_t;
static cbent_t g_cbs[CBSET];
static int g_cb_live, g_cb_dead;
static pthread_mutex_t cb_mu = PTHREAD_MUTEX_INITIALIZER;
#define CB_DEAD ((VkCommandBuffer)(uintptr_t)1)
static uint32_t cb_hash(VkCommandBuffer cb) { return (uint32_t)(((uint64_t)(uintptr_t)cb * 0x9E3779B97F4A7C15ull) >> 50); }   // 14 bits
static void cb_put(VkCommandBuffer cb, VkCommandPool pool);
static void cb_rehash(void) {
    static cbent_t old[CBSET];
    memcpy(old, g_cbs, sizeof old); memset(g_cbs, 0, sizeof g_cbs); g_cb_live = g_cb_dead = 0;
    for (int i = 0; i < CBSET; i++) if (old[i].cb && old[i].cb != CB_DEAD) cb_put(old[i].cb, old[i].pool);
}
static void cb_put(VkCommandBuffer cb, VkCommandPool pool) {   // cb_mu held
    if (g_cb_live + g_cb_dead >= CBSET * 3 / 4) cb_rehash();
    if (g_cb_live >= CBSET * 3 / 4) { VGRED("more than %d command buffers: vkResetCommandPool no longer knows the later ones", CBSET * 3 / 4); return; }
    cbent_t *at = NULL; uint32_t h = cb_hash(cb);
    for (uint32_t i = 0; i < CBSET; i++) {
        cbent_t *e = &g_cbs[(h + i) & (CBSET - 1)];
        if (e->cb == cb) { e->pool = pool; return; }
        if (e->cb == CB_DEAD) { if (!at) at = e; continue; }
        if (!e->cb) { if (!at) at = e; break; }
    }
    if (!at) return;
    if (at->cb == CB_DEAD) g_cb_dead--;
    at->cb = cb; at->pool = pool; g_cb_live++;
}
static cbent_t *cb_find(VkCommandBuffer cb) {   // cb_mu held
    uint32_t h = cb_hash(cb);
    for (uint32_t i = 0; i < CBSET; i++) {
        cbent_t *e = &g_cbs[(h + i) & (CBSET - 1)];
        if (e->cb == cb) return e;
        if (!e->cb) return NULL;
    }
    return NULL;
}
static void cb_kill(cbent_t *e) { e->cb = CB_DEAD; e->pool = VK_NULL_HANDLE; g_cb_live--; g_cb_dead++; }

VKW(vkCreateCommandPool, VkResult, VkDevice d, const VkCommandPoolCreateInfo *ci, const VkAllocationCallbacks *a, VkCommandPool *out) {
    alloc_note(a, "vkCreateCommandPool");
    VkCommandPoolCreateInfo c = *ci;
    c.flags |= VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;   // a command buffer named in vkResetCommandPool is reset by itself
    return x_vkCreateCommandPool(d, &c, NULL, out);
}
VKW(vkDestroyCommandPool, void, VkDevice d, VkCommandPool pool, const VkAllocationCallbacks *a) {
    (void)a;
    if (pool) {
        pthread_mutex_lock(&cb_mu);
        for (int i = 0; i < CBSET; i++) if (g_cbs[i].cb && g_cbs[i].cb != CB_DEAD && g_cbs[i].pool == pool) cb_kill(&g_cbs[i]);
        pthread_mutex_unlock(&cb_mu);
    }
    x_vkDestroyCommandPool(d, pool, NULL);
}
VKW(vkAllocateCommandBuffers, VkResult, VkDevice d, const VkCommandBufferAllocateInfo *ai, VkCommandBuffer *out) {
    VkResult r = x_vkAllocateCommandBuffers(d, ai, out);
    if (r == VK_SUCCESS) {
        pthread_mutex_lock(&cb_mu);
        for (uint32_t i = 0; i < ai->commandBufferCount; i++) cb_put(out[i], ai->commandPool);
        pthread_mutex_unlock(&cb_mu);
    }
    return r;
}
VKW(vkFreeCommandBuffers, void, VkDevice d, VkCommandPool pool, uint32_t n, const VkCommandBuffer *cbs) {
    pthread_mutex_lock(&cb_mu);
    for (uint32_t i = 0; i < n; i++) { cbent_t *e = cbs[i] ? cb_find(cbs[i]) : NULL; if (e) cb_kill(e); }
    pthread_mutex_unlock(&cb_mu);
    x_vkFreeCommandBuffers(d, pool, n, cbs);
}
VKW(vkResetCommandPool, VkResult, VkDevice d, VkCommandPool pool, VkCommandPoolResetFlags fl) {
    VkCommandBuffer cb = (VkCommandBuffer)(void *)pool;
    pthread_mutex_lock(&cb_mu); int is_cb = cb && cb_find(cb); pthread_mutex_unlock(&cb_mu);
    if (is_cb) {
        static atomic_int said;
        if (atomic_fetch_add(&said, 1) < 3) VGLOG("vkResetCommandPool was given command buffer %p: that command buffer is reset", (void *)cb);
        return x_vkResetCommandBuffer(cb, (fl & VK_COMMAND_POOL_RESET_RELEASE_RESOURCES_BIT) ? VK_COMMAND_BUFFER_RESET_RELEASE_RESOURCES_BIT : 0);
    }
    return x_vkResetCommandPool(d, pool, fl);
}

// ---------- objects: the allocator is dropped ----------
#define OBJ_WRAP(T)                                                                                                                   \
    VKW(vkCreate##T, VkResult, VkDevice d, const Vk##T##CreateInfo *ci, const VkAllocationCallbacks *a, Vk##T *out) {                \
        alloc_note(a, "vkCreate" #T);                                                                                                 \
        return x_vkCreate##T ? x_vkCreate##T(d, ci, NULL, out) : VK_ERROR_EXTENSION_NOT_PRESENT;                                      \
    }                                                                                                                                 \
    VKW(vkDestroy##T, void, VkDevice d, Vk##T h, const VkAllocationCallbacks *a) { (void)a; if (x_vkDestroy##T) x_vkDestroy##T(d, h, NULL); }
PLAIN_OBJS(OBJ_WRAP)

VKW(vkCreateRenderPass2, VkResult, VkDevice d, const VkRenderPassCreateInfo2 *ci, const VkAllocationCallbacks *a, VkRenderPass *out) {
    alloc_note(a, "vkCreateRenderPass2");
    return x_vkCreateRenderPass2 ? x_vkCreateRenderPass2(d, ci, NULL, out) : VK_ERROR_EXTENSION_NOT_PRESENT;
}
VKW(vkAllocateMemory, VkResult, VkDevice d, const VkMemoryAllocateInfo *ai, const VkAllocationCallbacks *a, VkDeviceMemory *out) {
    alloc_note(a, "vkAllocateMemory");
    return x_vkAllocateMemory(d, ai, NULL, out);
}
VKW(vkFreeMemory, void, VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks *a) { (void)a; x_vkFreeMemory(d, m, NULL); }
VKW(vkCreateShaderModule, VkResult, VkDevice d, const VkShaderModuleCreateInfo *ci, const VkAllocationCallbacks *a, VkShaderModule *out) {
    alloc_note(a, "vkCreateShaderModule");
    uint64_t fp = fpcr_enter(); VkResult r = x_vkCreateShaderModule(d, ci, NULL, out); fpcr_leave(fp);
    return r;
}
VKW(vkDestroyShaderModule, void, VkDevice d, VkShaderModule m, const VkAllocationCallbacks *a) { (void)a; x_vkDestroyShaderModule(d, m, NULL); }
VKW(vkCreateGraphicsPipelines, VkResult, VkDevice d, VkPipelineCache c, uint32_t n, const VkGraphicsPipelineCreateInfo *ci, const VkAllocationCallbacks *a, VkPipeline *out) {
    alloc_note(a, "vkCreateGraphicsPipelines");
    uint64_t fp = fpcr_enter(); VkResult r = x_vkCreateGraphicsPipelines(d, c, n, ci, NULL, out); fpcr_leave(fp);
    if (r < 0) VGLOG("vkCreateGraphicsPipelines (%u) failed: %d", n, r);
    return r;
}
VKW(vkCreateComputePipelines, VkResult, VkDevice d, VkPipelineCache c, uint32_t n, const VkComputePipelineCreateInfo *ci, const VkAllocationCallbacks *a, VkPipeline *out) {
    alloc_note(a, "vkCreateComputePipelines");
    uint64_t fp = fpcr_enter(); VkResult r = x_vkCreateComputePipelines(d, c, n, ci, NULL, out); fpcr_leave(fp);
    if (r < 0) VGLOG("vkCreateComputePipelines (%u) failed: %d", n, r);
    return r;
}
VKW(vkDestroyPipeline, void, VkDevice d, VkPipeline p, const VkAllocationCallbacks *a) { (void)a; x_vkDestroyPipeline(d, p, NULL); }

// ---------- swapchain ----------
#define SC_MAX 4
typedef struct {
    VkDevice dev; uint32_t n, w, h, turn; VkFormat fmt, base;
    VkImage img[SC_MAX]; VkDeviceMemory mem[SC_MAX];
    uint64_t last_seq[SC_MAX];   // the present that copies image i out: the game may draw into it again once that copy is done
} vsc_t;

// The screen's buffers: a present copies the game's image into one, and the host shows it. Three, so the game draws the next frame while one is copied and one is shown
#define NFRAME 3
struct vframe {
    AHardwareBuffer *ahb; uint32_t w, h, fam;   // w x h: the buffer's size, at least 1920x1080
    uint32_t cw, ch;                   // the frame in it (the swapchain's size), shown cropped from the top-left corner
    VkImage img; VkDeviceMemory mem;   // the buffer on the game's device
    vkimg_t *vk;                       // the buffer on the host's (gfx_vk_present.c)
    VkCommandBuffer cb; VkFence fence;
    uint64_t ticket, seq; int busy;
};
static vframe_t g_frame[NFRAME];
static VkCommandPool g_blit_pool[16];
static pthread_mutex_t pw_mu = PTHREAD_MUTEX_INITIALIZER, present_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t pw_cv = PTHREAD_COND_INITIALIZER;
static int pw_ring[8]; static unsigned pw_head, pw_tail;
static uint64_t pw_seq, pw_done, pw_count;
static int pw_started;
static VkQueue g_present_q;

static VkFormat unorm_of(VkFormat f) {
    switch (f) {
    case VK_FORMAT_R8G8B8A8_SRGB: return VK_FORMAT_R8G8B8A8_UNORM;
    case VK_FORMAT_B8G8R8A8_SRGB: return VK_FORMAT_B8G8R8A8_UNORM;
    case VK_FORMAT_A8B8G8R8_SRGB_PACK32: return VK_FORMAT_A8B8G8R8_UNORM_PACK32;
    default: return f;
    }
}
static uint32_t mem_type(uint32_t bits, VkMemoryPropertyFlags want) {
    for (uint32_t i = 0; i < g_mem.memoryTypeCount; i++) if ((bits & (1u << i)) && (g_mem.memoryTypes[i].propertyFlags & want) == want) return i;
    for (uint32_t i = 0; i < 32; i++) if (bits & (1u << i)) return i;
    return 0;
}
static void pw_drain(void) {
    pthread_mutex_lock(&pw_mu);
    for (;;) { int busy = 0; for (int i = 0; i < NFRAME; i++) busy |= g_frame[i].busy; if (!busy) break; pthread_cond_wait(&pw_cv, &pw_mu); }
    pthread_mutex_unlock(&pw_mu);
}

VKW(vkCreateSwapchainKHR, VkResult, VkDevice d, const VkSwapchainCreateInfoKHR *ci, const VkAllocationCallbacks *a, VkSwapchainKHR *out) {
    alloc_note(a, "vkCreateSwapchainKHR");
    uint64_t fp = fpcr_enter();
    vsc_t *sc = calloc(1, sizeof *sc);
    uint32_t n = ci->minImageCount < 2 ? 2 : ci->minImageCount;
    sc->dev = d; sc->n = n > SC_MAX ? SC_MAX : n; sc->w = ci->imageExtent.width; sc->h = ci->imageExtent.height;
    sc->fmt = ci->imageFormat; sc->base = unorm_of(ci->imageFormat);
    VkImageUsageFlags use = ci->imageUsage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (use & VK_IMAGE_USAGE_STORAGE_BIT) {
        VkFormatProperties fpp; x_vkGetPhysicalDeviceFormatProperties(g_pd, sc->base, &fpp);
        if (!(fpp.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)) { use &= ~VK_IMAGE_USAGE_STORAGE_BIT; VGLOG("swapchain: format %d has no storage use, left out", sc->base); }
    }
    VkFormat list[2] = {sc->base, sc->fmt};
    VkImageFormatListCreateInfo fl = {VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO, NULL, 2, list};
    VkImageCreateInfo ic = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D, sc->base, {sc->w, sc->h, 1}, 1, ci->imageArrayLayers ? ci->imageArrayLayers : 1,
                            VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL, use, VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED};
    if (sc->fmt != sc->base || (ci->flags & VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR)) ic.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;   // the game's views are sRGB
    if (sc->fmt != sc->base && has_fmt_list) ic.pNext = &fl;
    VkResult r = VK_SUCCESS;
    for (uint32_t i = 0; i < sc->n && r == VK_SUCCESS; i++) {
        if ((r = x_vkCreateImage(d, &ic, NULL, &sc->img[i]))) break;
        VkMemoryRequirements mr; x_vkGetImageMemoryRequirements(d, sc->img[i], &mr);
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size, mem_type(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)};
        if ((r = x_vkAllocateMemory(d, &ai, NULL, &sc->mem[i]))) break;
        r = x_vkBindImageMemory(d, sc->img[i], sc->mem[i], 0);
    }
    fpcr_leave(fp);
    if (r != VK_SUCCESS) {
        VGLOG("vkCreateSwapchainKHR: an image failed: %d", r);
        for (uint32_t i = 0; i < sc->n; i++) { if (sc->img[i]) x_vkDestroyImage(d, sc->img[i], NULL); if (sc->mem[i]) x_vkFreeMemory(d, sc->mem[i], NULL); }
        free(sc); return r;
    }
    VGLOG("swapchain %ux%u, %u images, format %d (images of format %d), usage %#x", sc->w, sc->h, sc->n, sc->fmt, sc->base, use);
    *out = (VkSwapchainKHR)(void *)sc;
    return VK_SUCCESS;
}
VKW(vkDestroySwapchainKHR, void, VkDevice d, VkSwapchainKHR s, const VkAllocationCallbacks *a) {
    (void)a;
    vsc_t *sc = (vsc_t *)(void *)s;
    if (!sc) return;
    pw_drain();   // no copy reads its images any more
    for (uint32_t i = 0; i < sc->n; i++) { x_vkDestroyImage(d, sc->img[i], NULL); x_vkFreeMemory(d, sc->mem[i], NULL); }
    free(sc);
}
VKW_LIGHT(vkGetSwapchainImagesKHR, VkResult, VkDevice d, VkSwapchainKHR s, uint32_t *n, VkImage *p) {
    (void)d; vsc_t *sc = (vsc_t *)(void *)s;
    if (!p) { *n = sc->n; return VK_SUCCESS; }
    uint32_t k = *n < sc->n ? *n : sc->n;
    memcpy(p, sc->img, k * sizeof *p); *n = k;
    return k < sc->n ? VK_INCOMPLETE : VK_SUCCESS;
}
VKW_LIGHT(vkGetSwapchainStatusKHR, VkResult, VkDevice d, VkSwapchainKHR s) { (void)d; (void)s; return VK_SUCCESS; }

// The queue an acquire signals on: the one the game presents on, a graphics one before its first present
static VkQueue acquire_queue(VkDevice d) {
    if (g_present_q) return g_present_q;
    VkQueue q = NULL;
    pthread_mutex_lock(&q_mu);
    for (int i = 0; i < g_nq && !q; i++) if (g_q[i].fam < g_nfam && (g_fam_flags[g_q[i].fam] & VK_QUEUE_GRAPHICS_BIT)) q = g_q[i].q;
    pthread_mutex_unlock(&q_mu);
    if (!q) { x_vkGetDeviceQueue(d, 0, 0, &q); if (q) queue_of(q, 0); }
    return q;
}
// The next image: it waits on the CPU until the copy of that image's last present is done (an empty batch's semaphore orders nothing before it on another queue), then
// signals the game's semaphore and fence from an empty batch. The swapchain never goes out of date and never is suboptimal: the window does not change under it
static VkResult acquire(VkDevice d, vsc_t *sc, VkSemaphore sem, VkFence fence, uint32_t *idx) {
    uint32_t i = sc->turn++ % sc->n;
    pthread_mutex_lock(&pw_mu);
    while (pw_done < sc->last_seq[i]) {
        struct timespec dl; clock_gettime(CLOCK_REALTIME, &dl); dl.tv_sec += 2;
        if (pthread_cond_timedwait(&pw_cv, &pw_mu, &dl)) { VGRED("an acquire waited 2 s for a present's copy (the GPU may be hung)"); }
    }
    pthread_mutex_unlock(&pw_mu);
    *idx = i;
    if (!sem && !fence) return VK_SUCCESS;
    VkQueue q = acquire_queue(d);
    if (!q) return VK_ERROR_DEVICE_LOST;
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 0, NULL, sem ? 1u : 0u, &sem};
    vq_t *e = queue_of(q, UINT32_MAX);
    pthread_mutex_lock(&e->mu); VkResult r = x_vkQueueSubmit(q, 1, &si, fence); pthread_mutex_unlock(&e->mu);
    if (r < 0) submit_failed("an acquire's submit", r);
    return r < 0 ? r : VK_SUCCESS;
}
VKW(vkAcquireNextImageKHR, VkResult, VkDevice d, VkSwapchainKHR s, uint64_t timeout, VkSemaphore sem, VkFence fence, uint32_t *idx) {
    (void)timeout; return acquire(d, (vsc_t *)(void *)s, sem, fence, idx);
}
VKW(vkAcquireNextImage2KHR, VkResult, VkDevice d, const VkAcquireNextImageInfoKHR *info, uint32_t *idx) {
    return acquire(d, (vsc_t *)(void *)info->swapchain, info->semaphore, info->fence, idx);
}

// ---------- the screen's buffers ----------
static void frame_release(vframe_t *f) {   // no copy into it is pending
    if (f->img) x_vkDestroyImage(g_dev, f->img, NULL);
    if (f->mem) x_vkFreeMemory(g_dev, f->mem, NULL);
    if (f->ahb) AHardwareBuffer_release(f->ahb);
    if (f->vk) VGLOG("a screen buffer of %ux%u is no longer used; its host image stays (gfx_vk_present.c frees none)", f->w, f->h);
    f->img = VK_NULL_HANDLE; f->mem = VK_NULL_HANDLE; f->ahb = NULL; f->vk = NULL;
}
static void frames_drop(void) {
    pw_drain();
    for (int i = 0; i < NFRAME; i++) {
        vframe_t *f = &g_frame[i];
        frame_release(f);
        if (f->cb) x_vkFreeCommandBuffers(g_dev, g_blit_pool[f->fam], 1, &f->cb);
        if (f->fence) x_vkDestroyFence(g_dev, f->fence, NULL);
        memset(f, 0, sizeof *f);
    }
    for (int i = 0; i < 16; i++) if (g_blit_pool[i]) { x_vkDestroyCommandPool(g_dev, g_blit_pool[i], NULL); g_blit_pool[i] = VK_NULL_HANDLE; }
    g_present_q = NULL;
}
// A buffer that holds a frame of the swapchain's size, its command buffer from the present queue's family, its fence; 0 when one cannot be made.
// The buffer is at least 1920x1080, the docked size, and the frame is cropped from it (as gl_android.c's slots): the swapchain follows the operation mode
// (1920x1080 docked, 1280x720 handheld), and a buffer made again at each change left its host image behind (gfx_vk_present.c frees none), about 8 MB each
static int frame_fit(vframe_t *f, uint32_t w, uint32_t h, uint32_t fam) {
    if (fam >= 16) fam = 0;
    if (f->ahb && (w > f->w || h > f->h)) frame_release(f);   // only a frame larger than 1920x1080 that outgrows its buffer makes a new one
    f->cw = w; f->ch = h;
    if (!f->fence) { VkFenceCreateInfo fi = {VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; if (x_vkCreateFence(g_dev, &fi, NULL, &f->fence)) return 0; }
    if (f->cb && f->fam != fam) { x_vkFreeCommandBuffers(g_dev, g_blit_pool[f->fam], 1, &f->cb); f->cb = NULL; }
    if (!f->cb) {
        if (!g_blit_pool[fam]) {
            VkCommandPoolCreateInfo pi = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, fam};
            if (x_vkCreateCommandPool(g_dev, &pi, NULL, &g_blit_pool[fam])) return 0;
        }
        VkCommandBufferAllocateInfo ai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, g_blit_pool[fam], VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        if (x_vkAllocateCommandBuffers(g_dev, &ai, &f->cb)) { f->cb = NULL; return 0; }
        f->fam = fam;
    }
    if (f->ahb) return f->vk != NULL;
    if (w < 1920) w = 1920;
    if (h < 1080) h = 1080;
    f->w = w; f->h = h;
    AHardwareBuffer_Desc dd = {w, h, 1, AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM, AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT | AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE, 0, 0, 0};
    if (AHardwareBuffer_allocate(&dd, &f->ahb)) { f->ahb = NULL; VGRED("AHardwareBuffer_allocate %ux%u failed", w, h); return 0; }
    VkAndroidHardwareBufferPropertiesANDROID ap = {VK_STRUCTURE_TYPE_ANDROID_HARDWARE_BUFFER_PROPERTIES_ANDROID};
    VkExternalMemoryImageCreateInfo ei = {VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, NULL, VK_EXTERNAL_MEMORY_HANDLE_TYPE_ANDROID_HARDWARE_BUFFER_BIT_ANDROID};
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, &ei, 0, VK_IMAGE_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM, {w, h, 1}, 1, 1, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL,
                            VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED};
    if (!x_vkGetAndroidHardwareBufferPropertiesANDROID || x_vkGetAndroidHardwareBufferPropertiesANDROID(g_dev, f->ahb, &ap) || x_vkCreateImage(g_dev, &ci, NULL, &f->img)) {
        VGRED("the game's device cannot import a screen buffer"); f->img = VK_NULL_HANDLE; frame_release(f); return 0;
    }
    VkImportAndroidHardwareBufferInfoANDROID imp = {VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID, NULL, f->ahb};
    VkMemoryDedicatedAllocateInfo ded = {VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, &imp, f->img, VK_NULL_HANDLE};
    VkMemoryAllocateInfo mi = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &ded, ap.allocationSize, mem_type(ap.memoryTypeBits, 0)};
    if (x_vkAllocateMemory(g_dev, &mi, NULL, &f->mem) || x_vkBindImageMemory(g_dev, f->img, f->mem, 0)) {
        VGRED("importing a screen buffer into the game's device failed"); frame_release(f); return 0;
    }
    f->vk = vk_image_from_ahb(f->ahb, w, h);
    if (!f->vk) { frame_release(f); return 0; }
    VGLOG("screen buffer %ux%u made (%llu bytes)", w, h, (unsigned long long)ap.allocationSize);
    return 1;
}
// The worker: a copy done, its buffer goes to the host's present queue
static void *pw_main(void *arg) {
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&pw_mu);
        while (pw_head == pw_tail) pthread_cond_wait(&pw_cv, &pw_mu);
        vframe_t *f = &g_frame[pw_ring[pw_tail++ % 8]];
        pthread_mutex_unlock(&pw_mu);
        uint64_t tk = 0;
        VkResult r = x_vkWaitForFences(g_dev, 1, &f->fence, VK_TRUE, UINT64_MAX);
        if (r == VK_SUCCESS) { int t = dm_pacing_target(NULL); const int crop[4] = {0, 0, (int)f->cw, (int)f->ch}; tk = vk_present_vkimg(f->vk, crop, 1.0 / (t ? t : 60)); }
        else VGRED("waiting for a present's copy failed: %d", r);
        pthread_mutex_lock(&pw_mu);
        f->ticket = tk; pw_done = f->seq; f->busy = 0;
        pthread_cond_broadcast(&pw_cv);
        pthread_mutex_unlock(&pw_mu);
    }
    return NULL;
}
static void record_copy(vframe_t *f, vsc_t *sc, uint32_t idx) {
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL};
    x_vkBeginCommandBuffer(f->cb, &bi);
    VkImageSubresourceRange rr = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageMemoryBarrier pre[2] = {
        {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
         VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, sc->img[idx], rr},
        {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
         VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, f->img, rr}};
    x_vkCmdPipelineBarrier(f->cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 2, pre);
    VkImageSubresourceLayers sl = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    if (sc->base == VK_FORMAT_R8G8B8A8_UNORM) {
        VkImageCopy c = {sl, {0, 0, 0}, sl, {0, 0, 0}, {sc->w, sc->h, 1}};
        x_vkCmdCopyImage(f->cb, sc->img[idx], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, f->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &c);
    } else {
        VkImageBlit b = {sl, {{0, 0, 0}, {(int32_t)sc->w, (int32_t)sc->h, 1}}, sl, {{0, 0, 0}, {(int32_t)sc->w, (int32_t)sc->h, 1}}};
        x_vkCmdBlitImage(f->cb, sc->img[idx], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, f->img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, VK_FILTER_NEAREST);
    }
    // The buffer leaves in GENERAL, the layout the host keeps it in, and is released to the host's device (another VkDevice over the same memory)
    VkImageMemoryBarrier post[2] = {
        {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, 0, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
         VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, sc->img[idx], rr},
        {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, 0, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL,
         f->fam, has_foreign ? VK_QUEUE_FAMILY_FOREIGN_EXT : VK_QUEUE_FAMILY_EXTERNAL, f->img, rr}};
    x_vkCmdPipelineBarrier(f->cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, NULL, 0, NULL, 2, post);
    x_vkEndCommandBuffer(f->cb);
}
// One swapchain's present: the copy waits for the game's semaphores (nw of them) on the GPU; the game thread waits only for a free screen buffer
static VkResult present_one(VkQueue q, vq_t *e, vsc_t *sc, uint32_t idx, uint32_t nw, const VkSemaphore *ws) {
    pthread_mutex_lock(&present_mu);
    if (!pw_started) {
        pthread_t t;
        if (pthread_create(&t, NULL, pw_main, NULL)) VGRED("the present worker did not start");
        else { pthread_detach(t); pw_started = 1; }
    }
    // DM_VK_AHEAD (live, read every 60 presents, 0 to NFRAME, default 0): how many of the game's frames may wait for the host's present thread. Each
    // waiting frame is a vsync more between the game's present and the screen; 0 or NFRAME lets the game run as far ahead as the screen buffers allow
    static int ahead = NFRAME; uint64_t c = pw_count;
    if (c % 60 == 0) { const char *e = getenv("DM_VK_AHEAD"); int v = e && *e ? atoi(e) : 0; ahead = v < 1 || v > NFRAME ? NFRAME : v; }
    vframe_t *f = &g_frame[pw_count++ % NFRAME];
    pthread_mutex_lock(&pw_mu);
    while (f->busy) pthread_cond_wait(&pw_cv, &pw_mu);
    pthread_mutex_unlock(&pw_mu);
    mtl_present_wait(f->ticket);   // the host has shown it: copying into it again is safe
    if (ahead < NFRAME && c >= (uint64_t)ahead) {   // the frame `ahead` presents back has been handed to the screen (its copy done, then blitted)
        vframe_t *b = &g_frame[(c - ahead) % NFRAME];
        pthread_mutex_lock(&pw_mu);
        while (b->busy) pthread_cond_wait(&pw_cv, &pw_mu);
        uint64_t tk = b->ticket;
        pthread_mutex_unlock(&pw_mu);
        mtl_present_wait(tk);
    }
    VkPipelineStageFlags st[16], *stages = nw <= 16 ? st : malloc(nw * sizeof *stages);
    for (uint32_t i = 0; i < nw; i++) stages[i] = VK_PIPELINE_STAGE_TRANSFER_BIT;
    int ok = pw_started && sc && idx < sc->n && frame_fit(f, sc->w, sc->h, e->fam == UINT32_MAX ? 0 : e->fam);
    VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, nw, ws, stages, 0, NULL, 0, NULL};
    if (ok) { record_copy(f, sc, idx); si.commandBufferCount = 1; si.pCommandBuffers = &f->cb; x_vkResetFences(g_dev, 1, &f->fence); }
    // Without a copy the batch still waits for the semaphores, which would stay signaled otherwise
    pthread_mutex_lock(&e->mu); VkResult r = x_vkQueueSubmit(q, 1, &si, ok ? f->fence : VK_NULL_HANDLE); pthread_mutex_unlock(&e->mu);
    if (stages != st) free(stages);
    if (r < 0) { submit_failed("a present's copy", r); pthread_mutex_unlock(&present_mu); return r; }
    if (ok) {
        pthread_mutex_lock(&pw_mu);
        f->busy = 1; f->seq = ++pw_seq; sc->last_seq[idx] = f->seq;
        pw_ring[pw_head++ % 8] = (int)(f - g_frame);
        pthread_cond_broadcast(&pw_cv);
        pthread_mutex_unlock(&pw_mu);
    }
    pthread_mutex_unlock(&present_mu);
    return VK_SUCCESS;
}
VKW(vkQueuePresentKHR, VkResult, VkQueue q, const VkPresentInfoKHR *pi) {
    uint64_t fp = fpcr_enter();
    vq_t *e = queue_of(q, UINT32_MAX);
    g_present_q = q;
    VkResult all = VK_SUCCESS;
    for (uint32_t i = 0; i < pi->swapchainCount; i++) {
        VkResult r = present_one(q, e, (vsc_t *)(void *)pi->pSwapchains[i], pi->pImageIndices[i], i ? 0 : pi->waitSemaphoreCount, pi->pWaitSemaphores);
        if (pi->pResults) pi->pResults[i] = r;
        if (r < 0) all = r;
    }
    dm_guest_frame_tick();
    fpcr_leave(fp);
    return all;
}
