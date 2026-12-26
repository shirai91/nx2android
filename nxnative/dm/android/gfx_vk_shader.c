// Android port, Vulkan backend: the game's shaders (see gfx_vk.h).
// The bundle (written by dm/android/tools/shader_vk.py; its format in dm/android/tools/dmsv.py) is mapped read-only: entries sorted by key, each the SPIR-V of one Switch
// shader and its binary reflection. Version 2 stores each SPIR-V module as one zstd frame (dm/third_party/zstd), decompressed when the shader is first made (bundle_spv).
// The translator numbers every stage's bindings from 0 in set 0; at module creation each stage's bindings move to a set of its own (vertex 0, fragment 1,
// geometry 2, tessellation 3 / 4; compute 0) by rewriting the DescriptorSet decorations, so a program's stages never collide.
#include "gfx_vk.h"
#include "nvn_hmap.h"
#include "zstd.h"
#include "vk_spv_vertex.h"
#include <CommonCrypto/CommonDigest.h>
#include <fcntl.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

// spv_size: 0 = the SPIR-V is stored as it is (spv_len bytes; every version 1 entry), else a zstd frame of spv_len bytes that decompresses to spv_size (version 2)
typedef struct __attribute__((packed)) { uint64_t key; uint32_t stage, spv_off, spv_len, refl_off, refl_len, spv_size; } bent;
static const uint8_t *g_bundle; static uint32_t g_nent; static const bent *g_ent;
// Validate only the index before publishing pointers into the mapping. Payloads
// and reflection headers stay untouched until their shader is requested.
void vk_shaders_open(const char *path) {
    int fd = open(path, O_RDONLY | O_CLOEXEC); struct stat st;
    if (fd < 0 || fstat(fd, &st)) { if (getenv("DM_GL_ACTIVE")) VKLOG("no shader bundle at %s: an OpenGL ES game (gl_android.c) needs none", path);
                                    else VKLOG("[RED] no shader bundle at %s: nothing will be drawn", path); if (fd >= 0) close(fd); return; }
    const uint8_t *b = st.st_size >= 12 ? mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_SHARED, fd, 0) : MAP_FAILED; close(fd);
    if (b == MAP_FAILED || memcmp(b, "DMSV", 4)) { VKLOG("[RED] %s is not a shader bundle", path); if (b != MAP_FAILED) munmap((void *)b, (size_t)st.st_size); return; }
    uint32_t ver, n, nz = 0, bad = 0; memcpy(&ver, b + 4, 4); memcpy(&n, b + 8, 4); const bent *t = (const bent *)(b + 12); uint64_t sz = (uint64_t)st.st_size, raw = 0, stored = 0;
    if (ver < 1 || ver > 2) { VKLOG("[RED] %s: shader bundle version %u, this host reads 1 and 2: nothing will be drawn", path, ver); munmap((void *)b, (size_t)sz); return; }
    uint64_t table_end = 12 + 32ull * n;
    if (table_end > sz) bad = 1;
    else for (uint32_t i = 0; i < n; i++) { const bent *e = &t[i];
        if (e->stage > 5 || (i && e->key <= t[i - 1].key) || (ver == 1 && e->spv_size) ||
            e->spv_off < table_end || (uint64_t)e->spv_off + e->spv_len > sz ||
            e->refl_off < table_end || (uint64_t)e->refl_off + e->refl_len > sz || e->refl_len < 20) { bad++; continue; }
        raw += e->spv_size ? e->spv_size : e->spv_len; stored += e->spv_len; nz += e->spv_size != 0; }
    if (bad) { VKLOG("[RED] %s: invalid shader index (%u bad records, %u shaders, %llu bytes): nothing will be drawn", path, bad, n, (unsigned long long)sz); munmap((void *)b, (size_t)sz); return; }
    g_bundle = b; g_nent = n; g_ent = t;
    VKLOG("shader bundle %s: version %u, %u shaders (%u zstd-compressed), %.1f MB; SPIR-V %.1f MB stored, %.1f MB decompressed", path, ver, n, nz, sz / 1048576.0, stored / 1048576.0, raw / 1048576.0);
}
static void bundle_open_once(void) {
    const char *p = getenv("DM_VK_SHADERS"); char buf[1024];
    if (!p) { const char *r = getenv("DM_ROOT"); snprintf(buf, sizeof buf, "%s/shaders.dmsv", r ? r : "."); p = buf; }
    vk_shaders_open(p);
}
// once, and every caller waits until it is open: the replay and the prewarm threads both look shaders up at start, and a lookup that ran before the bundle
// was open cached its shader as missing for good (every draw skipped as "no program" in some runs)
static void bundle_auto(void) { static pthread_once_t once = PTHREAD_ONCE_INIT; pthread_once(&once, bundle_open_once); }
int vk_shader_keys(uint32_t stage, uint64_t *out, int max) {   // the bundle's shaders of one stage (gfx_vk_exec.c compute_warm)
    bundle_auto(); int n = 0;
    for (uint32_t i = 0; i < g_nent && n < max; i++) { uint32_t st; memcpy(&st, &g_ent[i].stage, 4); if (st == stage) memcpy(&out[n++], &g_ent[i].key, 8); }
    return n;
}
static const bent *find(uint64_t key) {
    uint32_t lo = 0, hi = g_nent;
    while (lo < hi) { uint32_t m = (lo + hi) / 2; uint64_t k; memcpy(&k, &g_ent[m].key, 8); if (k < key) lo = m + 1; else hi = m; }
    if (lo < g_nent) { uint64_t k; memcpy(&k, &g_ent[lo].key, 8); if (k == key) return &g_ent[lo]; }
    return NULL;
}
int vk_shader_stage(uint64_t key) { bundle_auto(); const bent *e = g_bundle ? find(key) : NULL; return e ? (int)e->stage : -1; }   // the NVN stage the bundle has this shader as
// A shader's SPIR-V as the host's own copy (patched at module creation, then kept for the variants: vkshader_t spv), copied out of the mapping or decompressed from its zstd
// frame. Called outside g_sh_mu: the replay thread looks its shaders up under that lock while the prewarm threads make theirs. Decompression contexts (94 KB each) are kept
// for the next shader, one per thread decompressing at once. NULL, logged, when the module is not SPIR-V of its entry's length
static ZSTD_DCtx *g_dctx[8]; static int g_ndctx; static pthread_mutex_t g_dctx_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_unz_n, g_unz_bytes, g_unz_ns;   // modules decompressed, their bytes, the time it took (the log line at 64, 128, 256 ...)
static uint32_t *bundle_spv(const bent *e, uint32_t *nw) {
    uint32_t n = e->spv_size ? e->spv_size : e->spv_len, *w = n >= 20 && !(n & 3) ? malloc(n) : NULL; size_t r = n; char why[96] = "";
    if (w && !e->spv_size) memcpy(w, g_bundle + e->spv_off, n);
    else if (w) {
        struct timespec a, b; clock_gettime(CLOCK_MONOTONIC, &a);
        ZSTD_DCtx *dc = NULL; pthread_mutex_lock(&g_dctx_mu); if (g_ndctx) dc = g_dctx[--g_ndctx]; pthread_mutex_unlock(&g_dctx_mu);
        if (!dc) dc = ZSTD_createDCtx();
        r = dc ? ZSTD_decompressDCtx(dc, w, n, g_bundle + e->spv_off, e->spv_len) : 0;   // checks the frame's checksum too
        pthread_mutex_lock(&g_dctx_mu); if (dc && g_ndctx < 8) { g_dctx[g_ndctx++] = dc; dc = NULL; } pthread_mutex_unlock(&g_dctx_mu); ZSTD_freeDCtx(dc);
        clock_gettime(CLOCK_MONOTONIC, &b);
        uint64_t k = __atomic_add_fetch(&g_unz_n, 1, __ATOMIC_RELAXED), by = __atomic_add_fetch(&g_unz_bytes, n, __ATOMIC_RELAXED),
                 ns = __atomic_add_fetch(&g_unz_ns, (uint64_t)((b.tv_sec - a.tv_sec) * 1000000000ll + (b.tv_nsec - a.tv_nsec)), __ATOMIC_RELAXED);
        if (k >= 64 && !(k & (k - 1))) VKLOG("shaders: %llu decompressed so far, %.1f MB of SPIR-V in %.1f ms", (unsigned long long)k, by / 1048576.0, ns / 1e6);
    }
    if (!w) snprintf(why, sizeof why, "%u bytes of SPIR-V in its entry, not a module", n);
    else if (ZSTD_isError(r)) snprintf(why, sizeof why, "its SPIR-V does not decompress (zstd error %d, zstd_errors.h)", (int)ZSTD_getErrorCode(r));
    else if (r != n) snprintf(why, sizeof why, "its SPIR-V decompresses to %zu bytes, its entry says %u", r, n);
    else if (w[0] != 0x07230203) snprintf(why, sizeof why, "not SPIR-V (first word %#x)", w[0]);
    else if (w[4]) snprintf(why, sizeof why, "invalid SPIR-V schema %u", w[4]);
    else if (w[1] < 0x10000 || w[1] > 0x10300 || (w[1] & 0xff)) snprintf(why, sizeof why, "unsupported SPIR-V version %#x", w[1]);
    // Our translator emits SPIR-V 1.3 for Vulkan 1.1; check framing before any
    // runtime patcher walks instructions. This is not semantic spirv-val.
    if (!*why) for (uint32_t at = 5; at < n / 4;) {
        uint32_t count = w[at] >> 16;
        if (!count || count > n / 4 - at) { snprintf(why, sizeof why, "invalid SPIR-V instruction at word %u", at); break; }
        at += count;
    }
    if (*why) { VKLOG("[RED] shader %016llx: %s: left out as if missing", (unsigned long long)e->key, why); free(w); return NULL; }
    *nw = n / 4; return w;
}

