// Guard integer-gated normalized reciprocal blocks (if (count > 0) { inv = 1.0f / weight; ... }) against zero/subnormal weight.
// When a volumetric raymarch takes steps through empty density, count > 0 but weight <= FLT_MIN; 1.0f / weight becomes +Inf
// and (+Inf * 0.0f) injects NaN into clustered lighting / bloom, causing screen-wide white blowout on Adreno (Turnip & Qualcomm).
// Narrows the branch condition to (count > 0 && (|weight| > FLT_MIN)) so empty rays skip the reciprocal and light loop cleanly.
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum { SPV_DIV_GUARD_EXTRA = 256u };

static inline uint32_t *spv_div_guard(const uint32_t *w, uint32_t nw, uint32_t *onw) {
    if (onw) *onw = 0;
    if (!w || nw < 5 || w[0] != 0x07230203u) return NULL;
    uint32_t bound = w[3];
    if (!bound || bound > (1u << 22)) return NULL;

    uint32_t fn = 0, f32 = 0, bt = 0, c1 = 0, cmin = 0, cnmin = 0;
    uint32_t *offs = malloc((size_t)nw * sizeof(uint32_t));
    uint8_t *tag = calloc(bound, 1);   // bit 0: ptr->Function f32, bit 1: int32, bit 2: c0 int, bit 3: ptr->Function bool, bit 4: Function f32 var, bit 5: Function bool var
    uint32_t *def_at = calloc(bound, sizeof(uint32_t));
    uint32_t *first_store = calloc(bound, sizeof(uint32_t));
    if (!offs || !tag || !def_at || !first_store) { free(offs); free(tag); free(def_at); free(first_store); return NULL; }

    uint32_t ni = 0, fdiv_one_cand = 0;
    for (uint32_t i = 5; i < nw; ) {
        uint32_t n = w[i] >> 16, op = w[i] & 0xffffu;
        if (!n || i + n > nw) { free(offs); free(tag); free(def_at); free(first_store); return NULL; }
        offs[ni++] = i;
        if (!fn && op == 54) fn = ni - 1;
        if (!fn) {
            if (op == 20 && n == 2) bt = w[i + 1];
            else if (op == 21 && n == 4 && w[i + 2] == 32 && w[i + 1] < bound) tag[w[i + 1]] |= 2u;
            else if (op == 22 && n == 3 && w[i + 2] == 32) f32 = w[i + 1];
            else if (op == 32 && n == 4 && w[i + 2] == 7 && w[i + 1] < bound) {
                if (f32 && w[i + 3] == f32) tag[w[i + 1]] |= 1u;
                else if (bt && w[i + 3] == bt) tag[w[i + 1]] |= 8u;
            } else if (op == 43 && n == 4 && w[i + 2] < bound) {
                if (f32 && w[i + 1] == f32) {
                    if (w[i + 3] == 0x3f800000u) c1 = w[i + 2];
                    else if (w[i + 3] == 0x00800000u) cmin = w[i + 2];
                    else if (w[i + 3] == 0x80800000u) cnmin = w[i + 2];
                } else if (w[i + 1] < bound && (tag[w[i + 1]] & 2u) && w[i + 3] == 0) {
                    tag[w[i + 2]] |= 4u;
                }
            }
        } else if (op == 136 && n == 5 && f32 && c1 && w[i + 1] == f32 && w[i + 3] == c1) {
            fdiv_one_cand = 1;
        }
        i += n;
    }

    if (!fn || !f32 || !bt || !c1 || !fdiv_one_cand) {
        free(offs); free(tag); free(def_at); free(first_store); return NULL;
    }

    typedef struct { uint32_t insert_at, rewrite_inst, rewrite_op_idx, cond_id, den_ptr; } patch_t;
    patch_t patches[16];
    int npatch = 0;
    uint32_t *lbl_inst = calloc(bound, sizeof(uint32_t));
    if (!lbl_inst) { free(offs); free(tag); free(def_at); free(first_store); return NULL; }

    for (uint32_t f = fn; f < ni && npatch < 16; ) {
        if ((w[offs[f]] & 0xffffu) != 54) { f++; continue; }
        uint32_t fe = f + 1;
        while (fe < ni && (w[offs[fe]] & 0xffffu) != 56) fe++;
        if (fe >= ni) break;

        // First pass inside this function: map labels, Function vars, instruction definitions, and first stores.
        for (uint32_t k = f + 1; k < fe; k++) {
            uint32_t p = offs[k], op = w[p] & 0xffffu, n = w[p] >> 16;
            if (op == 248 && n >= 2 && w[p + 1] < bound) lbl_inst[w[p + 1]] = k;
            else if (op == 59 && n >= 4 && w[p + 3] == 7 && w[p + 1] < bound && w[p + 2] < bound) {
                uint32_t id = w[p + 2];
                if (tag[w[p + 1]] & 1u) tag[id] |= 16u;
                else if (tag[w[p + 1]] & 8u) tag[id] |= 32u;
                def_at[id] = k; first_store[id] = 0;
            } else if (op == 62 && n >= 3 && w[p + 1] < bound) {
                uint32_t ptr = w[p + 1];
                if ((tag[ptr] & 48u) && !first_store[ptr]) first_store[ptr] = k;
            } else {
                // Record SSA defining instruction index for typical 2+ operand result instructions (res at word 2).
                if (n >= 3 && w[p + 2] < bound && op != 62 && op != 56 && op != 247 && op != 249 && op != 250 && op != 251 && op != 253) {
                    def_at[w[p + 2]] = k;
                }
            }
        }

        // Second pass inside this function: match integer-guarded branch -> 1.0f / den_ptr in then-block.
        for (uint32_t m = f + 1; m + 1 < fe && npatch < 16; m++) {
            uint32_t pm = offs[m], pb = offs[m + 1];
            if ((w[pm] & 0xffffu) != 247 || (w[pm] >> 16) < 3) continue;
            if ((w[pb] & 0xffffu) != 250 || (w[pb] >> 16) < 4) continue;
            uint32_t merge_lbl = w[pm + 1], cond_b = w[pb + 1], t_lbl = w[pb + 2], f_lbl = w[pb + 3];
            if (cond_b >= bound || def_at[cond_b] < f) continue;
            uint32_t then_lbl = 0, insert_at = m, rewrite_inst = m + 1, rewrite_op_idx = 1, cond_pos = cond_b;
            uint32_t not_k = def_at[cond_b], not_p = offs[not_k];
            if (not_k < m && m - not_k <= 12 && (w[not_p] & 0xffffu) == 168 && (w[not_p] >> 16) == 4 && w[not_p + 1] == bt) {
                if (f_lbl == merge_lbl || f_lbl >= bound || lbl_inst[f_lbl] <= m || lbl_inst[f_lbl] >= fe) continue;
                then_lbl = f_lbl; cond_pos = w[not_p + 3]; insert_at = not_k; rewrite_inst = not_k; rewrite_op_idx = 3;
            } else {
                if (t_lbl == merge_lbl || t_lbl >= bound || lbl_inst[t_lbl] <= m || lbl_inst[t_lbl] >= fe) continue;
                then_lbl = t_lbl;
            }
            if (cond_pos >= bound || def_at[cond_pos] < f || def_at[cond_pos] > insert_at || insert_at - def_at[cond_pos] > 10) continue;
            uint32_t ck = def_at[cond_pos], cp = offs[ck];
            uint32_t cop = w[cp] & 0xffffu;
            if (cop == 61 && (w[cp] >> 16) >= 4 && w[cp + 1] == bt && w[cp + 3] < bound && (tag[w[cp + 3]] & 32u)) {
                // Loaded from a Function bool var stored immediately before in the same window.
                if (ck == 0) continue;
                uint32_t sp = offs[ck - 1];
                if ((w[sp] & 0xffffu) != 62 || (w[sp] >> 16) < 3 || w[sp + 1] != w[cp + 3] || w[sp + 2] >= bound) continue;
                uint32_t cmp_k = def_at[w[sp + 2]];
                if (cmp_k >= ck || ck - cmp_k > 6) continue;
                cp = offs[cmp_k]; cop = w[cp] & 0xffffu;
            }
            // Integer count > 0 or != 0 comparison against integer 0.
            if ((cop != 173 && cop != 172 && cop != 171) || (w[cp] >> 16) != 5 || w[cp + 1] != bt) continue;
            uint32_t lhs = w[cp + 3], rhs = w[cp + 4];
            if (rhs >= bound || !(tag[rhs] & 4u)) {
                if (cop != 171 || lhs >= bound || !(tag[lhs] & 4u)) continue;
            }

            // Inspect entry basic block of then_lbl for 1.0f / weight_ptr -> inv, feeding an OpFMul.
            uint32_t tk = lbl_inst[then_lbl] + 1, lim = tk + 48;
            if (lim > fe) lim = fe;
            uint32_t den_ptr = 0, div_id = 0, div_k = 0;
            for (uint32_t k = tk; k < lim; k++) {
                uint32_t p = offs[k], op = w[p] & 0xffffu, n = w[p] >> 16;
                if (op >= 246 && op <= 254) break;
                if (op == 136 && n == 5 && w[p + 1] == f32 && w[p + 3] == c1) {
                    uint32_t dv = w[p + 4];
                    if (dv < bound && def_at[dv] >= tk && def_at[dv] < k) {
                        uint32_t lp = offs[def_at[dv]];
                        if ((w[lp] & 0xffffu) == 61 && (w[lp] >> 16) >= 4 && w[lp + 1] == f32 && w[lp + 3] < bound && (tag[w[lp + 3]] & 16u)) {
                            uint32_t candidate_ptr = w[lp + 3];
                            if (first_store[candidate_ptr] && first_store[candidate_ptr] < m) {
                                int clobbered = 0;
                                for (uint32_t c = tk; c < k; c++) {
                                    uint32_t pc = offs[c];
                                    if ((w[pc] & 0xffffu) == 62 && (w[pc] >> 16) >= 3 && w[pc + 1] == candidate_ptr) { clobbered = 1; break; }
                                }
                                if (!clobbered) { den_ptr = candidate_ptr; div_id = w[p + 2]; div_k = k; break; }
                            }
                        }
                    }
                }
            }
            if (!den_ptr) continue;

            // Confirm div_id (directly or stored to a Function f32 var) scales an OpFMul shortly after.
            uint32_t div_var = 0; int scaled = 0;
            for (uint32_t k = div_k + 1; k < lim && k <= div_k + 24; k++) {
                uint32_t p = offs[k], op = w[p] & 0xffffu, n = w[p] >> 16;
                if (op >= 246 && op <= 254) break;
                if (op == 62 && n >= 3 && w[p + 2] == div_id && w[p + 1] < bound && (tag[w[p + 1]] & 16u)) {
                    div_var = w[p + 1];
                } else if (op == 61 && n >= 4 && w[p + 1] == f32 && w[p + 3] == div_var && div_var) {
                    uint32_t ld_id = w[p + 2];
                    for (uint32_t u = k + 1; u < lim && u <= k + 8; u++) {
                        uint32_t pu = offs[u];
                        if ((w[pu] & 0xffffu) == 133 && (w[pu] >> 16) == 5 && (w[pu + 3] == ld_id || w[pu + 4] == ld_id)) { scaled = 1; break; }
                    }
                    if (scaled) break;
                } else if (op == 133 && n == 5 && (w[p + 3] == div_id || w[p + 4] == div_id)) {
                    scaled = 1; break;
                }
            }
            if (!scaled) continue;
            if (npatch && patches[npatch - 1].insert_at == insert_at) continue;

            patches[npatch++] = (patch_t){insert_at, rewrite_inst, rewrite_op_idx, cond_pos, den_ptr};
        }

        // Clear per-function label/store mappings before next function.
        for (uint32_t k = f + 1; k < fe; k++) {
            uint32_t p = offs[k], op = w[p] & 0xffffu, n = w[p] >> 16;
            if (op == 248 && n >= 2 && w[p + 1] < bound) lbl_inst[w[p + 1]] = 0;
            else if (op == 59 && n >= 4 && w[p + 2] < bound) { tag[w[p + 2]] &= ~48u; first_store[w[p + 2]] = 0; }
        }
        f = fe + 1;
    }

    free(lbl_inst); free(tag); free(def_at); free(first_store);
    if (!npatch) { free(offs); return NULL; }

    // Patches are discovered in increasing function/instruction order; deduplicate same insert_at just in case.
    uint32_t need_consts = (!cmin ? 4u : 0u) + (!cnmin ? 4u : 0u);
    size_t cap = (size_t)nw + need_consts + (size_t)npatch * 24u + 16u;
    uint32_t *out = malloc(cap * 4u);
    if (!out) { free(offs); return NULL; }

    size_t o = 0;
    for (uint32_t k = 0; k < 5; k++) out[o++] = w[k];
    uint32_t id = bound;
    int pidx = 0;
    uint32_t active_g = 0, active_rw_inst = 0, active_rw_op = 0;

    for (uint32_t k = 0; k < ni; k++) {
        if (k == fn) {
            if (!cmin)  { cmin  = id++; out[o++] = (4u << 16) | 43u; out[o++] = f32; out[o++] = cmin;  out[o++] = 0x00800000u; }
            if (!cnmin) { cnmin = id++; out[o++] = (4u << 16) | 43u; out[o++] = f32; out[o++] = cnmin; out[o++] = 0x80800000u; }
        }
        while (pidx < npatch && patches[pidx].insert_at == k) {
            patch_t pt = patches[pidx++];
            uint32_t wld = id++, gt = id++, lt = id++, nz = id++, g = id++;
            out[o++] = (4u << 16) | 61u;  out[o++] = f32; out[o++] = wld; out[o++] = pt.den_ptr;
            out[o++] = (5u << 16) | 186u; out[o++] = bt;  out[o++] = gt;  out[o++] = wld; out[o++] = cmin;   // OpFOrdGreaterThan
            out[o++] = (5u << 16) | 184u; out[o++] = bt;  out[o++] = lt;  out[o++] = wld; out[o++] = cnmin;  // OpFOrdLessThan
            out[o++] = (5u << 16) | 166u; out[o++] = bt;  out[o++] = nz;  out[o++] = gt;  out[o++] = lt;     // OpLogicalOr
            out[o++] = (5u << 16) | 167u; out[o++] = bt;  out[o++] = g;   out[o++] = pt.cond_id; out[o++] = nz;   // OpLogicalAnd
            active_g = g; active_rw_inst = pt.rewrite_inst; active_rw_op = pt.rewrite_op_idx;
        }
        uint32_t p = offs[k], n = w[p] >> 16;
        size_t inst_out = o;
        for (uint32_t j = 0; j < n; j++) out[o++] = w[p + j];
        if (active_g && k == active_rw_inst) {
            out[inst_out + active_rw_op] = active_g;
            active_g = 0;
        }
    }

    out[3] = id;
    free(offs);
    if (onw) *onw = (uint32_t)o;
    return out;
}
