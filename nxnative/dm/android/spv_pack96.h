// Load-time SPIR-V workgroup packer: packs two wg_szx1x1 compute workgroups (wg_sz in {32, 96})
// without barriers, Workgroup memory, or GroupNonUniform/Subgroup ops into one (2*wg_sz)x1x1 workgroup
// on Adreno 830 (64/128-lane waves; neither divides 96 and 64 merges two 32-lane WGs, so subgroup
// ops across the hardware wave mix distinct guest workgroups).
#ifndef SPV_PACK96_H
#define SPV_PACK96_H
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#define SPV_PACK96_EXTRA 512u

static inline int spv_pack_wg_wanted(const uint32_t *w, size_t nw, uint32_t wg_sz) {
    if ((wg_sz != 32u && wg_sz != 96u) || !w || nw < 5 || w[0] != 0x07230203u) return 0;
    uint32_t main_id = 0; int has_sz = 0;
    for (size_t i = 5; i < nw; ) {
        uint32_t n = w[i] >> 16, op = w[i] & 0xffffu;
        if (!n || i + n > nw) return 0;
        if (op == 15 && n >= 4 && w[i + 1] == 5) { if (main_id) return 0; main_id = w[i + 2]; }   // OpEntryPoint GLCompute
        else if (op == 16 && n == 6 && w[i + 2] == 17) {                                           // OpExecutionMode LocalSize
            if (w[i + 3] == wg_sz && w[i + 4] == 1 && w[i + 5] == 1) has_sz++;
            else return 0;
        }
        else if (op == 331) return 0;                                                              // OpExecutionModeId
        else if (op == 224) return 0;                                                              // OpControlBarrier
        else if (op == 59 && n >= 4 && w[i + 3] == 4) return 0;                                    // OpVariable Workgroup
        else if (op == 17 && n == 2 && w[i + 1] >= 61 && w[i + 1] <= 69) return 0;                 // OpCapability GroupNonUniform*
        else if (op >= 333 && op <= 367) return 0;                                                 // OpGroupNonUniform*
        else if (op == 71 && n == 4 && w[i + 2] == 11) {                                           // OpDecorate BuiltIn
            uint32_t bi = w[i + 3];
            if (bi == 25 || (bi >= 36 && bi <= 44) || (bi >= 4416 && bi <= 4420)) return 0;        // WorkgroupSize / Subgroup* builtins
        }
        i += n;
    }
    return main_id != 0 && has_sz == 1;
}

static inline int spv_pack96_wanted(const uint32_t *w, size_t nw) {
    return spv_pack_wg_wanted(w, nw, 96u);
}