// Run-time capture: a shader a draw needs that the bundle does not have is saved as DM_ROOT/captured_shaders/<key>.bin ("DMSC", u32 control length, u32 code length, the control
// section as its key hashed it, the code area), and the porter translates the folder into the bundle at the next port (porter/pipeline.py, shader_vk.py --capture).
// Xenoblade Chronicles 3 sets hundreds of programs whose code is in no game file (GLSLC outputs of its Firehawk effects, and vertex / pixel shaders of models: a machine near
// the camera in Everlight Plain drew as a black silhouette, its depth pre-pass drawn and its G-buffer draw skipped); 51 of them in the opening and the first field.
// The game may free a control section once SetShaders returns, so SetShaders keeps a copy of each one the bundle lacks (shader_set); the file is written only when a draw misses
// the key (vk_shader_missing) and the code area then still hashes to it
typedef struct { uint64_t key, data; uint32_t nctl, ncode; uint8_t *ctl; } pend_t;
enum { NPEND = 4096 };
static pend_t g_pend[NPEND]; static unsigned g_npend; static pthread_mutex_t g_pend_mu = PTHREAD_MUTEX_INITIALIZER;
static void shader_set(const uint8_t k[8], const void *control, uint64_t data, uint32_t ncode) {
    uint64_t key = 0; for (int i = 0; i < 8; i++) key = key << 8 | k[i];
    if (!key || !control || !data || !ncode || ncode >= (1u << 24) || vk_shader_stage(key) >= 0) return;
    uint32_t nctl = 0x880, own; memcpy(&own, (const uint8_t *)control + 0x20, 4); if (own >= 0x760 && own < 0x880) nctl = own;   // as hle_nvn.c keys_hash
    uint8_t *c = malloc(nctl); if (!c) return; memcpy(c, control, nctl);
    pthread_mutex_lock(&g_pend_mu);
    pend_t *p = &g_pend[g_npend++ % NPEND]; free(p->ctl); *p = (pend_t){key, data, nctl, ncode, c};   // the oldest goes: a draw needs a program soon after it is set
    pthread_mutex_unlock(&g_pend_mu);
}
__attribute__((constructor)) static void shader_set_on(void) { extern void (*g_nvn_on_shader)(const uint8_t *, const void *, uint64_t, uint32_t); g_nvn_on_shader = shader_set; }
void vk_shader_missing(uint64_t key) {
    pend_t p = {0};
    pthread_mutex_lock(&g_pend_mu);
    for (unsigned i = 0; i < NPEND && i < g_npend; i++) if (g_pend[i].key == key && g_pend[i].ctl) { p = g_pend[i]; p.ctl = malloc(p.nctl); if (p.ctl) memcpy(p.ctl, g_pend[i].ctl, p.nctl); break; }
    pthread_mutex_unlock(&g_pend_mu);
    if (!p.ctl) { VKLOG("[RED] shader %016llx is not in the bundle (and was not set while the capture could see it)", (unsigned long long)key); return; }
    uint8_t md[CC_SHA256_DIGEST_LENGTH]; CC_SHA256_CTX hc; CC_SHA256_Init(&hc); CC_SHA256_Update(&hc, p.ctl, p.nctl); CC_SHA256_Update(&hc, (const void *)(uintptr_t)p.data, p.ncode); CC_SHA256_Final(md, &hc);
    uint64_t now = 0; for (int i = 0; i < 8; i++) now = now << 8 | md[i];
    if (now != key) { VKLOG("[RED] shader %016llx is not in the bundle; its code area changed since SetShaders, not saved", (unsigned long long)key); free(p.ctl); return; }
    const char *r = getenv("DM_ROOT"); char dir[1024], path[1100], tmp[1110]; snprintf(dir, sizeof dir, "%s/captured_shaders", r ? r : "."); mkdir(dir, 0755);
    snprintf(path, sizeof path, "%s/%016llx.bin", dir, (unsigned long long)key); snprintf(tmp, sizeof tmp, "%s.part", path);
    struct stat st; if (!stat(path, &st)) { VKLOG("[RED] shader %016llx is not in the bundle: captured in %s by an earlier run, the next port translates it", (unsigned long long)key, path); free(p.ctl); return; }
    FILE *f = fopen(tmp, "wb"); uint32_t hdr[3] = {0x43534d44, p.nctl, p.ncode};   // "DMSC"
    int ok = f && fwrite(hdr, 1, 12, f) == 12 && fwrite(p.ctl, 1, p.nctl, f) == p.nctl && fwrite((const void *)(uintptr_t)p.data, 1, p.ncode, f) == p.ncode;
    if (f && fclose(f)) ok = 0;
    if (!ok || rename(tmp, path)) { VKLOG("[RED] shader %016llx is not in the bundle, and %s could not be written", (unsigned long long)key, path); unlink(tmp); }
    else VKLOG("[RED] shader %016llx is not in the bundle: saved to %s, the next port translates it", (unsigned long long)key, path);
    free(p.ctl);
}
static VkShaderStageFlags stage_flag(int st) {
    switch (st) { case 0: return VK_SHADER_STAGE_VERTEX_BIT; case 1: return VK_SHADER_STAGE_FRAGMENT_BIT; case 2: return VK_SHADER_STAGE_GEOMETRY_BIT;
                  case 3: return VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT; case 4: return VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT; default: return VK_SHADER_STAGE_COMPUTE_BIT; }
}
static int set_of(int st) { return st == 5 ? 0 : st == 0 ? 0 : st == 1 ? 1 : st == 2 ? 2 : st; }
static VkDescriptorType desc_type(int d) {
    switch (d) { case RD_UBO: return VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER; case RD_SSBO: return VK_DESCRIPTOR_TYPE_STORAGE_BUFFER; case RD_SAMPLED: return VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
                 case RD_STORAGE: return VK_DESCRIPTOR_TYPE_STORAGE_IMAGE; case RD_TBUF: return VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER; case RD_STORAGE_TBUF: return VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER;
                 case RD_IMAGE: return VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE; default: return VK_DESCRIPTOR_TYPE_SAMPLER; }
}
// Stage interfaces. Vulkan requires every input location of a stage to be declared as an output of the stage before it (VUID-RuntimeSpirv-OpEntryPoint-08743);
// the translator writes each stage apart, so a stage may read locations the one before never declares. Xenoblade Chronicles 3's passthrough geometry shaders
// (written out as ordinary ones, forwarding all 16 attributes) follow vertex shaders with two outputs, and Adreno refused those pipelines (VK_ERROR_UNKNOWN).
// The earlier stage then gets a variant that declares the missing vec4 outputs and leaves them unwritten; a vertex shader's variant then stores (0, 0, 0, 1) to them
// as to its own outputs (spv_vs_init), the values Maxwell gives unwritten outputs, where Vulkan leaves them undefined.
static int spv_is_vec4(const uint32_t *w, uint32_t fn, uint32_t t) {   // a vec4 of 32-bit floats, or an array of them (per-vertex inputs)
    for (int depth = 0; depth < 3; depth++) { uint32_t i = 5, found = 0;
        while (i < fn) { uint32_t n = w[i] >> 16; if (!n) return 0; if (w[i + 1] == t && ((w[i] & 0xffff) == 23 || (w[i] & 0xffff) == 28 || (w[i] & 0xffff) == 32)) { found = i; break; } i += n; }
        if (!found) return 0; uint32_t op = w[found] & 0xffff;
        if (op == 32) { t = w[found + 3]; continue; }   // OpTypePointer
        if (op == 28) { t = w[found + 2]; continue; }   // OpTypeArray
        if (w[found + 3] != 4) return 0; for (i = 5; i < fn;) { if ((w[i] & 0xffff) == 22 && w[i + 1] == w[found + 2]) return w[i + 2] == 32; i += w[i] >> 16; } return 0; }
    return 0;
}
// VQ_S2F_MASK: each OpConvertSToF of an OpSelect between the integer constants -1 and 0 becomes an OpSelect between the float constants -1.0 and 0.0 of
// the module's 32-bit float type (added before the first function where the module lacks them). Conversions to other types (the translator declares
// Float64 in every shader; vectors) stay. → NULL when the module has none
static uint32_t *spv_s2f_mask(const uint32_t *w, uint32_t nw, uint32_t *onw, uint32_t *sites) {
    uint32_t bound = w[3], ftype = 0, fneg = 0, fzero = 0, n = 0, first_fn = 0;   // ftype: OpTypeFloat 32
    uint8_t *kind = calloc(bound, 1);   // 1: the constant -1, 2: the constant 0, 3: select(c, -1, 0), 4: select(c, 0, -1), 5: a conversion to rewrite
    uint32_t *cond = calloc(bound, sizeof *cond);
    if (!kind || !cond) { free(kind); free(cond); return NULL; }
    for (uint32_t i = 5; i < nw;) { uint32_t k = w[i] >> 16, op = w[i] & 0xffff; if (!k || i + k > nw) { n = 0; break; }
        if (op == 54 && !first_fn) first_fn = i;   // OpFunction
        if (op == 22 && k == 3 && w[i + 2] == 32 && !first_fn) ftype = w[i + 1];   // OpTypeFloat
        if (op == 43 && k == 4 && w[i + 2] < bound && (w[i + 3] == 0xFFFFFFFFu || w[i + 3] == 0)) kind[w[i + 2]] = w[i + 3] ? 1 : 2;   // OpConstant
        if (op == 169 && k == 6 && w[i + 2] < bound && w[i + 4] < bound && w[i + 5] < bound) {   // OpSelect
            uint8_t a = kind[w[i + 4]], b = kind[w[i + 5]];
            if ((a == 1 && b == 2) || (a == 2 && b == 1)) { kind[w[i + 2]] = a == 1 ? 3 : 4; cond[w[i + 2]] = w[i + 3]; } }
        if (op == 111 && k == 4 && w[i + 2] < bound && w[i + 3] < bound && kind[w[i + 3]] >= 3 && kind[w[i + 3]] <= 4 && ftype && w[i + 1] == ftype) {   // OpConvertSToF
            kind[w[i + 2]] = 5; n++; }
        i += k; }
    for (uint32_t i = 5; n && i < first_fn;) { uint32_t k = w[i] >> 16;   // the float constants the module has
        if ((w[i] & 0xffff) == 43 && k == 4 && w[i + 1] == ftype) { if (w[i + 3] == 0xBF800000u) fneg = w[i + 2]; else if (!w[i + 3]) fzero = w[i + 2]; }
        i += k; }
    uint32_t *o = n && first_fn ? malloc((size_t)(nw + 8 + 2 * n) * 4) : NULL, no = 5;
    if (!o) { free(kind); free(cond); return NULL; }
    memcpy(o, w, 5 * 4);
    uint32_t add_neg = !fneg, add_zero = !fzero;
    if (add_neg) fneg = bound++;
    if (add_zero) fzero = bound++;
    for (uint32_t i = 5; i < nw;) { uint32_t k = w[i] >> 16, op = w[i] & 0xffff;
        if (i == first_fn) {
            if (add_neg) { o[no++] = 4u << 16 | 43; o[no++] = ftype; o[no++] = fneg; o[no++] = 0xBF800000u; }
            if (add_zero) { o[no++] = 4u << 16 | 43; o[no++] = ftype; o[no++] = fzero; o[no++] = 0; } }
        if (op == 111 && k == 4 && w[i + 2] < w[3] && kind[w[i + 2]] == 5) {
            uint32_t s = w[i + 3], t = kind[s] == 3;
            o[no++] = 6u << 16 | 169; o[no++] = w[i + 1]; o[no++] = w[i + 2]; o[no++] = cond[s]; o[no++] = t ? fneg : fzero; o[no++] = t ? fzero : fneg;
        } else { memcpy(&o[no], &w[i], (size_t)k * 4); no += k; }
        i += k; }
    o[3] = bound; *onw = no; *sites = n; free(kind); free(cond); return o;
}
// VQ_UNORM_TRUNC: each GLSL.std.450 Trunc of a 32-bit float product p of the constant 255.0 and a texel component takes p moved 0.25 away from zero,
// Fma(FSign(p), 0.25, p), and each Floor of one takes p + 0.25. A byte read exactly (k / 255 * 255 = k) still gives k; read at half precision it is within
// 0.0625 of k, which no longer gives the integer next to k. A texel component is a 32-bit float extracted from what an image sample, fetch or read
// returned (or a shuffle of such results), directly or through up to two function variables. Other products (uniforms, vertex inputs, arithmetic) are
// not bytes read at half precision and stay. The translator converts to an integer only after Round, Floor, Ceil or Trunc (EmitF2I), so conversions
// need no arm of their own. → NULL when the module has none
static uint32_t *spv_unorm_trunc(const uint32_t *w, uint32_t nw, uint32_t *onw, uint32_t *sites) {
    uint32_t bound = w[3], ftype = 0, glsl = 0, fbias = 0, first_fn = 0, nt = 0, nf = 0;
    // 1: the constant 255.0, 2: its product with a texel component, 3: a texel vector, 4: a texel component, 5: a function variable without an
    // initializer, 6: one every store to which is a texel value, 7: one written some other way
    uint8_t *kind = calloc(bound, 1);
    if (!kind) return NULL;
    for (uint32_t i = 5; i < nw;) { uint32_t k = w[i] >> 16, op = w[i] & 0xffff; if (!k || i + k > nw) { glsl = 0; break; }
        if (op == 54 && !first_fn) first_fn = i;   // OpFunction
        if (op == 11 && k >= 6 && !memcmp(&w[i + 2], "GLSL.std.450", 13)) glsl = w[i + 1];   // OpExtInstImport
        if (op == 22 && k == 3 && w[i + 2] == 32 && !first_fn) ftype = w[i + 1];   // OpTypeFloat
        if (op == 43 && k == 4 && ftype && w[i + 1] == ftype && w[i + 2] < bound) { if (w[i + 3] == 0x437F0000u) kind[w[i + 2]] = 1; else if (w[i + 3] == 0x3E800000u) fbias = w[i + 2]; }   // OpConstant
        if (op == 59 && k == 4 && w[i + 3] == 7 && w[i + 2] < bound) kind[w[i + 2]] = 5;   // OpVariable Function, without an initializer
        if ((op == 87 || op == 88 || op == 91 || op == 92 || op == 95 || op == 98) && k >= 5 && w[i + 2] < bound) kind[w[i + 2]] = 3;   // OpImageSample{,Proj}{Implicit,Explicit}Lod, OpImageFetch, OpImageRead
        if (op == 79 && k >= 5 && w[i + 2] < bound && w[i + 3] < bound && w[i + 4] < bound && kind[w[i + 3]] == 3 && kind[w[i + 4]] == 3) kind[w[i + 2]] = 3;   // OpVectorShuffle
        i += k; }
    // The translator keeps a texture instruction's result in a local vector and each component it uses in a local register (Breath of the Wild's flag
    // unpack reads the register), so a texel value is followed through up to two variables: each round marks the variables whose every store is a
    // texel value (8 while a store that is not one is seen, 9 while only such stores are), then the loads of them and what is extracted from those
    for (int round = 0; round < 2 && glsl; round++) {
        for (uint32_t i = 5; i < nw; i += w[i] >> 16) { uint32_t k = w[i] >> 16, op = w[i] & 0xffff;
            if (op == 62 && k >= 3 && w[i + 1] < bound && w[i + 2] < bound && (kind[w[i + 1]] == 5 || kind[w[i + 1]] >= 8))   // OpStore
                kind[w[i + 1]] = kind[w[i + 1]] == 8 || (kind[w[i + 2]] != 3 && kind[w[i + 2]] != 4) ? 8 : 9;
            uint32_t from = 0, to = k;   // other ways to write a variable: an access chain into it, a function call given it, OpCopyMemory to it
            if ((op == 65 || op == 66) && k >= 4) from = 3;
            else if (op == 57 && k >= 4) from = 4;
            else if (op == 63 && k >= 3) from = 1, to = 2;
            for (uint32_t j = from; from && j < to; j++) if (w[i + j] < bound && kind[w[i + j]] >= 5) kind[w[i + j]] = 7; }
        for (uint32_t v = 0; v < bound; v++) if (kind[v] >= 8) kind[v] = kind[v] == 9 ? 6 : 5;
        for (uint32_t i = 5; i < nw; i += w[i] >> 16) { uint32_t k = w[i] >> 16, op = w[i] & 0xffff;
            if (op == 61 && k >= 4 && w[i + 2] < bound && w[i + 3] < bound && kind[w[i + 3]] == 6) kind[w[i + 2]] = w[i + 1] == ftype ? 4 : 3;   // OpLoad
            if (op == 81 && k == 5 && ftype && w[i + 1] == ftype && w[i + 2] < bound && w[i + 3] < bound && kind[w[i + 3]] == 3) kind[w[i + 2]] = 4; } }   // OpCompositeExtract
    for (uint32_t i = 5; glsl && i < nw; i += w[i] >> 16) { uint32_t k = w[i] >> 16, op = w[i] & 0xffff;
        if (op == 133 && k == 5 && ftype && w[i + 1] == ftype && w[i + 2] < bound && w[i + 3] < bound && w[i + 4] < bound &&
            ((kind[w[i + 3]] == 1 && kind[w[i + 4]] == 4) || (kind[w[i + 3]] == 4 && kind[w[i + 4]] == 1))) kind[w[i + 2]] = 2; }   // OpFMul
    // one walk counts the sites, the next writes them, so both see the same kind[] (a product used before its definition is a site in both or neither)
    uint32_t *o = NULL, no = 5, add_bias = !fbias;
    for (int emit = 0; emit < 2 && glsl && first_fn; emit++) {
        // a Trunc site adds FSign and Fma (6 + 8 words, 2 ids), a Floor site an FAdd (5 words, 1 id), a missing 0.25 its OpConstant (4 words, 1 id)
        if (emit && (!(nt + nf) || !(o = malloc(((size_t)nw + 4 + 14 * (size_t)nt + 5 * (size_t)nf) * 4)))) break;
        if (emit) { memcpy(o, w, 5 * 4); if (add_bias) fbias = bound++; }
        for (uint32_t i = 5; i < nw;) { uint32_t k = w[i] >> 16, op = w[i] & 0xffff,
                fn = op == 12 && k == 6 && w[i + 3] == glsl && w[i + 5] < w[3] && kind[w[i + 5]] == 2 && (w[i + 4] == 3 || w[i + 4] == 8) ? w[i + 4] : 0;   // OpExtInst Trunc / Floor
            if (!emit) { nt += fn == 3; nf += fn == 8; i += k; continue; }
            if (i == first_fn && add_bias) { o[no++] = 4u << 16 | 43; o[no++] = ftype; o[no++] = fbias; o[no++] = 0x3E800000u; }
            uint32_t b = 0;
            if (fn == 3) { uint32_t s = bound++; b = bound++;
                o[no++] = 6u << 16 | 12; o[no++] = ftype; o[no++] = s; o[no++] = glsl; o[no++] = 6; o[no++] = w[i + 5];   // FSign
                o[no++] = 8u << 16 | 12; o[no++] = ftype; o[no++] = b; o[no++] = glsl; o[no++] = 50; o[no++] = s; o[no++] = fbias; o[no++] = w[i + 5]; }   // Fma
            else if (fn == 8) { b = bound++; o[no++] = 5u << 16 | 129; o[no++] = ftype; o[no++] = b; o[no++] = w[i + 5]; o[no++] = fbias; }   // OpFAdd
            memcpy(&o[no], &w[i], (size_t)k * 4); if (b) o[no + 5] = b; no += k;
            i += k; } }
    if (o) { o[3] = bound; *onw = no; *sites = nt + nf; }
    free(kind); return o;
}
// A vertex or tessellation evaluation shader may write ViewportIndex with the translator's capability (ShaderViewportIndexLayerEXT) only where the device has
// VK_EXT_shader_viewport_index_layer; the translator writes it wherever Maxwell's shader does. Super Smash Bros. Ultimate's last draw of every frame, its copy into the window texture
// (vertex shader 5d5d42775abf6b19), stores InstanceIndex − BaseInstance (0) there, and the PowerVR CXTP-48-1536 (Pixel 11 Pro), which lacks the feature, drew
// nothing: a black screen over a correct picture. The variable becomes Private, written and never output, so every primitive goes to viewport 0.
// NULL with *why empty when the module writes no ViewportIndex variable. NULL with *why naming the reason when it does but is not in the translator's form (a
// scalar int Output variable, no initializer, only loaded and stored through), or also writes Layer, which shares the capability: the module stays invalid there
static uint32_t *spv_strip_vpi(const uint32_t *w, uint32_t nw, uint32_t *onw, const char **why) {
    uint32_t bound = w[3], fn = 0, var = 0, vtype = 0, pointee = 0, scalar = 0; int layer = 0;
    *why = "";
    for (uint32_t i = 5; i < nw;) { uint32_t n = w[i] >> 16, op = w[i] & 0xffff; if (!n || i + n > nw) return NULL;
        if (op == 54) { fn = i; break; }
        if (op == 15 && n < 4) return NULL;   // OpEntryPoint: execution model, function and a name at least
        if (op == 71 && n == 4 && w[i + 2] == 11) { if (w[i + 3] == 10) var = w[i + 1]; else if (w[i + 3] == 9) layer = 1; }   // OpDecorate BuiltIn ViewportIndex / Layer
        if (op == 72 && n == 5 && w[i + 3] == 11 && (w[i + 4] == 10 || w[i + 4] == 9)) { *why = "a block member"; return NULL; }
        i += n; }
    if (!fn || !var) return NULL;
    if (layer) { *why = "beside a Layer output"; return NULL; }
    for (uint32_t i = 5; i < fn; i += w[i] >> 16) if ((w[i] & 0xffff) == 59 && w[i + 2] == var) {   // OpVariable
        if ((w[i] >> 16) != 4 || w[i + 3] != 3) { *why = "not a plain Output variable"; return NULL; }
        vtype = w[i + 1]; }
    for (uint32_t i = 5; vtype && i < fn; i += w[i] >> 16) if ((w[i] & 0xffff) == 32 && w[i + 1] == vtype) pointee = w[i + 3];
    for (uint32_t i = 5; pointee && i < fn; i += w[i] >> 16) if ((w[i] & 0xffff) == 21 && w[i + 1] == pointee) scalar = 1;   // OpTypeInt
    if (!scalar) { *why = "not a scalar int"; return NULL; }
    for (uint32_t i = fn; i < nw;) { uint32_t n = w[i] >> 16, op = w[i] & 0xffff; if (!n || i + n > nw) return NULL;
        // uses of a pointer other than OpLoad / OpStore through it would keep its Output type: access chains, copies, calls, atomics, OpSelect / OpPhi, pointer compares
        int ptr_use = op == 57 || op == 63 || op == 64 || op == 65 || op == 66 || op == 67 || op == 70 || op == 83 || op == 169 || op == 245 || (op >= 227 && op <= 242) || (op >= 401 && op <= 403);
        for (uint32_t j = i + 1; ptr_use && j < i + n; j++) if (w[j] == var) { *why = "used other than by OpLoad and OpStore"; return NULL; }
        if (op == 62 && n >= 3 && w[i + 2] == var) { *why = "stored as a value"; return NULL; }
        i += n; }
    uint32_t privp = bound++;   // a pointer the module may declare already can come after the variable (the translator orders declarations by id), so always a new one
    uint32_t *o = malloc(((size_t)nw + 4) * 4), no = 5; if (!o) return NULL;
    memcpy(o, w, 5 * 4);
    for (uint32_t i = 5; i < nw;) { uint32_t n = w[i] >> 16, op = w[i] & 0xffff;
        if (i < fn) {
            if (op == 17 && n == 2 && w[i + 1] == 5254) { i += n; continue; }   // OpCapability ShaderViewportIndexLayerEXT
            if (op == 10 && n == 10 && !memcmp(&w[i + 1], "SPV_EXT_shader_viewport_index_layer", 36)) { i += n; continue; }   // OpExtension
            if (op == 71 && n == 4 && w[i + 1] == var && w[i + 2] == 11) { i += n; continue; }
            if (op == 15 && w[1] < 0x10400) {   // OpEntryPoint: its interface lists only Input and Output variables before SPIR-V 1.4
                uint32_t j = i + 3; while (j < i + n) { uint32_t x = w[j++]; if (!(x & 0xff) || !(x & 0xff00) || !(x & 0xff0000) || !(x >> 24)) break; }   // past the name
                uint32_t at = no; memcpy(&o[no], &w[i], (size_t)(j - i) * 4); no += j - i;
                for (; j < i + n; j++) if (w[j] != var) o[no++] = w[j];
                o[at] = (no - at) << 16 | 15; i += n; continue; }
            if (op == 59 && w[i + 2] == var) {
                o[no++] = 4u << 16 | 32; o[no++] = privp; o[no++] = 6; o[no++] = pointee;
                o[no++] = 4u << 16 | 59; o[no++] = privp; o[no++] = var; o[no++] = 6; i += n; continue; } }
        memcpy(&o[no], &w[i], (size_t)n * 4); no += n; i += n; }
    o[3] = bound; *onw = no; return o;
}
static void spv_io_locs(const uint32_t *w, uint32_t nw, uint32_t *in, uint32_t *out) {
    *in = *out = 0; uint32_t fn = nw;
    for (uint32_t i = 5; i < nw;) { uint32_t n = w[i] >> 16; if (!n) return; if ((w[i] & 0xffff) == 54) { fn = i; break; } i += n; }
    for (uint32_t i = 5; i < fn;) { uint32_t n = w[i] >> 16;
        if ((w[i] & 0xffff) == 71 && n == 4 && w[i + 2] == 30 && w[i + 3] < 32) {   // OpDecorate Location
            uint32_t v = w[i + 1];
            for (uint32_t j = 5; j < fn;) { uint32_t m = w[j] >> 16; if ((w[j] & 0xffff) == 59 && w[j + 2] == v) {
                    if (spv_is_vec4(w, fn, w[j + 1])) { if (w[j + 3] == 1) *in |= 1u << w[i + 3]; else if (w[j + 3] == 3) *out |= 1u << w[i + 3]; }
                    else if (w[j + 3] == 3) *out |= 1u << w[i + 3];   // an output of another type still takes its location
                    break; }
                j += m; } }
        i += n; }
}
// A vertex shader's outputs start as (0, 0, 0, 1), as on Maxwell: the translator stores only the components the shader writes and Vulkan leaves the rest
// undefined (dmsh_build.py vs_init does the same for the Apple chain, found on Link's Awakening's lighting). Pokémon Legends: Arceus's deferred lighting draws
// with vertex shader 1327af7c2b78070e, which writes out0.xy only, and its pixel shaders divide by in0.w: every lit pixel was wrong (a washed-out picture,
// dark hair and cloth turned white). Each vec4 output with a Location gets that value stored at the entry point's start. NULL when the module is not as expected
static uint32_t *spv_vs_init(const uint32_t *w, uint32_t nw, uint32_t *onw) {
    uint32_t bound = w[3], fn = 0, ep = 0, f32 = 0, v4 = 0, c0 = 0, c1 = 0; uint8_t *ptr = calloc(bound, 1), *loc = calloc(bound, 1); uint32_t vars[32], nv = 0;
    for (uint32_t i = 5; i < nw;) { uint32_t n = w[i] >> 16, op = w[i] & 0xffff; if (!n || i + n > nw) goto fail;
        if (op == 54) { fn = i; break; }
        if (op == 15 && n >= 3 && w[i + 1] == 0) ep = w[i + 2];   // OpEntryPoint Vertex
        if (op == 22 && n == 3 && w[i + 2] == 32) f32 = w[i + 1];
        if (op == 23 && n == 4 && w[i + 2] == f32 && w[i + 3] == 4 && f32) v4 = w[i + 1];
        if (op == 32 && n == 4 && w[i + 2] == 3 && v4 && w[i + 3] == v4 && w[i + 1] < bound) ptr[w[i + 1]] = 1;   // OpTypePointer Output vec4
        if (op == 43 && n == 4 && w[i + 1] == f32 && f32) { if (w[i + 3] == 0) c0 = w[i + 2]; else if (w[i + 3] == 0x3f800000) c1 = w[i + 2]; }
        if (op == 71 && n == 4 && w[i + 2] == 30 && w[i + 1] < bound) loc[w[i + 1]] = 1;   // Location
        i += n; }
    if (!fn || !ep || !v4) goto fail;
    for (uint32_t i = 5; i < fn;) { uint32_t n = w[i] >> 16; if ((w[i] & 0xffff) == 59 && n >= 4 && w[i + 3] == 3 && w[i + 1] < bound && ptr[w[i + 1]] && w[i + 2] < bound && loc[w[i + 2]] && nv < 32) vars[nv++] = w[i + 2]; i += n; }
    if (!nv) goto fail;
    uint32_t at = 0;   // the entry point's first block, after its OpVariables
    for (uint32_t i = fn; i < nw;) { uint32_t n = w[i] >> 16, op = w[i] & 0xffff; if (!n) goto fail;
        if (op == 54 && w[i + 2] == ep) { uint32_t j = i + n; while (j < nw && (w[j] & 0xffff) != 248) j += w[j] >> 16; j += 2;
            while (j < nw && ((w[j] & 0xffff) == 59 || (w[j] & 0xffff) == 8 || (w[j] & 0xffff) == 317)) j += w[j] >> 16; at = j; break; }
        i += n; }
    if (!at || at >= nw) goto fail;
    uint32_t dec[16], nd = 0, id = bound;
    if (!c0) { c0 = id++; dec[nd++] = 4u << 16 | 43; dec[nd++] = f32; dec[nd++] = c0; dec[nd++] = 0; }
    if (!c1) { c1 = id++; dec[nd++] = 4u << 16 | 43; dec[nd++] = f32; dec[nd++] = c1; dec[nd++] = 0x3f800000; }
    uint32_t cv = id++; dec[nd++] = 7u << 16 | 44; dec[nd++] = v4; dec[nd++] = cv; dec[nd++] = c0; dec[nd++] = c0; dec[nd++] = c0; dec[nd++] = c1;   // OpConstantComposite
    uint32_t *o = malloc(((size_t)nw + nd + 3 * nv) * 4), no = 0;
    memcpy(o, w, (size_t)fn * 4); no = fn; o[3] = id;
    memcpy(&o[no], dec, nd * 4); no += nd;
    memcpy(&o[no], &w[fn], (size_t)(at - fn) * 4); no += at - fn;
    for (uint32_t k = 0; k < nv; k++) { o[no++] = 3u << 16 | 62; o[no++] = vars[k]; o[no++] = cv; }   // OpStore
    memcpy(&o[no], &w[at], (size_t)(nw - at) * 4); no += nw - at;
    free(ptr); free(loc); *onw = no; return o;
fail:
    free(ptr); free(loc); return NULL;
}
static uint32_t *spv_add_outputs(const uint32_t *w, uint32_t nw, uint32_t mask, uint32_t *onw) {
    uint32_t fn = nw, ep = 0, lastdec = 0, bound = w[3], f32 = 0, v4 = 0, pv4 = 0;
    for (uint32_t i = 5; i < nw;) { uint32_t n = w[i] >> 16, op = w[i] & 0xffff; if (!n) return NULL; if (op == 54) { fn = i; break; }
        if (op == 15 && !ep) ep = i; if (op == 71 || op == 72) lastdec = i + n;
        if (op == 22 && w[i + 2] == 32) f32 = w[i + 1];
        i += n; }
    if (!ep || !lastdec || !f32) return NULL;
    for (uint32_t i = 5; i < fn;) { if ((w[i] & 0xffff) == 23 && w[i + 2] == f32 && w[i + 3] == 4) v4 = w[i + 1]; i += w[i] >> 16; }
    if (v4) for (uint32_t i = 5; i < fn;) { if ((w[i] & 0xffff) == 32 && w[i + 2] == 3 && w[i + 3] == v4) pv4 = w[i + 1]; i += w[i] >> 16; }
    int k = __builtin_popcount(mask); uint32_t ids[32], nid = 0;
    uint32_t *o = malloc(((size_t)nw + 16 * k + 16) * 4), no = 5; memcpy(o, w, 20);
    for (int l = 0; l < 32; l++) if (mask >> l & 1) ids[nid++] = bound++;
    uint32_t tv4 = v4 ? v4 : bound++, tpv4 = pv4 ? pv4 : bound++;
    for (uint32_t i = 5; i < fn;) { uint32_t n = w[i] >> 16;
        if (i == ep) { o[no++] = (n + nid) << 16 | 15; memcpy(&o[no], &w[i + 1], (n - 1) * 4); no += n - 1; memcpy(&o[no], ids, nid * 4); no += nid; }   // the entry point lists them
        else { memcpy(&o[no], &w[i], n * 4); no += n; }
        i += n;
        if (i == lastdec) { uint32_t q = 0; for (int l = 0; l < 32; l++) if (mask >> l & 1) { o[no++] = 4u << 16 | 71; o[no++] = ids[q++]; o[no++] = 30; o[no++] = (uint32_t)l; } }   // Location
    }
    if (!v4) { o[no++] = 4u << 16 | 23; o[no++] = tv4; o[no++] = f32; o[no++] = 4; }
    if (!pv4) { o[no++] = 4u << 16 | 32; o[no++] = tpv4; o[no++] = 3; o[no++] = tv4; }
    for (uint32_t q = 0; q < nid; q++) { o[no++] = 4u << 16 | 59; o[no++] = tpv4; o[no++] = ids[q]; o[no++] = 3; }   // OpVariable Output
    memcpy(&o[no], &w[fn], (nw - fn) * 4); no += nw - fn;
    o[3] = bound; *onw = no; return o;
}
static nvn_hmap g_shaders = {.klen = 16};   // {key, stage} → vkshader_t*
static pthread_mutex_t g_sh_mu = PTHREAD_MUTEX_INITIALIZER;
// Shared layouts keep pipeline layouts and descriptor bindings reusable across shaders; g_sh_mu protects this cache too.
static VkDescriptorSetLayout shader_layout(const VkDescriptorSetLayoutBinding *b, uint32_t n) {
    struct { uint32_t n, b[96][4]; } k = {.n = n};
    static nvn_hmap cache = {.klen = sizeof k};
    for (uint32_t i = 0; i < n; i++) {
        uint32_t j = i;
        while (j && k.b[j - 1][0] > b[i].binding) { memcpy(k.b[j], k.b[j - 1], sizeof k.b[j]); j--; }
        k.b[j][0] = b[i].binding; k.b[j][1] = b[i].descriptorType; k.b[j][2] = b[i].descriptorCount; k.b[j][3] = b[i].stageFlags;
    }
    VkDescriptorSetLayout layout = nvn_hm_get(&cache, &k);
    if (!layout) {
        VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, NULL, 0, n, b};
        VKCHK(vkCreateDescriptorSetLayout(V.dev, &li, NULL, &layout));
        void vk_dsl_register(VkDescriptorSetLayout l, const VkDescriptorSetLayoutBinding *b, uint32_t n); vk_dsl_register(layout, b, n);
        nvn_hm_put(&cache, &k, layout);
    }
    return layout;
}
static vkshader_t *vk_shader_q(uint64_t key, int stage, int quiet);
vkshader_t *vk_shader(uint64_t key, int stage) { return vk_shader_q(key, stage, 0); }
// A geometry shader's input primitive is fixed when it is translated, and Maxwell's shader header doesn't give it: shader_vk.py translates each geometry shader for
// triangles under its own key and for the other four kinds under derived keys. Read as triangles, the points Xenoblade Chronicles 3's particle updates draw were taken
// three at a time (Vulkan leaves a mismatch undefined), and the particles' records came out wrong: no husk particles, send-off particles or item orbs
vkshader_t *vk_shader_gs_topo(vkshader_t *gs, VkPrimitiveTopology topo) {
    int t;
    switch (topo) {
    case VK_PRIMITIVE_TOPOLOGY_POINT_LIST: t = 0; break;
    case VK_PRIMITIVE_TOPOLOGY_LINE_LIST: case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP: t = 1; break;
    case VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY: case VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY: t = 2; break;
    case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY: case VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY: t = 4; break;
    default: return gs;   // triangles (lists, strips, fans): the shader's own translation
    }
    if (!gs) return gs;
    vkshader_t *v = vk_shader_q(gs->key ^ ((uint64_t)(t + 1) * 0x9E3779B97F4A7C15ull), 2, 1);
    { static int n; if (n < 8) { n++; VKLOG("geometry shader %016llx drawn with topology %d: %s", (unsigned long long)gs->key, (int)topo, v ? "its translation for that input" : "[RED] no translation for that input in the bundle, the triangles one"); } }
    if (!v) return gs;
    v->xfb = gs->xfb; memcpy(v->xfb_stride, gs->xfb_stride, sizeof v->xfb_stride);
    return v;
}
static vkshader_t *vk_shader_q(uint64_t key, int stage, int quiet) {
    bundle_auto();
    struct { uint64_t key; uint64_t stage; } hk = {key, (uint64_t)stage};
    pthread_mutex_lock(&g_sh_mu);
    vkshader_t *s = nvn_hm_get(&g_shaders, &hk);
    if (s) { pthread_mutex_unlock(&g_sh_mu); return s == (void *)1 ? NULL : s; }
    const bent *e = g_bundle ? find(key) : NULL;
    if (!e) { nvn_hm_put(&g_shaders, &hk, (void *)1); pthread_mutex_unlock(&g_sh_mu);
              static int n; if (!quiet && n++ < 16) VKLOG("[RED] shader %016llx (stage %d) is not in the bundle", (unsigned long long)key, stage); return NULL; }
    pthread_mutex_unlock(&g_sh_mu);
    uint32_t nw = 0, *w = bundle_spv(e, &nw);   // copied or decompressed outside the lock
    pthread_mutex_lock(&g_sh_mu);
    if ((s = nvn_hm_get(&g_shaders, &hk))) { pthread_mutex_unlock(&g_sh_mu); free(w); return s == (void *)1 ? NULL : s; }   // another thread made it meanwhile
    if (!w) { nvn_hm_put(&g_shaders, &hk, (void *)1); pthread_mutex_unlock(&g_sh_mu); return NULL; }
    // reflection
    const uint8_t *r = g_bundle + e->refl_off; uint32_t hdr[5]; memcpy(hdr, r, 20);
    // Counts must fit this record, not merely the mapped file; widen before multiplying.
    if (20 + 20ull * hdr[0] + hdr[1] > e->refl_len) {
        VKLOG("[RED] shader %016llx: reflection exceeds its record: left out as if missing", (unsigned long long)key);
        free(w); nvn_hm_put(&g_shaders, &hk, (void *)1); pthread_mutex_unlock(&g_sh_mu); return NULL;
    }
    s = calloc(1, sizeof *s); s->key = key; s->stage = stage; s->set = set_of(stage);
    s->nbind = (int)hdr[0]; s->c1_len = hdr[1]; memcpy(s->local, hdr + 2, 12);
    s->b = (const dmsv_bind *)(r + 20); s->c1 = r + 20 + (size_t)20 * s->nbind;
    // SPIR-V with the stage's set
    int f64_used = 0; uint32_t xb = 4;
    for (uint32_t i = 5; i < nw;) { uint32_t n = w[i] >> 16, op = w[i] & 0xffff; if (!n) break; if (op == 71 && n >= 4 && w[i + 2] == 34) w[i + 3] = (uint32_t)s->set;   // OpDecorate DescriptorSet
        if (op == 22 && n == 3 && w[i + 2] == 64) f64_used = 1;   // OpTypeFloat 64
        if (op == 16 && n >= 3 && w[i + 2] == 11) s->xfb = 1;     // OpExecutionMode Xfb: a vertex shader that captures transform feedback (shader_vk.py xfb_layout)
        if (op == 16 && n >= 3 && (w[i + 2] == 12 || w[i + 2] == 14 || w[i + 2] == 15)) s->depth_repl = 1;   // OpExecutionMode DepthReplacing / DepthGreater / DepthLess
        // each buffer's stride: the translator decorates an output XfbBuffer b, then XfbStride s (OpDecorate, or OpMemberDecorate for gl_Position's block)
        { uint32_t d = op == 71 && n >= 4 ? w[i + 2] : op == 72 && n >= 5 ? w[i + 3] : 0, v = op == 71 ? w[i + 3] : op == 72 && n >= 5 ? w[i + 4] : 0;
          if (d == 36) xb = v; else if (d == 37 && xb < 4) s->xfb_stride[xb] = v; }
        i += n; }
    // without VK_EXT_transform_feedback the capture declarations would make the module invalid: they are dropped (the capture's draws then write nothing, as before)
    if (s->xfb && !V.has_xfb) { uint32_t o = 5;
        for (uint32_t i = 5; i < nw;) { uint32_t n = w[i] >> 16, op = w[i] & 0xffff; if (!n || i + n > nw) { while (i < nw) w[o++] = w[i++]; break; }
            int drop = (op == 17 && n == 2 && w[i + 1] == 53) || (op == 16 && n >= 3 && w[i + 2] == 11) ||   // OpCapability TransformFeedback, OpExecutionMode Xfb
                       (op == 71 && n >= 3 && (w[i + 2] == 36 || w[i + 2] == 37)) || (op == 72 && n >= 4 && (w[i + 3] == 36 || w[i + 3] == 37));   // XfbBuffer / XfbStride
            if (drop) i += n; else for (uint32_t k = 0; k < n; k++) w[o++] = w[i++]; }
        nw = o; s->xfb = 0; VKRED_ONCE(90, "the device has no transform feedback: shaders that capture it run without"); }
    // the translator declares Float64 in every shader; the device has shaderFloat64 off (Adreno has none), which makes the declaration invalid: when the
    // shader has no 64-bit float type it becomes a second Shader declaration
    if (!f64_used) for (uint32_t i = 5; i < nw;) { uint32_t n = w[i] >> 16, op = w[i] & 0xffff; if (!n || op != 17) break; if (n == 2 && w[i + 1] == 10) w[i + 1] = 1; i += n; }
    // the translator declares fragment shader interlock in every pixel shader; the device has no VK_EXT_fragment_shader_interlock: when the shader uses no
    // interlock instruction, its OpCapability and OpExtension are dropped
    { int used = 0; for (uint32_t i = 5; i < nw;) { uint32_t n = w[i] >> 16, op = w[i] & 0xffff; if (!n) break; if (op == 5364 || op == 5365) used = 1; i += n; }   // OpBegin/EndInvocationInterlockEXT
      if (!used) { uint32_t o = 5;
        for (uint32_t i = 5; i < nw;) { uint32_t n = w[i] >> 16, op = w[i] & 0xffff; if (!n || i + n > nw) { while (i < nw) w[o++] = w[i++]; break; }
            int drop = (op == 17 && n == 2 && (w[i + 1] == 5378 || w[i + 1] == 5363 || w[i + 1] == 5372)) ||   // FragmentShader{Pixel,Sample,ShadingRate}InterlockEXT
                       (op == 10 && !memcmp(&w[i + 1], "SPV_EXT_fragment_shader_interlock", 33));
            if (drop) i += n; else for (uint32_t k = 0; k < n; k++) w[o++] = w[i++]; }
        nw = o; } }
    // DM_VK_UBO_COMPONENT=1 (start-up; a game profile's android.tsv env row): fragment shaders' uniform buffer loads that pick a vector component at a run-time
    // index load the whole vector and take the component with OpVectorExtractDynamic (gfx_vk_ubo_comp.c). Turnip (Mesa, vulkan.ad07xx.so) did not give each
    // invocation its own component: Pokémon Violet's lighting drew hair white in waves that also held skin
    // DM_VK_UBO_CONST_COMPONENT=1 (start-up; a profile row), every stage, first: uniform buffer component indices that are constants behind the translator's
    // shifts and function variables become constants, the vector index (root >> s) + c (gfx_vk_ubo_comp.c). Crash Team Racing Nitro-Fueled's skinning vertex
    // shader aa6513a5485a1bc5 reads its bone matrices as 322 single floats at run-time components; its G-buffer pass took ~42 ms of a ~48 ms frame on the Odin 2
    { static int cc = -1; if (cc < 0) { const char *e = getenv("DM_VK_UBO_CONST_COMPONENT"); cc = e && atoi(e) > 0; if (cc) VKLOG("shaders: uniform buffer component indices proven constant made constant (DM_VK_UBO_CONST_COMPONENT)"); }
      uint32_t n2 = 0, sites = 0, *w2 = cc ? spv_ubo_const_component(w, nw, &n2, &sites) : NULL;
      if (w2) { free(w); w = w2; nw = n2; VKLOG("shader %016llx: %u uniform buffer component indices made constant (DM_VK_UBO_CONST_COMPONENT)", (unsigned long long)key, sites); } }
    { static int on = -1; if (on < 0) { const char *e = getenv("DM_VK_UBO_COMPONENT"); on = e && atoi(e); if (on) VKLOG("shaders: uniform buffer components at run-time indices taken from the loaded vector in fragment shaders (DM_VK_UBO_COMPONENT)"); }
      uint32_t n2 = 0, sites = 0, *w2 = on && stage == 1 ? spv_ubo_component(w, nw, &n2, &sites) : NULL;
      if (w2) { free(w); w = w2; nw = n2; VKLOG("shader %016llx: %u uniform buffer components at run-time indices taken from the loaded vector (DM_VK_UBO_COMPONENT)", (unsigned long long)key, sites); } }
    // subgroup operations of a class the stage lacks (not in supportedStages, VUID-RuntimeSpirv-None-06343; a class not in supportedOperations; quad operations outside
    // fragment and compute without quadOperationsInAllStages, -06342): the module runs as subgroups of one invocation (gfx_vk_subgroup.c). On a Retroid Pocket 5
    // (Adreno 650, Turnip: compute alone) Pokemon Pokopia's fragment shader 541aa7b27f1fae4d, the translator's SHFL helper, lost the device at the title screen.
    // Qualcomm's driver on the Y700 (Adreno 830) lists fragment and compute alone too: 12 of Tears of the Kingdom's vertex shaders (ballots) and 1 of Xenoblade
    // Chronicles 3's are rewritten there. DM_VK_SUBGROUP_ONE_LANE=0 (start-up): no module is rewritten, as before, for A/B tests
    static int one_lane = -1; if (one_lane < 0) { const char *e = getenv("DM_VK_SUBGROUP_ONE_LANE"); one_lane = !(e && !atoi(e)); if (!one_lane) VKLOG("subgroups: no one-invocation rewrite (DM_VK_SUBGROUP_ONE_LANE=0)"); }
    if (one_lane) { uint32_t ops = V.sg_stages & stage_flag(stage) ? V.sg_ops : 0; if (stage != 1 && stage != 5 && !V.sg_quad_all) ops &= ~(uint32_t)VK_SUBGROUP_FEATURE_QUAD_BIT;
      char why[64]; uint32_t n2 = 0, *w2 = spv_one_lane(w, nw, ops, &n2, why, sizeof why);
      if (w2) { free(w); w = w2; nw = n2; VKLOG("shader %016llx (stage %d): subgroups of one invocation (the device's subgroup operations in this stage: %#x)", (unsigned long long)key, stage, ops); }
      else if (why[0]) VKLOG("[RED] shader %016llx (stage %d) uses subgroup operations the device lacks in this stage (it has %#x), and %s is not covered by the one-invocation rewrite: left as it is", (unsigned long long)key, stage, ops, why); }
    if (stage == 0) { uint32_t n2 = 0, *w2 = spv_vs_init(w, nw, &n2); if (w2) { free(w); w = w2; nw = n2; } }
    if ((stage == 0 || stage == 4) && !V.has_vp_out) { uint32_t n2 = 0; const char *why; uint32_t *w2 = spv_strip_vpi(w, nw, &n2, &why);
        if (w2) { free(w); w = w2; nw = n2; static int said; if (!said++) VKLOG("shaders: ViewportIndex outputs dropped, every primitive to viewport 0 (no VK_EXT_shader_viewport_index_layer; first: shader %016llx)", (unsigned long long)key); }
        else if (why[0]) VKLOG("[RED] shader %016llx writes ViewportIndex, which the device does not allow (no VK_EXT_shader_viewport_index_layer), and its ViewportIndex output is %s: left as it is, so it may draw nothing", (unsigned long long)key, why); }
    // Maxwell's FMNMX returns the operand that is a number when the other is NaN, and its saturate turns NaN into 0 (IEEE minNum / maxNum, as Metal's fmin / fmax).
    // The translator emits GLSL.std.450 FMin / FMax / FClamp, whose result is undefined for a NaN operand, and Adreno passes the NaN on: their NaN-aware forms NMin /
    // NMax / NClamp give Maxwell's results. Xenoblade Chronicles 3's fur pixel shaders (4fd6e9e891e821cf, f8cc7339c930dc07) take max(0, sqrt(1 - x² - y²)) of
    // their fur direction texels; where x² + y² is just over 1 the NaN went through, the whole fur vector became NaN and its saturate 0, which the motion blur
    // reads as full speed down-left: the Nopons' fur smeared over their faces (the Mac and Eden: clean). DM_VK_NAN_MINMAX=0 (start-up, A/B): as translated
    { static int on = -1; if (on < 0) { const char *e = getenv("DM_VK_NAN_MINMAX"); on = !(e && !strcmp(e, "0")); }
      uint32_t glsl = 0;
      for (uint32_t i = 5; on && i < nw;) { uint32_t n = w[i] >> 16, op = w[i] & 0xffff; if (!n || i + n > nw) break;
          if (op == 11 && n >= 3 && !memcmp(&w[i + 2], "GLSL.std.450", 12)) glsl = w[i + 1];   // OpExtInstImport
          else if (op == 12 && n >= 5 && glsl && w[i + 3] == glsl) { uint32_t *x = &w[i + 4];   // OpExtInst: FMin 37 → NMin 79, FMax 40 → NMax 80, FClamp 43 → NClamp 81
              if (*x == 37) *x = 79; else if (*x == 40) *x = 80; else if (*x == 43) *x = 81; }
          i += n; } }
    if (vk_quirk(VQ_S2F_MASK)) { uint32_t n2 = 0, sites = 0, *w2 = spv_s2f_mask(w, nw, &n2, &sites);
        if (w2) { free(w); w = w2; nw = n2; static int said; if (!said++) VKLOG("shaders: float(select(b, -1, 0)) rewritten as a float select (quirk s2f_mask; shader %016llx: %u)", (unsigned long long)key, sites); } }
    if (vk_quirk(VQ_UNORM_TRUNC)) { uint32_t n2 = 0, sites = 0, *w2 = spv_unorm_trunc(w, nw, &n2, &sites);
        if (w2) { free(w); w = w2; nw = n2; static int said; if (said++ < 24) VKLOG("shader %016llx: %u trunc / floor of texel * 255 biased by 0.25 (quirk unorm_trunc)", (unsigned long long)key, sites); } }
    spv_io_locs(w, nw, &s->in_locs, &s->out_locs);
    VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, (size_t)nw * 4, w};
    VkResult vr = vkCreateShaderModule(V.dev, &ci, NULL, &s->mod); s->spv = w; s->nspv = nw;
    if (vr) { VKLOG("[RED] shader %016llx: vkCreateShaderModule %d", (unsigned long long)key, vr); free(w); free(s); nvn_hm_put(&g_shaders, &hk, (void *)1); pthread_mutex_unlock(&g_sh_mu); return NULL; }
    // descriptor set layout: one entry per binding
    // The game's constant buffers and the driver segment are dynamic uniform buffers: their offset is given when the set is bound, so a set matches any draw's
    // with the same buffers (Unity updates a constant buffer before nearly every draw, and each update is a shadow at a new offset: NEO made a new set for
    // 94% of its draws, 5 ms a frame). Up to half the device's limit per stage, as the vertex and fragment sets share a pipeline layout. DM_VK_DYN_UBO=0: none.
    static int dyn_on = -1; if (dyn_on < 0) { const char *e = getenv("DM_VK_DYN_UBO"); dyn_on = !(e && !atoi(e)); }
    uint32_t dynmax = dyn_on ? V.props.limits.maxDescriptorSetUniformBuffersDynamic / 2 : 0;
    VkDescriptorSetLayoutBinding lb[96]; uint32_t nl = 0;
    for (int i = 0; i < s->nbind && nl < 96; i++) {
        const dmsv_bind *b = &s->b[i];
        int dyn = b->desc == RD_UBO && (b->kind == RK_CBUF || b->kind == RK_DRV) && b->count == 1 && (uint32_t)s->ndyn < dynmax;
        s->dyn[i] = (uint8_t)dyn; s->ndyn += dyn;
        lb[nl++] = (VkDescriptorSetLayoutBinding){b->binding, dyn ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC : desc_type(b->desc), b->count ? b->count : 32, stage_flag(stage), NULL};
    }
    s->dsl = shader_layout(lb, nl);
    nvn_hm_put(&g_shaders, &hk, s);
    pthread_mutex_unlock(&g_sh_mu);
    return s;
}
// Integer texels. Maxwell's texture instructions return the texel's 32-bit words as they are, and the shader decides what they mean; the translator declares
// every sampled image as float, which matches only float views. A view of an integer format, or the stencil of a depth-stencil texture (DepthStencilMode
// STENCIL), must be read through a uint / int image in Vulkan, and Adreno converts the value otherwise. Xenoblade Chronicles 3 tags each pixel's material
// for its lighting from the stencil's bit 3 (shader 094f4afb9c876459 tests the raw word & 8): read as float, every tag was 0 and the lit scene was black.
// A variant of the module retypes those bindings' images to uint / int and bitcasts each texel read back to float, which gives the shader the raw words.
// Storage texel buffers too: a store (OpImageWrite) of a vec4 of floats into a retyped image is bitcast to the integer type first, so the words land as written.
// Final Fantasy Resonance (Unreal Engine 5.6) builds its particle index tables in R32UI buffers its compute shaders write through float images (812650f2ed1cba0d
// stores four floats of a uniform buffer); through the R32_UINT views its battle's haze and dust sprites (vertex shader fb570ef861debd17) drew nothing, with the
// variant they draw (a frame with that shader left out differs in those areas)
typedef struct { const uint32_t *w; uint32_t fn, bound, *at, *nt, nnt; struct { uint32_t old, kind, id; } map[64]; int nmap; } spvi;
static uint32_t spvi_find(const uint32_t *a, uint32_t lo, uint32_t hi, uint32_t op, const uint32_t *ops, uint32_t nops) {   // a declaration op with these operands (after the result id)
    for (uint32_t j = lo; j < hi;) { uint32_t m = a[j] >> 16; if (!m) break; if ((a[j] & 0xffff) == op && m == nops + 2 && !memcmp(&a[j + 2], ops, nops * 4)) return a[j + 1]; j += m; }
    return 0;
}
static uint32_t spvi_decl(spvi *c, uint32_t op, const uint32_t *ops, uint32_t nops, int reuse) {   // an existing declaration, or a new one
    uint32_t id = reuse ? spvi_find(c->w, 5, c->fn, op, ops, nops) : 0; if (!id && reuse) id = spvi_find(c->nt, 0, c->nnt, op, ops, nops);
    if (id || c->nnt + nops + 2 > 4096) return id;
    id = c->bound++; c->nt[c->nnt++] = (nops + 2) << 16 | op; c->nt[c->nnt++] = id; memcpy(&c->nt[c->nnt], ops, nops * 4); c->nnt += nops; return id;
}
static uint32_t spvi_scalar(spvi *c, uint32_t k) { uint32_t o[2] = {32, k - 1}; return spvi_decl(c, 21, o, 2, 1); }   // OpTypeInt 32, unsigned (kind 1) / signed (2)
static uint32_t spvi_vec4(spvi *c, uint32_t k) { uint32_t o[2] = {spvi_scalar(c, k), 4}; return spvi_decl(c, 23, o, 2, 1); }
// the type for old with its image's sampled type made uint / int: images, sampled images, arrays of them, pointers to those
static uint32_t spvi_type(spvi *c, uint32_t old, uint32_t k) {
    for (int j = 0; j < c->nmap; j++) if (c->map[j].old == old && c->map[j].kind == k) return c->map[j].id;
    uint32_t i = old < c->bound ? c->at[old] : 0; if (!i) return 0;
    uint32_t n = c->w[i] >> 16, op = c->w[i] & 0xffff, d[12]; if (n > 12 || n < 3) return 0; memcpy(d, &c->w[i + 2], (n - 2) * 4);
    if (op == 25) d[0] = spvi_scalar(c, k);                                                                          // OpTypeImage: the sampled type
    else if (op == 27 || op == 28 || op == 29) { if (!(d[0] = spvi_type(c, d[0], k))) return 0; }                  // OpTypeSampledImage, OpTypeArray, OpTypeRuntimeArray
    else if (op == 32 && n == 4) { if (!(d[1] = spvi_type(c, d[1], k))) return 0; }                                // OpTypePointer
    else return 0;
    uint32_t id = spvi_decl(c, op, d, n - 2, op != 28 && op != 29); if (!id) return 0;
    if (c->nmap < 64) c->map[c->nmap++] = (typeof(c->map[0])){old, k, id};
    return id;
}
static uint32_t *spv_int_images(const uint32_t *w, uint32_t nw, const uint16_t *bind, const uint8_t *kind, int nb, uint32_t *onw) {
    spvi c = {.w = w, .fn = nw, .bound = w[3]};
    for (uint32_t i = 5; i < nw;) { uint32_t n = w[i] >> 16; if (!n) return NULL; if ((w[i] & 0xffff) == 54) { c.fn = i; break; } i += n; }   // the first OpFunction
    uint32_t base = c.bound; c.at = calloc(base, sizeof *c.at); c.nt = malloc(4096 * 4);
    uint8_t *taint = calloc(base, 1);   // ids that are (pointers to) the retyped images: their kind
    for (uint32_t i = 5; i < c.fn;) { uint32_t n = w[i] >> 16, op = w[i] & 0xffff;
        if (op >= 19 && op <= 39 && w[i + 1] < base) c.at[w[i + 1]] = i;   // OpType*
        if (op == 71 && n >= 4 && w[i + 2] == 33) for (int k = 0; k < nb; k++) if (w[i + 3] == bind[k] && w[i + 1] < base) taint[w[i + 1]] = kind[k];   // OpDecorate Binding
        i += n; }
    // the functions, rewritten apart: every new type they need is known before the declarations are written
    uint32_t *fb = malloc(((size_t)(nw - c.fn) * 2 + 16) * 4), nf = 0, *mv = malloc(1024 * 4), nmv = 0; int ok = 1;
    for (uint32_t i = 5; i < c.fn && ok;) { uint32_t n = w[i] >> 16;   // the retyped variables, with their new pointer types
        if ((w[i] & 0xffff) == 59 && w[i + 2] < base && taint[w[i + 2]]) { uint32_t t = spvi_type(&c, w[i + 1], taint[w[i + 2]]); if (!t || nmv + n > 1024) ok = 0; else { memcpy(&mv[nmv], &w[i], n * 4); mv[nmv + 1] = t; nmv += n; } }
        i += n; }
    for (uint32_t i = c.fn; i < nw && ok;) { uint32_t n = w[i] >> 16, op = w[i] & 0xffff; if (!n) { ok = 0; break; }
        uint32_t *x = &fb[nf]; memcpy(x, &w[i], n * 4); nf += n;
        uint32_t src = n >= 4 ? w[i + 3] : 0, k = src && src < base ? taint[src] : 0;
        if (op == 99 && n >= 4 && w[i + 1] < base && taint[w[i + 1]]) {   // ImageWrite image coord texel: the texel (a vec4 of floats) bitcast to the integer vec4
            uint32_t kk = taint[w[i + 1]], tx = w[i + 3], tt = 0;
            for (uint32_t j = c.fn; j < nw;) { uint32_t m = w[j] >> 16; if (!m) break; if (m >= 3 && w[j + 2] == tx && (w[j] & 0xffff) != 71 && (w[j] & 0xffff) != 72) { tt = w[j + 1]; break; } j += m; }
            uint32_t ti = tt && tt < base ? c.at[tt] : 0, ci = ti && (w[ti] & 0xffff) == 23 && w[ti] >> 16 == 4 && w[ti + 3] == 4 && w[ti + 2] < base ? c.at[w[ti + 2]] : 0;
            if (ci && (w[ci] & 0xffff) == 21) { i += n; continue; }   // integer texels already (an image the translator typed uint): as it is
            if (!ci || (w[ci] & 0xffff) != 22 || w[ci + 2] != 32) { ok = 0; break; }   // not a vec4 of 32-bit floats: no variant
            uint32_t r2 = c.bound++; nf -= n; fb[nf++] = 4u << 16 | 124; fb[nf++] = spvi_vec4(&c, kk); fb[nf++] = r2; fb[nf++] = tx;   // OpBitcast
            x = &fb[nf]; memcpy(x, &w[i], n * 4); x[3] = r2; nf += n;
        } else if (k && (op == 61 || op == 65 || op == 66 || op == 83 || op == 100 || op == 86)) {   // Load, AccessChain, InBoundsAccessChain, CopyObject, Image, SampledImage
            uint32_t t = spvi_type(&c, x[1], k); if (!t) { ok = 0; break; } x[1] = t; if (x[2] < base) taint[x[2]] = (uint8_t)k;
        } else if (k && (op == 87 || op == 88 || op == 91 || op == 92 || op == 95 || op == 96 || op == 98)) {   // Sample{Implicit,Explicit}Lod, SampleProj*, Fetch, Gather, Read: a vec4 of the integer type, bitcast back
            uint32_t ft = x[1], r = x[2], r2 = c.bound++; x[1] = spvi_vec4(&c, k); x[2] = r2;
            fb[nf++] = 4u << 16 | 124; fb[nf++] = ft; fb[nf++] = r; fb[nf++] = r2;   // OpBitcast
        }
        i += n; }
    uint32_t *o = NULL, no = 5;
    if (ok && c.nnt < 4096) {
        o = malloc(((size_t)c.fn + c.nnt + nmv + nf + 8) * 4); memcpy(o, w, 20); o[3] = c.bound;
        for (uint32_t i = 5; i < c.fn;) { uint32_t n = w[i] >> 16; if (!((w[i] & 0xffff) == 59 && w[i + 2] < base && taint[w[i + 2]])) { memcpy(&o[no], &w[i], n * 4); no += n; } i += n; }
        memcpy(&o[no], c.nt, c.nnt * 4); no += c.nnt; memcpy(&o[no], mv, nmv * 4); no += nmv; memcpy(&o[no], fb, nf * 4); no += nf;
        *onw = no;
    }
    free(c.at); free(c.nt); free(taint); free(fb); free(mv);
    return o;
}
// Declared colour classes, independent of attachment state. Multiple Component/Index exports
// at one location contribute separately; a location is unchanged only when every export agrees.
static uint32_t spv_color_class(const uint32_t *w, const uint32_t *at, uint32_t type) {
    uint32_t i = at[type], op = w[i] & 0xffff;
    if (op == 22) return 1;
    if (op == 21) return w[i + 3] ? 3 : 2;
    if (op == 23 || op == 24 || op == 28 || op == 29) return spv_color_class(w, at, w[i + 2]);
    if (op == 32) return spv_color_class(w, at, w[i + 3]);
    return 0;
}
static void spv_color_classes(const uint32_t *w, uint32_t nw, uint32_t classes[3]) {
    uint32_t *at = calloc(w[3], 4), *loc = calloc(w[3], 4);
    uint32_t fn = nw;
    for (uint32_t i = 5; i < nw;) { uint32_t n = w[i] >> 16, op = w[i] & 0xffff;
        if (op == 54) { fn = i; break; }
        if (op >= 19 && op <= 39) at[w[i + 1]] = i;
        if (op == 71 && n == 4 && w[i + 2] == 30 && w[i + 3] < 8) loc[w[i + 1]] = w[i + 3] + 1;
        i += n;
    }
    for (uint32_t i = 5; i < fn;) { uint32_t n = w[i] >> 16;
        if ((w[i] & 0xffff) == 59 && w[i + 3] == 3) {
            uint32_t id = w[i + 2], type = w[at[w[i + 1]] + 3], k = spv_color_class(w, at, type);
            if (loc[id] && k) classes[k - 1] |= 1u << (loc[id] - 1);
            // Interface-block members may carry Location instead of the variable.
            if ((w[at[type]] & 0xffff) == 30) for (uint32_t j = 5; j < fn;) { uint32_t m = w[j] >> 16;
                if ((w[j] & 0xffff) == 72 && m == 5 && w[j + 1] == type && w[j + 3] == 30 && w[j + 4] < 8) {
                    k = spv_color_class(w, at, w[at[type] + 2 + w[j + 2]]);
                    if (k) classes[k - 1] |= 1u << w[j + 4];
                }
                j += m;
            }
        }
        i += n;
    }
    free(at); free(loc);
}
static uint32_t color_mismatch(const uint32_t classes[3], uint32_t colors, int dual) {
    uint32_t result = 0;
    for (uint32_t l = 0; l < 8; l++) {
        uint32_t k = colors >> (2 * l) & 3, exports = 0;
        for (uint32_t c = 0; c < 3; c++) if (classes[c] >> l & 1 || (dual && !l && (classes[c] & 2))) exports |= 1u << (c + 1);
        if (dual && l == 1) continue;
        if (k && (exports & ~(1u << k))) result |= k << (2 * l);
    }
    return result;
}
// Maxwell exports register bits in the attachment's class (nxnative's typed-output contract).
// Keep shader arithmetic and component writes unchanged in private variables, exporting their bits
// to fresh Output variables at the fragment entry point's returns. Builtins and inactive colours stay as-is.
static uint32_t *spv_color_outputs(const uint32_t *w, uint32_t nw, uint32_t colors, uint32_t *onw) {
    spvi c = {.w = w, .fn = nw, .bound = w[3]};
    uint32_t base = c.bound, ep = 0, epfn = 0, firsttype = 0;
    c.at = calloc(base, sizeof *c.at); c.nt = malloc(4096 * 4);
    uint32_t *loc = calloc(base, 4), *priv = calloc(base, 4);
    struct { uint32_t old, id, type, value, ptr; } *out = calloc(base, sizeof *out); int no = 0, ok = 1;
    for (uint32_t i = 5; i < nw;) {
        uint32_t n = w[i] >> 16, op = w[i] & 0xffff;
        if (!n || i + n > nw) { ok = 0; break; }
        if (op == 54) { c.fn = i; break; }
        if (op == 15) { if (ep || n < 4 || w[i + 1] != 4) { ok = 0; break; } ep = i; epfn = w[i + 2]; }
        if (op == 71 && n == 4 && w[i + 2] == 30 && w[i + 1] < base && w[i + 3] < 8) loc[w[i + 1]] = w[i + 3] + 1;
        // The translator emits standalone scalar/vector colours, not location-decorated interface blocks.
        if (op == 72 && n >= 4 && w[i + 3] == 30) { ok = 0; break; }
        if (op >= 19 && op <= 39 && w[i + 1] < base) c.at[w[i + 1]] = i;
        if (!firsttype && ((op >= 19 && op <= 52) || op == 59)) firsttype = i;
        i += n;
    }
    for (uint32_t i = 5; i < c.fn && ok;) {
        uint32_t n = w[i] >> 16, op = w[i] & 0xffff;
        if (op == 59 && n >= 4 && w[i + 3] == 3 && w[i + 2] < base && loc[w[i + 2]]) {
            uint32_t id = w[i + 2], k = colors >> (2 * (loc[id] - 1)) & 3;
            if (k) {
                uint32_t pi = c.at[w[i + 1]], type = pi ? w[pi + 3] : 0, ti = type < base ? c.at[type] : 0;
                uint32_t scalar = ti && (w[ti] & 0xffff) == 23 ? w[ti + 2] : type, si = scalar < base ? c.at[scalar] : 0;
                if (!si || ((w[si] & 0xffff) != 21 && (w[si] & 0xffff) != 22) || w[si + 2] != 32) { ok = 0; break; }
                uint32_t sk = (w[si] & 0xffff) == 22 ? 1 : w[si + 3] ? 3 : 2;
                if (sk != k) {
                    uint32_t fops[1] = {32}, target = k == 1 ? spvi_decl(&c, 22, fops, 1, 1) : spvi_scalar(&c, k - 1);
                    if (scalar != type) { uint32_t vops[2] = {target, w[ti + 3]}; target = spvi_decl(&c, 23, vops, 2, 1); }
                    uint32_t pops[2] = {6, type}, private_ptr = spvi_decl(&c, 32, pops, 2, 1);
                    pops[0] = 3; pops[1] = target; uint32_t output_ptr = spvi_decl(&c, 32, pops, 2, 1);
                    if (!target || !private_ptr || !output_ptr) { ok = 0; break; }
                    priv[id] = private_ptr;
                    out[no++] = (typeof(out[0])){id, c.bound++, target, type, output_ptr};
                }
            }
        }
        i += n;
    }
    uint32_t returns = 0; for (uint32_t i = c.fn; i < nw && ok;) { uint32_t n = w[i] >> 16; if (!n || i + n > nw) { ok = 0; break; } returns += (w[i] & 0xffff) == 253; i += n; }
    uint32_t *fb = malloc(((size_t)(nw - c.fn) + (size_t)returns * no * 11 + 16) * 4), nf = 0; int in_ep = 0;
    for (uint32_t i = c.fn; i < nw && ok;) {
        uint32_t n = w[i] >> 16, op = w[i] & 0xffff;
        if (!n || i + n > nw) { ok = 0; break; }
        if (op == 54) in_ep = w[i + 2] == epfn; else if (op == 56) in_ep = 0;
        if (op == 253 && in_ep) for (int j = 0; j < no; j++) {
            uint32_t load = c.bound++, bits = c.bound++;
            uint32_t x[] = {4u << 16 | 61, out[j].value, load, out[j].old,
                            4u << 16 | 124, out[j].type, bits, load, 3u << 16 | 62, out[j].id, bits};
            memcpy(&fb[nf], x, sizeof x); nf += 11;
        }
        uint32_t *x = &fb[nf]; memcpy(x, &w[i], n * 4); nf += n;
        if ((op == 65 || op == 66 || op == 83) && n >= 4 && w[i + 3] < base && priv[w[i + 3]]) {
            uint32_t pi = c.at[w[i + 1]], pops[2] = {6, pi ? w[pi + 3] : 0};
            if (!pi || (w[pi] & 0xffff) != 32 || w[i + 2] >= base || !(x[1] = spvi_decl(&c, 32, pops, 2, 1))) { ok = 0; break; }
            priv[w[i + 2]] = x[1];
        } else if (op == 57 || op == 63 || op == 64 || op == 67 || op == 70 || op == 169 || op == 245 || (op >= 227 && op <= 242)) {
            // Pointer escape (calls, phi/select, pointer arithmetic, etc.) needs a different rewrite.
            uint32_t first = op == 63 || op == 64 || op == 228 ? 1 : 3;
            uint32_t end = op == 63 || op == 64 ? (op == 63 ? 3 : 4) : n;
            for (uint32_t j = first; j < end; j++) {
                if (op == 245 && !(j & 1)) continue;   // Phi's parent labels are not pointer values.
                if (w[i + j] < base && priv[w[i + j]]) { ok = 0; break; }
            }
        }
        i += n;
    }
    uint32_t *o = NULL, nn = 5;
    if (ok && ep && firsttype && c.fn < nw && c.nnt < 4096) {
        o = malloc(((size_t)c.fn * 2 + c.nnt + nf + (size_t)no * 5 + 16) * 4); memcpy(o, w, 20); o[3] = c.bound;
        for (uint32_t i = 5; i < c.fn;) {
            uint32_t n = w[i] >> 16, op = w[i] & 0xffff;
            if (i == firsttype) for (uint32_t j = 5; j < c.fn;) { uint32_t m = w[j] >> 16;
                if ((w[j] & 0xffff) == 71) for (int k = 0; k < no; k++) if (w[j + 1] == out[k].old) { memcpy(&o[nn], &w[j], m * 4); o[nn + 1] = out[k].id; nn += m; }
                j += m;
            }
            if (op == 71 && w[i + 1] < base && priv[w[i + 1]]) { i += n; continue; }
            if (i == ep) {
                uint32_t start = nn; o[nn++] = w[i]; o[nn++] = w[i + 1]; o[nn++] = w[i + 2];
                uint32_t j = 3; while (j < n) { uint32_t v = w[i + j++]; o[nn++] = v; if (!(v & 0xff000000) || !(v & 0xff0000) || !(v & 0xff00) || !(v & 0xff)) break; }
                for (; j < n; j++) { uint32_t id = w[i + j]; if (id < base && priv[id] && w[1] < 0x10400) continue; o[nn++] = id; }
                for (int k = 0; k < no; k++) o[nn++] = out[k].id;
                o[start] = (nn - start) << 16 | 15;
            } else if (op != 59) { memcpy(&o[nn], &w[i], n * 4); nn += n; }
            i += n;
        }
        memcpy(&o[nn], c.nt, c.nnt * 4); nn += c.nnt;
        for (uint32_t i = 5; i < c.fn;) { uint32_t n = w[i] >> 16;
            if ((w[i] & 0xffff) == 59) { memcpy(&o[nn], &w[i], n * 4); if (w[i + 2] < base && priv[w[i + 2]]) { o[nn + 1] = priv[w[i + 2]]; o[nn + 3] = 6; } nn += n; }
            i += n;
        }
        for (int j = 0; j < no; j++) { uint32_t x[] = {4u << 16 | 59, out[j].ptr, out[j].id, 3}; memcpy(&o[nn], x, sizeof x); nn += 4; }
        memcpy(&o[nn], fb, nf * 4); nn += nf; *onw = nn;
    }
    free(c.at); free(c.nt); free(loc); free(priv); free(fb); free(out);
    return o;
}
// A variant of a fragment shader that writes gl_FragDepth = gl_FragCoord.z before each return of its entry point (DepthReplacing): the same depth, tested after the
// shader instead of by Adreno's early culling (gfx_vk_exec.c fdz says when). NULL when the shader writes its depth already or the module is not as expected
static uint32_t *spv_frag_depth(const uint32_t *w, uint32_t nw, uint32_t *onw) {
    spvi c = {.w = w, .fn = nw, .bound = w[3]};
    uint32_t ep = 0, epfn = 0, firsttype = 0, coord = 0, c2 = 0;
    for (uint32_t i = 5; i < nw;) { uint32_t n = w[i] >> 16, op = w[i] & 0xffff; if (!n || i + n > nw) return NULL;
        if (op == 15) { if (ep || n < 3 || w[i + 1] != 4) return NULL; ep = i; epfn = w[i + 2]; }   // one entry point, a Fragment one
        if (op == 71 && n >= 4 && w[i + 2] == 11 && w[i + 3] == 22) return NULL;   // BuiltIn FragDepth: written already
        if (op == 71 && n >= 4 && w[i + 2] == 11 && w[i + 3] == 15) coord = w[i + 1];   // BuiltIn FragCoord
        if (!firsttype && ((op >= 19 && op <= 39) || (op >= 41 && op <= 52) || op == 59)) firsttype = i;   // the first type, constant or variable: the annotations end here
        if (op == 54) { c.fn = i; break; }   // the first OpFunction
        i += n; }
    if (!ep || !firsttype || c.fn == nw) return NULL;
    c.nt = malloc(4096 * 4);
    uint32_t o32[1] = {32}; uint32_t f32 = spvi_decl(&c, 22, o32, 1, 1), i32 = spvi_scalar(&c, 2);
    uint32_t ov4[2] = {f32, 4}; uint32_t v4 = spvi_decl(&c, 23, ov4, 2, 1);
    uint32_t op1[2] = {1, v4}, op2[2] = {1, f32}, op3[2] = {3, f32}; uint32_t pin4 = spvi_decl(&c, 32, op1, 2, 1), pinf = spvi_decl(&c, 32, op2, 2, 1), poutf = spvi_decl(&c, 32, op3, 2, 1);
    if (!f32 || !i32 || !v4 || !pin4 || !pinf || !poutf || c.nnt + 16 > 4096) { free(c.nt); return NULL; }
    for (uint32_t i = 5; i < c.fn;) { uint32_t n = w[i] >> 16; if ((w[i] & 0xffff) == 43 && n == 4 && w[i + 1] == i32 && w[i + 3] == 2) c2 = w[i + 2]; i += n; }   // OpConstant int 2
    if (!c2) { c2 = c.bound++; c.nt[c.nnt++] = 4u << 16 | 43; c.nt[c.nnt++] = i32; c.nt[c.nnt++] = c2; c.nt[c.nnt++] = 2; }
    int newcoord = !coord; if (newcoord) { coord = c.bound++; c.nt[c.nnt++] = 4u << 16 | 59; c.nt[c.nnt++] = pin4; c.nt[c.nnt++] = coord; c.nt[c.nnt++] = 1; }   // OpVariable Input
    uint32_t dv = c.bound++; c.nt[c.nnt++] = 4u << 16 | 59; c.nt[c.nnt++] = poutf; c.nt[c.nnt++] = dv; c.nt[c.nnt++] = 3;   // OpVariable Output
    uint32_t nret = 0; for (uint32_t i = c.fn; i < nw;) { uint32_t n = w[i] >> 16; if (!n) { free(c.nt); return NULL; } nret += (w[i] & 0xffff) == 253; i += n; }
    uint32_t *o = malloc(((size_t)nw + c.nnt + 16 + 12 * nret) * 4), no = 5; memcpy(o, w, 20);
    for (uint32_t i = 5; i < c.fn;) { uint32_t n = w[i] >> 16;
        if (i == firsttype) { uint32_t d[8] = {4u << 16 | 71, dv, 11, 22, 4u << 16 | 71, coord, 11, 15}; memcpy(&o[no], d, (newcoord ? 8 : 4) * 4); no += newcoord ? 8 : 4; }   // BuiltIn FragDepth (FragCoord)
        if (i == ep) { o[no++] = (n + 1 + newcoord) << 16 | 15; memcpy(&o[no], &w[i + 1], (n - 1) * 4); no += n - 1; o[no++] = dv; if (newcoord) o[no++] = coord;   // the entry point lists them
                       o[no++] = 3u << 16 | 16; o[no++] = epfn; o[no++] = 12; }   // OpExecutionMode DepthReplacing
        else { memcpy(&o[no], &w[i], n * 4); no += n; }
        i += n; }
    memcpy(&o[no], c.nt, c.nnt * 4); no += c.nnt;
    int in_ep = 0;
    for (uint32_t i = c.fn; i < nw;) { uint32_t n = w[i] >> 16, op = w[i] & 0xffff;
        if (op == 54) in_ep = w[i + 2] == epfn; else if (op == 56) in_ep = 0;   // OpFunction / OpFunctionEnd
        if (op == 253 && in_ep) { uint32_t a = c.bound++, b = c.bound++, x[12] = {5u << 16 | 65, pinf, a, coord, c2, 4u << 16 | 61, f32, b, a, 3u << 16 | 62, dv, b};   // AccessChain .z, Load, Store
                                  memcpy(&o[no], x, sizeof x); no += 12; }
        memcpy(&o[no], &w[i], n * 4); no += n; i += n; }
    o[3] = c.bound; *onw = no; free(c.nt); return o;
}
// Separate only GS buffer effects that do not drive its rasterization. User UBOs
// and textures could alias a written buffer, so this first path accepts only the
// host's immutable driver/support/constant segments and direct storage buffers.
int vk_shader_gs_split_ready(vkshader_t *s) {
    if (!s || s->stage != 2 || s->xfb || !s->spv || !V.has_gs_pointsize) return 0;
    pthread_mutex_lock(&g_sh_mu);
    if (s->gs_split) { int ok = s->gs_split == 1; pthread_mutex_unlock(&g_sh_mu); return ok; }
    s->gs_split = 2;
    for (int i = 0; i < s->nbind; i++) {
        int k = s->b[i].kind;
        if (k != RK_SUPPORT && k != RK_DRV && k != RK_C1 && k != RK_SBUF) { pthread_mutex_unlock(&g_sh_mu); return 0; }
    }
    uint32_t nr = 0, ne = 0, *r = NULL, *e = NULL; char why[128];
    r = spv_gs_split(s->spv, s->nspv, 2, &nr, why, sizeof why);
    if (r) e = spv_gs_split(s->spv, s->nspv, 1, &ne, why, sizeof why);
    if (e) {
        // Adreno's GS subgroup includes the physical output-vertex threads. Run
        // guest warp scalarization in singleton groups in the effects pass.
        uint32_t nn = 0, *one = spv_one_lane(e, ne, 0, &nn, why, sizeof why);
        if (one) { free(e); e = one; ne = nn; }
        else if (why[0]) { free(e); e = NULL; }
    }
    if (e && r) {
        VkShaderModuleCreateInfo ei = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, (size_t)ne * 4, e};
        VkShaderModuleCreateInfo ri = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, (size_t)nr * 4, r};
        VkResult a = vkCreateShaderModule(V.dev, &ei, NULL, &s->gs_mod[0]);
        VkResult b = a ? a : vkCreateShaderModule(V.dev, &ri, NULL, &s->gs_mod[1]);
        if (!a && !b) { s->gs_split = 1; VKLOG("geometry shader %016llx: buffer effects separated from rasterization", (unsigned long long)s->key); }
        else { if (s->gs_mod[0]) vkDestroyShaderModule(V.dev, s->gs_mod[0], NULL); if (s->gs_mod[1]) vkDestroyShaderModule(V.dev, s->gs_mod[1], NULL); s->gs_mod[0] = s->gs_mod[1] = VK_NULL_HANDLE; }
    }
    free(e); free(r); int ok = s->gs_split == 1;
    pthread_mutex_unlock(&g_sh_mu); return ok;
}

