// Android port, Vulkan backend: the shader side of the 3D resolution (DM_VK_RES_SCALE, gfx_vk_exec_res_scale.inc). Plain C over the SPIR-V words, without Vulkan,
// so tests/test_vk_res_scale.py builds and checks it on the PC.
//
// A pass drawn at a part of the game's size gives its fragment shaders a gl_FragCoord in the small image's pixels, while the shader reckons in the game's:
// spv_frag_coord_scale makes a variant whose x and y are multiplied back. Textures need no variant: a binding whose shader reads single texels or asks for the
// size (spv_texel_bindings) is given the full-size image instead of the small one.
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

uint32_t *spv_frag_coord_scale(const uint32_t *w, uint32_t nw, float k, uint32_t *onw);
int spv_uses_frag_coord(const uint32_t *w, uint32_t nw);
uint64_t spv_texel_bindings(const uint32_t *w, uint32_t nw, const uint16_t *binding, int nb);

int vk_rs_scene_size(uint32_t w, uint32_t h);

// A target the size of a scene: wide as a screen is (4:3 to 21:9), at least 400 lines. Not square ones and not powers of two both ways (shadow maps, atlases), and not
// the small targets of bloom and ambient occlusion, whose cost is low already
int vk_rs_scene_size(uint32_t w, uint32_t h) { return h >= 400 && w * 10ull >= h * 13ull && w * 10ull <= h * 24ull && !(!(w & (w - 1)) && !(h & (h - 1))); }
static uint32_t frag_coord_var(const uint32_t *w, uint32_t nw) {   // the variable decorated BuiltIn FragCoord, 0: none
    if (nw < 5 || w[0] != 0x07230203) return 0;
    for (uint32_t i = 5; i < nw;) { uint32_t n = w[i] >> 16, op = w[i] & 0xffff; if (!n || i + n > nw || op == 54) return 0;
        if (op == 71 && n >= 4 && w[i + 2] == 11 && w[i + 3] == 15) return w[i + 1];
        i += n; }
    return 0;
}
int spv_uses_frag_coord(const uint32_t *w, uint32_t nw) {   // 1: a function names it (a declaration alone does not count)
    uint32_t v = frag_coord_var(w, nw); int fn = 0; if (!v) return 0;
    for (uint32_t i = 5; i < nw;) { uint32_t n = w[i] >> 16, op = w[i] & 0xffff; if (!n || i + n > nw) return 0;
        if (op == 54) fn = 1;
        if (fn && (op == 61 || op == 65 || op == 66 || op == 83) && n >= 4 && w[i + 3] == v) return 1;
        i += n; }
    return 0;
}
// The module with every load of gl_FragCoord (whole, or one component through an access chain) multiplied by (k, k, 1, 1); malloc'd, *onw words. NULL when it has
// none, or reads it in a way not covered (its pointer copied or passed on)
uint32_t *spv_frag_coord_scale(const uint32_t *w, uint32_t nw, float k, uint32_t *onw) {
    *onw = 0;
    uint32_t v = frag_coord_var(w, nw), bound = v ? w[3] : 0, fn = 0, f32 = 0, v4 = 0, sites = 0;
    if (!v || bound > 1u << 22) return NULL;
    uint32_t *idx = calloc(bound, sizeof *idx), *o = NULL;   // per id: the index of an access chain into it
    if (!idx) return NULL;
    for (uint32_t i = 5; i < nw;) { uint32_t n = w[i] >> 16, op = w[i] & 0xffff; const uint32_t *x = &w[i]; if (!n || i + n > nw) goto out;
        if (op == 54 && !fn) fn = i;
        if (!fn) { if (op == 22 && n == 3 && x[2] == 32) f32 = x[1]; else if (op == 23 && n == 4 && f32 && x[2] == f32 && x[3] == 4) v4 = x[1]; }
        else if ((op == 65 || op == 66) && n >= 4 && x[3] == v) { if (n != 5 || x[2] >= bound) goto out; idx[x[2]] = x[4]; }
        else if (op == 61 && n >= 4 && (x[3] == v || (x[3] < bound && idx[x[3]]))) sites++;
        else if (op != 61 && op != 59) {   // any other use of the pointer: a call, a copy, a select
            if (op == 57 || op == 83 || op == 169 || op == 245 || op == 63) for (uint32_t j = 3; j < n; j++) if (x[j] == v || (x[j] < bound && idx[x[j]])) goto out; }
        i += n; }
    if (!fn || !sites || !f32 || !v4 || !(o = malloc(((size_t)nw + 16 + 10 * (size_t)sites) * 4))) goto out;
    uint32_t nb = bound, kk = nb++, one = nb++, kv = nb++, no = 5, kb; memcpy(&kb, &k, 4);
    memcpy(o, w, 20);
    for (uint32_t i = 5; i < nw; i += w[i] >> 16) { const uint32_t *x = &w[i]; uint32_t n = x[0] >> 16, op = x[0] & 0xffff;
        if (i == fn) { const uint32_t d[15] = {4u << 16 | 43, f32, kk, kb, 4u << 16 | 43, f32, one, 0x3f800000u, 7u << 16 | 44, v4, kv, kk, kk, one, one}; memcpy(o + no, d, sizeof d); no += 15; }
        memcpy(o + no, x, (size_t)n * 4);
        if (i > fn && op == 61 && n >= 4 && (x[3] == v || (x[3] < bound && idx[x[3]]))) {
            uint32_t raw = nb++, f = kv; o[no + 2] = raw; no += n;
            if (x[3] != v) { f = nb++; const uint32_t e[5] = {5u << 16 | 77, f32, f, kv, idx[x[3]]}; memcpy(o + no, e, sizeof e); no += 5; }   // OpVectorExtractDynamic: the index may be a run-time one
            const uint32_t m[5] = {5u << 16 | 133, x[1], x[2], raw, f}; memcpy(o + no, m, sizeof m); no += 5; }   // OpFMul
        else no += n; }
    o[3] = nb; *onw = no;
out:
    free(idx);
    return o;
}
// The bindings (bit = place in binding[], the first 64) whose texture the shader reads by texel or asks for its size: OpImageFetch, OpImageQuerySize(Lod), the sparse
// fetch. All of them when such an instruction's image cannot be followed back to its variable
uint64_t spv_texel_bindings(const uint32_t *w, uint32_t nw, const uint16_t *binding, int nb) {
    if (nw < 5 || w[0] != 0x07230203 || w[3] > 1u << 22) return ~0ull;
    uint32_t bound = w[3], *from = calloc(bound, sizeof *from); uint64_t *bits = calloc(bound, sizeof *bits), r = 0;   // from: the id a value was loaded or taken from
    if (!from || !bits) { free(from); free(bits); return ~0ull; }
    for (uint32_t i = 5; i < nw;) { uint32_t n = w[i] >> 16, op = w[i] & 0xffff; const uint32_t *x = &w[i]; if (!n || i + n > nw) { r = ~0ull; break; }
        if (op == 71 && n >= 4 && x[2] == 33 && x[1] < bound) { for (int j = 0; j < nb && j < 64; j++) if (binding[j] == x[3]) bits[x[1]] |= 1ull << j; }
        else if ((op == 61 || op == 65 || op == 66 || op == 83 || op == 86 || op == 100) && n >= 4 && x[2] < bound) from[x[2]] = x[3];   // Load, AccessChain, CopyObject, SampledImage, Image
        else if ((op == 95 || op == 103 || op == 104 || op == 313) && n >= 4) {
            uint32_t a = x[3]; int hops = 0; while (a < bound && !bits[a] && from[a] && hops++ < 32) a = from[a];
            r |= a < bound && bits[a] ? bits[a] : ~0ull; }
        i += n; }
    free(from); free(bits);
    return r;
}