static inline size_t spv_pack_wg(const uint32_t *w, size_t nw, uint32_t *out, size_t cap, uint32_t wg_sz) {
    if (!spv_pack_wg_wanted(w, nw, wg_sz) || cap < nw + SPV_PACK96_EXTRA) return 0;
    uint32_t bound = w[3];
    if (!bound || bound > (1u << 22)) return 0;

    // Pass 1: inspect types, constants, pointer types, variables, builtins, entry point
    uint32_t main_id = 0, uint_ty = 0, v3_ty = 0, bool_ty = 0;
    uint32_t c0 = 0, c1 = 0, c2 = 0, csz = 0;
    uint32_t ptr_in_u = 0, ptr_in_v3 = 0, ptr_priv_u = 0, ptr_priv_v3 = 0;
    uint32_t bi_wg = 0, bi_lid = 0, bi_gid = 0, bi_lidx = 0, bi_numwg = 0;
    uint32_t *var_ty = calloc(bound, 4), *ptr_sc = calloc(bound, 4), *ptr_el = calloc(bound, 4);
    if (!var_ty || !ptr_sc || !ptr_el) { free(var_ty); free(ptr_sc); free(ptr_el); return 0; }

    int ok = 1;
    for (size_t i = 5; i < nw && ok; ) {
        uint32_t n = w[i] >> 16, op = w[i] & 0xffffu;
        if (!n || i + n > nw) { ok = 0; break; }
        if (op == 15 && n >= 4 && w[i + 1] == 5) main_id = w[i + 2];
        else if (op == 20 && n == 2) bool_ty = w[i + 1];
        else if (op == 21 && n == 4 && w[i + 2] == 32 && w[i + 3] == 0) uint_ty = w[i + 1];
        else if (op == 23 && n == 4 && w[i + 2] == uint_ty && w[i + 3] == 3) v3_ty = w[i + 1];
        else if (op == 32 && n == 4 && w[i + 1] < bound) {
            ptr_sc[w[i + 1]] = w[i + 2]; ptr_el[w[i + 1]] = w[i + 3];
            if (w[i + 2] == 1 && w[i + 3] == uint_ty) ptr_in_u = w[i + 1];
            if (w[i + 2] == 1 && w[i + 3] == v3_ty) ptr_in_v3 = w[i + 1];
            if (w[i + 2] == 6 && w[i + 3] == uint_ty) ptr_priv_u = w[i + 1];
            if (w[i + 2] == 6 && w[i + 3] == v3_ty) ptr_priv_v3 = w[i + 1];
        } else if (op == 43 && n == 4 && w[i + 1] == uint_ty) {
            uint32_t v = w[i + 3];
            if (v == 0) c0 = w[i + 2]; else if (v == 1) c1 = w[i + 2];
            else if (v == 2) c2 = w[i + 2]; else if (v == wg_sz) csz = w[i + 2];
        } else if (op == 59 && n >= 4 && w[i + 2] < bound) {
            var_ty[w[i + 2]] = w[i + 1];
        } else if (op == 71 && n == 4 && w[i + 2] == 11) {
            uint32_t id = w[i + 1], bi = w[i + 3];
            if (bi == 26) { if (bi_wg) ok = 0; bi_wg = id; }
            else if (bi == 27) { if (bi_lid) ok = 0; bi_lid = id; }
            else if (bi == 28) { if (bi_gid) ok = 0; bi_gid = id; }
            else if (bi == 29) { if (bi_lidx) ok = 0; bi_lidx = id; }
            else if (bi == 24) { if (bi_numwg) ok = 0; bi_numwg = id; }
        }
        i += n;
    }

    // Verify any present old builtins have standard Input pointer types
    if (ok && bi_wg && (bi_wg >= bound || !var_ty[bi_wg] || ptr_sc[var_ty[bi_wg]] != 1 || ptr_el[var_ty[bi_wg]] != v3_ty)) ok = 0;
    if (ok && bi_lid && (bi_lid >= bound || !var_ty[bi_lid] || ptr_sc[var_ty[bi_lid]] != 1 || ptr_el[var_ty[bi_lid]] != v3_ty)) ok = 0;
    if (ok && bi_gid && (bi_gid >= bound || !var_ty[bi_gid] || ptr_sc[var_ty[bi_gid]] != 1 || ptr_el[var_ty[bi_gid]] != v3_ty)) ok = 0;
    if (ok && bi_lidx && (bi_lidx >= bound || !var_ty[bi_lidx] || ptr_sc[var_ty[bi_lidx]] != 1 || ptr_el[var_ty[bi_lidx]] != uint_ty)) ok = 0;
    if (ok && bi_numwg && (bi_numwg >= bound || !var_ty[bi_numwg] || ptr_sc[var_ty[bi_numwg]] != 1 || ptr_el[var_ty[bi_numwg]] != v3_ty)) ok = 0;
    if (!ok || !main_id) { free(var_ty); free(ptr_sc); free(ptr_el); return 0; }

    // Allocate missing types, constants, and new Input builtin variables
    uint32_t nty[128]; size_t nty_n = 0;
    uint32_t nvar[32]; size_t nvar_n = 0;
    uint32_t ndec[32]; size_t ndec_n = 0;
#define P96_EMIT(buf, cnt, op, ...) do { uint32_t _a[] = {__VA_ARGS__}; uint32_t _k = (uint32_t)(sizeof(_a) / 4); buf[(cnt)++] = ((_k + 1) << 16) | (op); memcpy(buf + (cnt), _a, sizeof _a); (cnt) += _k; } while (0)
    if (!bool_ty) { bool_ty = bound++; P96_EMIT(nty, nty_n, 20, bool_ty); }
    if (!uint_ty) { uint_ty = bound++; P96_EMIT(nty, nty_n, 21, uint_ty, 32, 0); }
    if (!v3_ty)   { v3_ty   = bound++; P96_EMIT(nty, nty_n, 23, v3_ty, uint_ty, 3); }
    if (!c0)  { c0  = bound++; P96_EMIT(nty, nty_n, 43, uint_ty, c0, 0); }
    if (!c1)  { c1  = bound++; P96_EMIT(nty, nty_n, 43, uint_ty, c1, 1); }
    if (!c2)  { c2  = bound++; P96_EMIT(nty, nty_n, 43, uint_ty, c2, 2); }
    if (!csz) { csz = bound++; P96_EMIT(nty, nty_n, 43, uint_ty, csz, wg_sz); }
    if (!ptr_in_u)    { ptr_in_u    = bound++; P96_EMIT(nty, nty_n, 32, ptr_in_u, 1, uint_ty); }
    if (!ptr_in_v3)   { ptr_in_v3   = bound++; P96_EMIT(nty, nty_n, 32, ptr_in_v3, 1, v3_ty); }
    if ((bi_lidx || bi_wg || bi_lid || bi_gid) && !ptr_priv_u)  { ptr_priv_u  = bound++; P96_EMIT(nty, nty_n, 32, ptr_priv_u, 6, uint_ty); }
    if ((bi_wg || bi_lid || bi_gid) && !ptr_priv_v3)            { ptr_priv_v3 = bound++; P96_EMIT(nty, nty_n, 32, ptr_priv_v3, 6, v3_ty); }

    uint32_t lid_in = bound++, wg_in = bound++;
    P96_EMIT(nvar, nvar_n, 59, ptr_in_u, lid_in, 1);
    P96_EMIT(nvar, nvar_n, 59, ptr_in_v3, wg_in, 1);
    P96_EMIT(ndec, ndec_n, 71, lid_in, 11, 29);
    P96_EMIT(ndec, ndec_n, 71, wg_in, 11, 26);
    uint32_t new_numwg = 0;
    if (!bi_numwg) {
        bi_numwg = new_numwg = bound++;
        P96_EMIT(nvar, nvar_n, 59, ptr_in_v3, bi_numwg, 1);
        P96_EMIT(ndec, ndec_n, 71, bi_numwg, 11, 24);
    }

    // Collect global OpVariable instructions so we can emit them after nty (before first OpFunction)
    size_t gv_cap = 256, gv_n = 0;
    uint32_t *gv = malloc(gv_cap * 4);
    if (!gv) { free(var_ty); free(ptr_sc); free(ptr_el); return 0; }

    size_t o = 5;
    memcpy(out, w, 20);
    int dec_ins = 0, fn_seen = 0, in_main = 0, done = 0;
    uint32_t entry_lbl = 0, cont_lbl = 0;

    for (size_t i = 5; i < nw; ) {
        uint32_t n = w[i] >> 16, op = w[i] & 0xffffu;
        if (!dec_ins && ((op >= 19 && op <= 46) || op == 59 || op == 54)) {
            memcpy(out + o, ndec, ndec_n * 4); o += ndec_n; dec_ins = 1;
        }
        // Drop old BuiltIn decorations on demoted variables
        if (op == 71 && n == 4 && w[i + 2] == 11) {
            uint32_t id = w[i + 1];
            if (id == bi_wg || id == bi_lid || id == bi_gid || id == bi_lidx) { i += n; continue; }
        }
        // Patch OpEntryPoint interface list
        if (op == 15 && n >= 4 && w[i + 1] == 5 && w[i + 2] == main_id) {
            size_t s = 3;
            while (s < n) { uint32_t ch = w[i + s++]; if (!(ch & 0xffu) || !(ch & 0xff00u) || !(ch & 0xff0000u) || !(ch & 0xff000000u)) break; }
            size_t start = o;
            out[o++] = w[i];
            for (size_t k = 1; k < s; k++) out[o++] = w[i + k];
            int drop_old = w[1] < 0x10400u;
            for (size_t k = s; k < n; k++) {
                uint32_t id = w[i + k];
                if (drop_old && (id == bi_wg || id == bi_lid || id == bi_gid || id == bi_lidx)) continue;
                out[o++] = id;
            }
            out[o++] = lid_in; out[o++] = wg_in;
            if (new_numwg) out[o++] = new_numwg;
            out[start] = ((uint32_t)(o - start) << 16) | 15u;
            i += n; continue;
        }
        // Patch LocalSize wg_sz 1 1 -> (2*wg_sz) 1 1
        if (op == 16 && n == 6 && w[i + 1] == main_id && w[i + 2] == 17) {
            memcpy(out + o, w + i, 24); out[o + 3] = wg_sz * 2u; o += 6; i += n; continue;
        }
        // Defer global OpVariables until just before first OpFunction (demoting old builtins to Private)
        if (!fn_seen && op == 59) {
            if (gv_n + n > gv_cap) { gv_cap = (gv_cap + n) * 2; uint32_t *ng = realloc(gv, gv_cap * 4); if (!ng) { free(gv); free(var_ty); free(ptr_sc); free(ptr_el); return 0; } gv = ng; }
            memcpy(gv + gv_n, w + i, n * 4);
            uint32_t id = w[i + 2];
            if (id == bi_wg || id == bi_lid || id == bi_gid) { gv[gv_n + 1] = ptr_priv_v3; gv[gv_n + 3] = 6; }
            else if (id == bi_lidx) { gv[gv_n + 1] = ptr_priv_u; gv[gv_n + 3] = 6; }
            gv_n += n; i += n; continue;
        }
        if (!fn_seen && op == 54) {
            if (o + nty_n + gv_n + nvar_n >= cap) { free(gv); free(var_ty); free(ptr_sc); free(ptr_el); return 0; }
            memcpy(out + o, nty, nty_n * 4); o += nty_n;
            memcpy(out + o, gv, gv_n * 4); o += gv_n;
            memcpy(out + o, nvar, nvar_n * 4); o += nvar_n;
            fn_seen = 1;
        }
        if (op == 54 && n >= 3) in_main = (w[i + 2] == main_id);
        // Copy instruction, patching AccessChain result pointer type on demoted builtins
        if (o + n + 128 >= cap) { free(gv); free(var_ty); free(ptr_sc); free(ptr_el); return 0; }
        memcpy(out + o, w + i, n * 4);
        if ((op == 65 || op == 66) && n >= 4) {
            uint32_t base = w[i + 3];
            if (base == bi_wg || base == bi_lid || base == bi_gid || base == bi_lidx) {
                uint32_t rty = w[i + 1];
                if (rty < bound && ptr_el[rty] == uint_ty) out[o + 1] = ptr_priv_u;
                else if (rty < bound && ptr_el[rty] == v3_ty) out[o + 1] = ptr_priv_v3;
            }
        }
        o += n; i += n;
        // Inject prologue right after entry OpLabel + function-scope OpVariables in main
        if (in_main && op == 248 && !done) {
            entry_lbl = w[i - n + 1];
            while (i < nw && (w[i] & 0xffffu) == 59) {
                uint32_t vn = w[i] >> 16; memcpy(out + o, w + i, vn * 4); o += vn; i += vn;
            }
            done = 1;
            uint32_t l = bound++, ge = bound++, h = bound++, sub = bound++, lsub = bound++;
            uint32_t wgv = bound++, wx0 = bound++, wy = bound++, wz = bound++, w2 = bound++, wx = bound++;
            uint32_t nwv = bound++, cnt = bound++, okb = bound++, ret = bound++;
            cont_lbl = bound++;
            P96_EMIT(out, o, 61, uint_ty, l, lid_in);
            P96_EMIT(out, o, 179, bool_ty, ge, l, csz);
            P96_EMIT(out, o, 169, uint_ty, h, ge, c1, c0);
            P96_EMIT(out, o, 130, uint_ty, sub, l, csz);
            P96_EMIT(out, o, 169, uint_ty, lsub, ge, sub, l);
            P96_EMIT(out, o, 61, v3_ty, wgv, wg_in);
            P96_EMIT(out, o, 81, uint_ty, wx0, wgv, 0);
            P96_EMIT(out, o, 81, uint_ty, wy, wgv, 1);
            P96_EMIT(out, o, 81, uint_ty, wz, wgv, 2);
            P96_EMIT(out, o, 132, uint_ty, w2, wx0, c2);
            P96_EMIT(out, o, 128, uint_ty, wx, w2, h);
            P96_EMIT(out, o, 61, v3_ty, nwv, bi_numwg);
            P96_EMIT(out, o, 81, uint_ty, cnt, nwv, 0);
            P96_EMIT(out, o, 176, bool_ty, okb, wx, cnt);
            if (bi_wg) { uint32_t c = bound++; P96_EMIT(out, o, 80, v3_ty, c, wx, wy, wz); P96_EMIT(out, o, 62, bi_wg, c); }
            if (bi_lidx) P96_EMIT(out, o, 62, bi_lidx, lsub);
            if (bi_lid) { uint32_t c = bound++; P96_EMIT(out, o, 80, v3_ty, c, lsub, c0, c0); P96_EMIT(out, o, 62, bi_lid, c); }
            if (bi_gid) {
                uint32_t g0 = bound++, g1 = bound++, c = bound++;
                P96_EMIT(out, o, 132, uint_ty, g0, wx, csz);
                P96_EMIT(out, o, 128, uint_ty, g1, g0, lsub);
                P96_EMIT(out, o, 80, v3_ty, c, g1, wy, wz);
                P96_EMIT(out, o, 62, bi_gid, c);
            }
            P96_EMIT(out, o, 247, cont_lbl, 0);
            P96_EMIT(out, o, 250, okb, cont_lbl, ret);
            P96_EMIT(out, o, 248, ret);
            out[o++] = (1u << 16) | 253u;   // OpReturn
            P96_EMIT(out, o, 248, cont_lbl);
        }
    }
    free(gv); free(var_ty); free(ptr_sc); free(ptr_el);
    if (!done) return 0;
    // Fix any OpPhi referencing entry_lbl -> cont_lbl
    for (size_t i = 5; i < o; ) {
        uint32_t n = out[i] >> 16, op = out[i] & 0xffffu;
        if (op == 245) for (size_t k = 4; k < n; k += 2) if (out[i + k] == entry_lbl) out[i + k] = cont_lbl;
        i += n;
    }
    out[3] = bound;
    return o;
#undef P96_EMIT
}

static inline size_t spv_pack96(const uint32_t *w, size_t nw, uint32_t *out, size_t cap) {
    return spv_pack_wg(w, nw, out, cap, 96u);
}
static inline size_t spv_pack32(const uint32_t *w, size_t nw, uint32_t *out, size_t cap) {
    return spv_pack_wg(w, nw, out, cap, 32u);
}
#endif