// DM_VK_SPV_DIR=<dir> with DM_VK_SPV_ALT=1 (live, debugging): pipelines made while it is on use <dir>/<key>.spv in place of the bundle's code where the file
// exists (same bindings), so two compilations of a shader can be compared in one run: the translator's module through spirv-opt, its GLSL through glslc...
static VkShaderModule alt_module(vkshader_t *s) {
    const char *dir = getenv("DM_VK_SPV_DIR"); char path[512]; if (!dir) return s->mod;
    snprintf(path, sizeof path, "%s/%016llx.spv", dir, (unsigned long long)s->key); FILE *f = fopen(path, "rb"); if (!f) return s->mod;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET); uint32_t *w = n > 20 && !(n & 3) ? malloc((size_t)n) : NULL; VkShaderModule m = s->mod;
    if (w && fread(w, 1, (size_t)n, f) == (size_t)n) { VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, (size_t)n, w};
        for (uint32_t i = 5, nw = (uint32_t)(n / 4); i < nw;) { uint32_t k = w[i] >> 16; if (!k) break; if ((w[i] & 0xffff) == 71 && k >= 4 && w[i + 2] == 34) w[i + 3] = (uint32_t)s->set; i += k; }   // the stage's set, as at load
        if (vkCreateShaderModule(V.dev, &ci, NULL, &m)) m = s->mod; else VKLOG("shader %016llx: alternative code from %s", (unsigned long long)s->key, path); }
    free(w); fclose(f); return m;
}
// A fragment shader's dual-source variant (gfx_vk_exec.c pkey dual): its output at location 1 becomes location 0, index 1, the second source of target 0's blend.
// NULL when it has no output at location 1, or outputs past it (one dual-source attachment at most: maxFragmentDualSrcAttachments)
static uint32_t *spv_dual(const uint32_t *w, uint32_t nw, uint32_t *onw) {
    uint32_t bound = w[3], fn = nw, at = 0, v1 = 0; uint8_t *out = calloc(bound, 1); int past = 0;
    for (uint32_t i = 5; i < nw;) { uint32_t n = w[i] >> 16, op = w[i] & 0xffff; if (!n || i + n > nw) { free(out); return NULL; }
        if (op == 54) { fn = i; break; }
        if (op == 59 && n >= 4 && w[i + 3] == 3 && w[i + 2] < bound) out[w[i + 2]] = 1;   // OpVariable ... Output
        i += n; }
    for (uint32_t i = 5; i < fn;) { uint32_t n = w[i] >> 16, op = w[i] & 0xffff;
        if (op == 71 && n == 4 && w[i + 2] == 30 && w[i + 1] < bound && out[w[i + 1]]) { if (w[i + 3] == 1) { at = i; v1 = w[i + 1]; } else if (w[i + 3] > 1) past = 1; }   // Location
        if (op == 71 && n == 4 && w[i + 2] == 32) past = 1;   // an Index already: not a shader this is for
        i += n; }
    free(out);
    if (!at || past) return NULL;
    uint32_t *o = malloc(((size_t)nw + 4) * 4); memcpy(o, w, (size_t)(at + 4) * 4); o[at + 3] = 0;   // Location 1 → 0
    o[at + 4] = 4u << 16 | 71; o[at + 5] = v1; o[at + 6] = 32; o[at + 7] = 1;   // OpDecorate ... Index 1
    memcpy(&o[at + 8], &w[at + 4], (size_t)(nw - at - 4) * 4); *onw = nw + 4;
    return o;
}
// A fragment shader's alpha-test variant (gfx_vk_exec.c pkey atest): NVN's alpha test (nvnColorStateSetAlphaTest / nvnCommandBufferSetAlphaRef) compares the
// alpha of colour output 0 with a reference and discards the fragment when the comparison fails. Vulkan has no fixed-function alpha test, so before each return
// of the entry point the variant loads output 0, compares its .w with the reference (func: NVN's NEVER 1 .. GEQUAL 7) and kills the invocation on failure.
// The reference is the draw's push constant (4 bytes at 0: vk_pipeline_layout, prepare_draw), so a variant and its pipeline serve every value: Ys VIII fades objects
// with the reference (over 140 values in one minute), and each value baked in was a new module and pipeline (109 ms frames).
// NULL when there is no vec4 float output at location 0, or the shader has push constants of its own (the translator emits none)
static uint32_t *spv_alpha_test(const uint32_t *w, uint32_t nw, int func, uint32_t *onw) {
    static const uint16_t cmp[8] = {0, 0, 184, 180, 188, 186, 183, 190};   // LESS FOrdLessThan, EQUAL FOrdEqual, LEQUAL, GREATER, NOTEQUAL FUnordNotEqual, GEQUAL
    if (func < 1 || func > 7) return NULL;
    spvi c = {.w = w, .fn = nw, .bound = w[3]};
    uint32_t ep = 0, epfn = 0, out0 = 0, ptype = 0, deco = 0; uint8_t *out = calloc(w[3], 1);
    for (uint32_t i = 5; i < nw;) { uint32_t n = w[i] >> 16, op = w[i] & 0xffff; if (!n || i + n > nw) { free(out); return NULL; }
        if (op == 15) { if (ep || n < 3 || w[i + 1] != 4) { free(out); return NULL; } ep = i; epfn = w[i + 2]; }   // one entry point, a Fragment one
        if (op == 59 && n >= 4 && w[i + 3] == 3 && w[i + 2] < w[3]) out[w[i + 2]] = 1;   // OpVariable ... Output
        if (op == 59 && n >= 4 && w[i + 3] == 9) { free(out); return NULL; }                  // OpVariable ... PushConstant
        if (op == 54) { c.fn = i; break; }
        i += n; }
    for (uint32_t i = 5; i < c.fn;) { uint32_t n = w[i] >> 16, op = w[i] & 0xffff;
        if (op == 71 && n == 4 && w[i + 2] == 30 && w[i + 3] == 0 && w[i + 1] < w[3] && out[w[i + 1]]) out0 = w[i + 1];   // Location 0
        if (op == 71) deco = i + n;   // after the last OpDecorate: where the push constant block's decorations go
        i += n; }
    free(out);
    if (!ep || !out0 || c.fn == nw) return NULL;
    for (uint32_t i = 5; i < c.fn;) { uint32_t n = w[i] >> 16; if ((w[i] & 0xffff) == 59 && n >= 4 && w[i + 2] == out0) ptype = w[i + 1]; i += n; }
    c.nt = malloc(4096 * 4);
    uint32_t o32[1] = {32}; uint32_t f32 = spvi_decl(&c, 22, o32, 1, 1);
    uint32_t ov4[2] = {f32, 4}; uint32_t v4 = spvi_decl(&c, 23, ov4, 2, 1);
    uint32_t op3[2] = {3, v4}; uint32_t pout4 = spvi_decl(&c, 32, op3, 2, 1);
    uint32_t bt = spvi_decl(&c, 20, o32, 0, 1);   // OpTypeBool
    uint32_t kf = 0, u32 = 0, st = 0, pst = 0, pf = 0, zero = 0, pcv = 0;
    if (func != 1) { u32 = spvi_scalar(&c, 1); st = spvi_decl(&c, 30, &f32, 1, 0);   // struct { float ref; } of its own (it gets decorations)
        uint32_t o9s[2] = {9, st}, o9f[2] = {9, f32}; pst = spvi_decl(&c, 32, o9s, 2, 0); pf = spvi_decl(&c, 32, o9f, 2, 1); }
    if (!f32 || !v4 || !bt || pout4 != ptype || (func != 1 && (!u32 || !st || !pst || !pf)) || c.nnt + 11 > 4096) { free(c.nt); return NULL; }   // output 0 is not a vec4 of floats
    if (func != 1) { zero = c.bound++; pcv = c.bound++;
        c.nt[c.nnt++] = 4u << 16 | 43; c.nt[c.nnt++] = u32; c.nt[c.nnt++] = zero; c.nt[c.nnt++] = 0;     // OpConstant uint 0
        c.nt[c.nnt++] = 4u << 16 | 59; c.nt[c.nnt++] = pst; c.nt[c.nnt++] = pcv; c.nt[c.nnt++] = 9; }    // OpVariable PushConstant
    if (func == 1) { kf = c.bound++; c.nt[c.nnt++] = 3u << 16 | 42; c.nt[c.nnt++] = bt; c.nt[c.nnt++] = kf; }   // NEVER: OpConstantFalse
    uint32_t kill = w[1] >= 0x10600 ? 4416 : 252;   // OpTerminateInvocation from SPIR-V 1.6, OpKill before
    uint32_t nret = 0; for (uint32_t i = c.fn; i < nw;) { uint32_t n = w[i] >> 16; if (!n) { free(c.nt); return NULL; } nret += (w[i] & 0xffff) == 253; i += n; }
    uint32_t *o = malloc(((size_t)nw + 8 + c.nnt + 35 * nret) * 4), no = deco; memcpy(o, w, (size_t)deco * 4);
    if (st) { const uint32_t d[8] = {3u << 16 | 71, st, 2, 5u << 16 | 72, st, 0, 35, 0}; memcpy(&o[no], d, sizeof d); no += 8; }   // OpDecorate Block, OpMemberDecorate 0 Offset 0
    memcpy(&o[no], &w[deco], (size_t)(c.fn - deco) * 4); no += c.fn - deco;
    memcpy(&o[no], c.nt, c.nnt * 4); no += c.nnt;
    int in_ep = 0;
    for (uint32_t i = c.fn; i < nw;) { uint32_t n = w[i] >> 16, op = w[i] & 0xffff;
        if (op == 54) in_ep = w[i + 2] == epfn; else if (op == 56) in_ep = 0;   // OpFunction / OpFunctionEnd
        if (op == 253 && in_ep) {
            uint32_t a = c.bound++, x = c.bound++, cond = kf ? kf : c.bound++, k = c.bound++, m = c.bound++;
            o[no++] = 4u << 16 | 61; o[no++] = v4; o[no++] = a; o[no++] = out0;                       // OpLoad output 0
            if (!kf) { o[no++] = 5u << 16 | 81; o[no++] = f32; o[no++] = x; o[no++] = a; o[no++] = 3;     // OpCompositeExtract .w
                       uint32_t rp = c.bound++, r = c.bound++;
                       o[no++] = 5u << 16 | 65; o[no++] = pf; o[no++] = rp; o[no++] = pcv; o[no++] = zero;    // OpAccessChain, OpLoad: the reference
                       o[no++] = 4u << 16 | 61; o[no++] = f32; o[no++] = r; o[no++] = rp;
                       o[no++] = 5u << 16 | cmp[func]; o[no++] = bt; o[no++] = cond; o[no++] = x; o[no++] = r; }   // alpha <func> ref: the fragment passes
            o[no++] = 3u << 16 | 247; o[no++] = m; o[no++] = 0;                                        // OpSelectionMerge
            o[no++] = 4u << 16 | 250; o[no++] = cond; o[no++] = m; o[no++] = k;                        // OpBranchConditional
            o[no++] = 2u << 16 | 248; o[no++] = k; o[no++] = 1u << 16 | kill;                          // fails: discard
            o[no++] = 2u << 16 | 248; o[no++] = m; }                                                   // passes: the original return
        memcpy(&o[no], &w[i], n * 4); no += n; i += n; }
    o[3] = c.bound; *onw = no; free(c.nt); return o;
}
int vk_alpha_test_on(void) {   // DM_VK_ALPHA_TEST=1: NVN's alpha test is applied
    static _Atomic int on = -1;
    int v = atomic_load(&on);
    if (v < 0) { const char *e = getenv("DM_VK_ALPHA_TEST"); v = e && atoi(e) != 0; atomic_store(&on, v); }
    return v;
}
int vk_typed_color_output(void) {
    static _Atomic int on = -1;
    int v = atomic_load(&on);
    if (v < 0) { const char *e = getenv("DM_VK_TYPED_COLOR_OUTPUT"); v = e && atoi(e) != 0; atomic_store(&on, v); }
    return v;
}
static VkShaderModule vk_shader_module_(vkshader_t *s, uint64_t um, uint64_t im, uint32_t xo, int fd, uint64_t vi, uint32_t colors);
VkShaderModule vk_shader_module(vkshader_t *s, uint64_t um, uint64_t im, uint32_t xo, int fd, uint64_t vi, uint32_t colors) { extern int g_prof_on; extern uint64_t g_prof_ns[8]; struct timespec a, b; if (g_prof_on) clock_gettime(CLOCK_MONOTONIC, &a);
    VkShaderModule m = vk_shader_module_(s, um, im, xo, fd, vi, colors); if (g_prof_on) { clock_gettime(CLOCK_MONOTONIC, &b); g_prof_ns[3] += (uint64_t)((b.tv_sec - a.tv_sec) * 1000000000ll + (b.tv_nsec - a.tv_nsec)); } return m; }
static VkShaderModule vk_shader_module_(vkshader_t *s, uint64_t um, uint64_t im, uint32_t xo, int fd, uint64_t vi, uint32_t colors) {
    int dual = fd >> 1 & 1, at = fd >> 2 & 15, rs = fd >> 8 & 127; fd &= 1;   // fd bit 1: the dual-source variant; bits 2-5: the alpha test's function; bits 8-14: gl_FragCoord times 100 / rs (the 3D resolution)
    if (fd && (s->stage != 1 || s->depth_repl)) fd = 0;
    if (dual && s->stage != 1) dual = 0;
    if (s->stage != 1) at = rs = 0;
    if (s->stage == 1) vi = 0;
    if (s->stage != 1 || !vk_typed_color_output()) colors = 0;
    if (!(um | im | xo | (uint64_t)fd | (uint64_t)dual | (uint64_t)at | (uint64_t)rs | vi | colors) || !s->spv) return s->mod;
    if (xo == 1u << 31) {   // DM_VK_SPV_ALT
        pthread_mutex_lock(&g_sh_mu); for (int i = 0; i < s->nvar; i++) if (s->var[i].um == 0 && s->var[i].im == 0 && s->var[i].xo == xo && s->var[i].colors == 0) { VkShaderModule m = s->var[i].mod; pthread_mutex_unlock(&g_sh_mu); return m; }
        VkShaderModule m = alt_module(s);
        if (s->nvar == s->cvar) { s->cvar = s->cvar ? s->cvar * 2 : 8; s->var = realloc(s->var, (size_t)s->cvar * sizeof *s->var); }
        s->var[s->nvar++] = (typeof(s->var[0])){0, 0, xo, 0, m, 0, 0}; pthread_mutex_unlock(&g_sh_mu); return m; }
    xo &= ~(1u << 31);
    pthread_mutex_lock(&g_sh_mu);
    if (colors) {
        if (!s->colors_known) { spv_color_classes(s->spv, s->nspv, s->color_classes); s->colors_known = 1; }
        colors = color_mismatch(s->color_classes, colors, dual);
    }
    if (!(um | im | xo | (uint64_t)fd | (uint64_t)dual | (uint64_t)at | (uint64_t)rs | vi | colors)) { pthread_mutex_unlock(&g_sh_mu); return s->mod; }
    for (int i = 0; i < s->nvar; i++) if (s->var[i].um == um && s->var[i].im == im && s->var[i].xo == xo && s->var[i].fd == (fd | dual << 1 | at << 2 | rs << 8) && s->var[i].vi == vi && s->var[i].colors == colors) { VkShaderModule m = s->var[i].mod; pthread_mutex_unlock(&g_sh_mu); return m; }
    int color_logged = 0;
    if (colors) for (int i = 0; i < s->nvar; i++) if (s->var[i].colors == colors && s->var[i].mod == s->mod) { color_logged = 1; break; }
    uint16_t bind[64]; uint8_t kind[64]; int nb = 0;
    for (int i = 0; i < s->nbind && i < 64; i++) if ((um | im) >> i & 1) { bind[nb] = s->b[i].binding; kind[nb++] = um >> i & 1 ? 1 : 2; }
    uint32_t nw = s->nspv, *w = nb ? spv_int_images(s->spv, s->nspv, bind, kind, nb, &nw) : NULL; VkShaderModule m = s->mod;
    if (xo && (w || !nb)) { uint32_t n2 = 0, *w2 = spv_add_outputs(w ? w : s->spv, nw, xo, &n2); free(w); w = w2; nw = n2;
        if (w && s->stage == 0) { uint32_t n3 = 0, *w3 = spv_vs_init(w, nw, &n3); if (w3) { free(w); w = w3; nw = n3; } } }   // the added outputs start as (0, 0, 0, 1) too
    if (fd && (w || !(nb || xo))) { uint32_t n2 = 0, *w2 = spv_frag_depth(w ? w : s->spv, nw, &n2); free(w); w = w2; nw = n2; }
    if (dual && (w || !(nb || xo || fd))) { uint32_t n2 = 0, *w2 = spv_dual(w ? w : s->spv, nw, &n2); free(w); w = w2; nw = n2; }
    if (at && (w || !(nb || xo || fd || dual))) { uint32_t n2 = 0, *w2 = spv_alpha_test(w ? w : s->spv, nw, at, &n2); free(w); w = w2; nw = n2; }
    if (vi && s->stage == 0) { uint32_t n2 = 0, *w2 = spv_vertex_signedness(w ? w : s->spv, nw, vi, &n2); free(w); w = w2; nw = n2; }
    int color_fail = 0;
    if (rs && (w || !(nb || xo || fd || dual || at))) { uint32_t n2 = 0, *w2 = spv_frag_coord_scale(w ? w : s->spv, nw, 100.0f / (float)rs, &n2);
        if (w2) { free(w); w = w2; nw = n2; } else VKLOG("[RED] shader %016llx: its gl_FragCoord could not be scaled for the 3D resolution", (unsigned long long)s->key); }
    if (colors) {
        if (!w && (nb || xo || fd || dual || at || rs || (vi && s->stage == 0))) color_fail = 1;
        else { uint32_t n2 = 0, *w2 = spv_color_outputs(w ? w : s->spv, nw, colors, &n2); free(w); w = w2; nw = n2; if (!w) color_fail = 2; }
    }
    if (w) { VkShaderModuleCreateInfo ci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, (size_t)nw * 4, w};
        if (vkCreateShaderModule(V.dev, &ci, NULL, &m)) { m = s->mod; if (!colors || !color_logged) VKLOG("[RED] shader %016llx: its variant was refused (bindings %#llx / %#llx, outputs %#x, fragment depth %d, dual source %d, alpha test %d, colour classes %#x)", (unsigned long long)s->key, (unsigned long long)um, (unsigned long long)im, xo, fd, dual, at, colors); }
        else VKLOG("shader %016llx: variant for bindings %#llx (uint texels) %#llx (int texels), outputs added %#x, fragment depth written %d, dual source %d, alpha test %d, colour classes %#x", (unsigned long long)s->key, (unsigned long long)um, (unsigned long long)im, xo, fd, dual, at, colors);
        free(w); }
    else if (color_fail) { if (!color_logged) VKLOG("[RED] shader %016llx: %s for typed colour outputs %#x: keeping original module", (unsigned long long)s->key, color_fail == 1 ? "prerequisite variant failed" : "unsupported SPIR-V shape", colors); }
    else VKLOG("[RED] shader %016llx: no variant could be made (bindings %#llx / %#llx, outputs %#x, fragment depth %d, dual source %d, alpha test %d)", (unsigned long long)s->key, (unsigned long long)um, (unsigned long long)im, xo, fd, dual, at);
    if (s->nvar == s->cvar) { s->cvar = s->cvar ? s->cvar * 2 : 8; s->var = realloc(s->var, (size_t)s->cvar * sizeof *s->var); }
    s->var[s->nvar++] = (typeof(s->var[0])){um, im, xo, fd | dual << 1 | at << 2 | rs << 8, m, vi, colors};
    pthread_mutex_unlock(&g_sh_mu);
    return m;
}
// Static support, zero and disabled-attribute buffers. Maxwell supplies (0,0,0,1) for disabled generic attributes; its register words are float bit patterns even when a shader reads them as integers.
static VkBuffer static_buf(int which) {
    static VkBuffer b[3]; static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    { VkBuffer r = __atomic_load_n(&b[which], __ATOMIC_ACQUIRE); if (r) return r; }   // made already: no lock (every draw binds them)
    pthread_mutex_lock(&mu);
    if (!b[which]) {
        VkBuffer nb; VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, 65536, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, VK_SHARING_MODE_EXCLUSIVE};
        VKCHK(vkCreateBuffer(V.dev, &bi, NULL, &nb)); VkMemoryRequirements req; vkGetBufferMemoryRequirements(V.dev, nb, &req);
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req.size, vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0)};
        VkDeviceMemory m; VKCHK(vkAllocateMemory(V.dev, &ai, NULL, &m)); VKCHK(vkBindBufferMemory(V.dev, nb, m, 0));
        void *p; VKCHK(vkMapMemory(V.dev, m, 0, VK_WHOLE_SIZE, 0, &p)); memset(p, 0, 65536);
        if (which == 0) for (int i = 0; i < 73; i++) *(float *)((uint8_t *)p + 192 + 16 * i) = 1.0f;   // render_scale[i].x (SupportBuffer.cs layout)
        if (which == 2) ((float *)p)[3] = 1.0f;   // Odyssey's depth pre-pass reads an absent attribute's .w as its flower displacement weight; zero disagrees with the material pass and leaves stale colour.
        __atomic_store_n(&b[which], nb, __ATOMIC_RELEASE);   // published once filled
    }
    pthread_mutex_unlock(&mu);
    return b[which];
}
VkBuffer vk_support_buffer(void) { return static_buf(0); }
VkBuffer vk_zero_buffer(void) { return static_buf(1); }
VkBuffer vk_default_attribute_buffer(void) { return static_buf(2); }
// a shader's c1 constants: copied once into a buffer of their own (the bundle bytes do not change; the reflection is never compressed)
void vk_shader_c1(vkshader_t *s, VkBuffer *buf, VkDeviceSize *off, VkDeviceSize *len) {
    if (!s->c1_len) { *buf = vk_zero_buffer(); *off = 0; *len = 65536; return; }
    if (!s->c1_buf) {
        VkBufferCreateInfo bi = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, (s->c1_len + 255) & ~255u, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, VK_SHARING_MODE_EXCLUSIVE};
        VKCHK(vkCreateBuffer(V.dev, &bi, NULL, &s->c1_buf)); VkMemoryRequirements req; vkGetBufferMemoryRequirements(V.dev, s->c1_buf, &req);
        VkMemoryAllocateInfo ai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, req.size, vk_mem_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, 0)};
        VkDeviceMemory m; VKCHK(vkAllocateMemory(V.dev, &ai, NULL, &m)); VKCHK(vkBindBufferMemory(V.dev, s->c1_buf, m, 0));
        void *p; VKCHK(vkMapMemory(V.dev, m, 0, VK_WHOLE_SIZE, 0, &p)); memset(p, 0, bi.size); memcpy(p, s->c1, s->c1_len);
    }
    *buf = s->c1_buf; *off = 0; *len = (s->c1_len + 255) & ~255u;
}
// pipeline layouts by the set layouts of their stages (an empty layout fills the sets of absent stages)
VkPipelineLayout vk_pipeline_layout(VkDescriptorSetLayout sets[5], int nsets) {
    static VkDescriptorSetLayout empty; static nvn_hmap cache = {.klen = 5 * sizeof(VkDescriptorSetLayout)}; static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&mu);
    if (!empty) { VkDescriptorSetLayoutCreateInfo li = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO}; VKCHK(vkCreateDescriptorSetLayout(V.dev, &li, NULL, &empty)); }
    VkDescriptorSetLayout k[5]; for (int i = 0; i < 5; i++) { k[i] = i < nsets && sets[i] ? sets[i] : (i < nsets ? empty : VK_NULL_HANDLE); if (i < nsets) sets[i] = k[i]; }   // absent stages get the empty layout (the caller allocates their sets from it)
    VkPipelineLayout pl = nvn_hm_get(&cache, k);
    if (!pl) {
        VkPushConstantRange pr = {VK_SHADER_STAGE_FRAGMENT_BIT, 0, 4};   // the alpha test's reference (spv_alpha_test), in every layout so that they stay compatible
        VkPipelineLayoutCreateInfo ci = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, NULL, 0, (uint32_t)nsets, k, vk_alpha_test_on() ? 1 : 0, &pr};
        VKCHK(vkCreatePipelineLayout(V.dev, &ci, NULL, &pl)); nvn_hm_put(&cache, k, pl);
    }
    pthread_mutex_unlock(&mu);
    return pl;
}
