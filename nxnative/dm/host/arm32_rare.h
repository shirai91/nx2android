// The ARM32 instructions arm32_xlate.c leaves to the runtime because games run them rarely (arm32_fallback_insn, hle_arm32.c): saturating adds (an audio decoder), single-lane and
// all-lane NEON loads and stores, VQDMULH, VCNT, long multiplies by a scalar, and the AES / SHA instructions of the SDK's crypto. Found by listing every word of Rune Factory 4
// Special's modules without a translation; tests/test_arm32_rare.py compares them with what an ARM CPU in AArch32 state computed. Returns 0 for an instruction it does not know
#pragma once
#include <arm_neon.h>
#include <stdint.h>
#include <string.h>
#include "arm32.h"

static int32_t a32_satq(int64_t v, uint32_t *q) {
    if (v > INT32_MAX) { *q |= 1u << 27; return INT32_MAX; }
    if (v < INT32_MIN) { *q |= 1u << 27; return INT32_MIN; }
    return (int32_t)v;
}
// VLDn / VSTn of one lane, VLDn to all lanes. D registers lie in ctx->v 8 bytes apart (16 of them: Horizon's 32-bit games have D0-D31, kept as Q0-Q15)
static int a32_vld_lane(uint32_t w, arm32_ctx_t *c, uint8_t *mem) {
    int load = w >> 21 & 1, n = (int)(w >> 8 & 3) + 1, szf = (int)(w >> 10 & 3), ia = (int)(w >> 4 & 15), rn = (int)(w >> 16 & 15), rm = (int)(w & 15);
    int d = (int)((w >> 22 & 1) << 4 | (w >> 12 & 15)), inc = 1, lane = 0, all = szf == 3, sz, regs = 1;
    if (all) {
        if (!load) return 0;
        sz = ia >> 2 & 3; if (sz == 3) sz = 2;
        if (n == 1) regs = (ia >> 1 & 1) + 1; else inc = (ia >> 1 & 1) + 1;   // T
    } else {
        sz = szf; lane = ia >> (sz + 1);
        if (n > 1 && sz == 1) inc = (ia >> 1 & 1) + 1;
        if (n > 1 && sz == 2) inc = (ia >> 2 & 1) + 1;
    }
    int es = 1 << sz; uint8_t *p = mem + c->r[rn];
    if (d + (n - 1) * inc + regs - 1 > 31) return 0;
    for (int i = 0; i < n; i++, p += es) {
        uint8_t *v = c->v + 8 * (d + i * inc);
        if (all) for (int k = 0; k < 8 * regs; k += es) memcpy(v + k, p, (size_t)es);
        else if (load) memcpy(v + lane * es, p, (size_t)es);
        else memcpy(p, v + lane * es, (size_t)es);
    }
    if (rm == 13) c->r[rn] += (uint32_t)(n * es); else if (rm != 15) c->r[rn] += c->r[rm];
    return 1;
}
__attribute__((target("+aes+sha2"))) static int a32_crypto(uint32_t w, arm32_ctx_t *c, int d, int n, int m) {
    if ((d | m) & 1) return 0;
    uint8_t *D = c->v + 8 * d, *N = c->v + 8 * (n & ~1), *M = c->v + 8 * m;
    uint8x16_t d8 = vld1q_u8(D), m8 = vld1q_u8(M); uint32x4_t dv = vreinterpretq_u32_u8(d8), mv = vreinterpretq_u32_u8(m8), nv = vreinterpretq_u32_u8(vld1q_u8(N)), r;
    if ((w & 0xFFBF0F10u) == 0xF3B00300u) {
        switch (w >> 6 & 3) {
        case 0: d8 = vaeseq_u8(d8, m8); break;
        case 1: d8 = vaesdq_u8(d8, m8); break;
        case 2: d8 = vaesmcq_u8(m8); break;
        default: d8 = vaesimcq_u8(m8); break;
        }
        vst1q_u8(D, d8); return 1;
    }
    if ((w & 0xFFBF0FD0u) == 0xF3B902C0u) r = vsetq_lane_u32(vsha1h_u32(vgetq_lane_u32(mv, 0)), vdupq_n_u32(0), 0);
    else if ((w & 0xFFBF0FD0u) == 0xF3BA0380u) r = vsha1su1q_u32(dv, mv);
    else if ((w & 0xFFBF0FD0u) == 0xF3BA03C0u) r = vsha256su0q_u32(dv, mv);
    else if ((w & 0xFF800F50u) == 0xF2000C40u && !(n & 1)) {
        uint32_t e = vgetq_lane_u32(nv, 0);
        switch (w >> 20 & 3) {
        case 0: r = vsha1cq_u32(dv, e, mv); break;
        case 1: r = vsha1pq_u32(dv, e, mv); break;
        case 2: r = vsha1mq_u32(dv, e, mv); break;
        default: r = vsha1su0q_u32(dv, nv, mv); break;
        }
    } else if ((w & 0xFF800F50u) == 0xF3000C40u && !(n & 1)) {
        switch (w >> 20 & 3) {
        case 0: r = vsha256hq_u32(dv, nv, mv); break;
        case 1: r = vsha256h2q_u32(dv, nv, mv); break;
        case 2: r = vsha256su1q_u32(dv, nv, mv); break;
        default: return 0;
        }
    } else return 0;
    vst1q_u32((uint32_t *)D, r); return 1;
}
static int arm32_rare_insn(uint32_t w, arm32_ctx_t *c, uint8_t *mem) {
    // QADD, QSUB, QDADD, QDSUB (the condition was checked by the translated code)
    if ((w & 0x0F900FF0u) == 0x01000050u && w >> 28 != 15) {
        int64_t a = (int32_t)c->r[w & 15], b = (int32_t)c->r[w >> 16 & 15]; int op = (int)(w >> 21 & 3);
        if (op & 2) b = a32_satq(2 * b, &c->q_ge);
        c->r[w >> 12 & 15] = (uint32_t)a32_satq(op & 1 ? a - b : a + b, &c->q_ge);
        return 1;
    }
    if ((w & 0xFF900000u) == 0xF4800000u) return a32_vld_lane(w, c, mem);
    int d = (int)((w >> 22 & 1) << 4 | (w >> 12 & 15)), n = (int)((w >> 7 & 1) << 4 | (w >> 16 & 15)), m = (int)((w >> 5 & 1) << 4 | (w & 15)), q = (int)(w >> 6 & 1);
    uint8_t *D = c->v + 8 * d, *N = c->v + 8 * n, *M = c->v + 8 * m;
    if ((w & 0xFFBF0F90u) == 0xF3B00500u) {   // VCNT.8
        if (q && ((d | m) & 1)) return 0;
        for (int i = 0; i < (q ? 16 : 8); i++) D[i] = (uint8_t)__builtin_popcount(M[i]);
        return 1;
    }
    if ((w & 0xFE800F10u) == 0xF2000B00u && ((w >> 20 & 3) == 1 || (w >> 20 & 3) == 2)) {   // VQDMULH, VQRDMULH (bit 24) .S16 / .S32
        if (q && ((d | n | m) & 1)) return 0;
        int rnd = (int)(w >> 24 & 1), s32 = (w >> 20 & 3) == 2; uint8_t nb[16], mb[16]; size_t len = q ? 16 : 8; memcpy(nb, N, len); memcpy(mb, M, len);
        if (s32) { int32x4_t a = vld1q_s32((int32_t *)nb), b = vld1q_s32((int32_t *)mb), r = rnd ? vqrdmulhq_s32(a, b) : vqdmulhq_s32(a, b); memcpy(D, &r, len); }
        else { int16x8_t a = vld1q_s16((int16_t *)nb), b = vld1q_s16((int16_t *)mb), r = rnd ? vqrdmulhq_s16(a, b) : vqdmulhq_s16(a, b); memcpy(D, &r, len); }
        return 1;
    }
    if ((w >> 20 & 3) != 3 && ((w & 0xFE800B50u) == 0xF2800240u || (w & 0xFE800F50u) == 0xF2800A40u)) {   // VMLAL, VMLSL, VMULL by a scalar
        int size = (int)(w >> 20 & 3), uns = (int)(w >> 24 & 1), op = (int)(w >> 10 & 3); if ((size != 1 && size != 2) || (d & 1)) return 0;
        int vm = (int)(w & 15), k = (int)(w >> 5 & 1); uint8_t nb[8]; memcpy(nb, N, 8);
        if (size == 1) {
            int16_t s; memcpy(&s, c->v + 8 * (vm & 7) + 2 * (k << 1 | vm >> 3), 2);
            for (int i = 0; i < 4; i++) { uint16_t a; uint32_t x, p; memcpy(&a, nb + 2 * i, 2); memcpy(&x, D + 4 * i, 4);
                p = uns ? (uint32_t)a * (uint16_t)s : (uint32_t)((int32_t)(int16_t)a * s); x = op == 0 ? x + p : op == 1 ? x - p : p; memcpy(D + 4 * i, &x, 4); }
        } else {
            int32_t s; memcpy(&s, c->v + 8 * vm + 4 * k, 4);
            for (int i = 0; i < 2; i++) { uint32_t a; uint64_t x, p; memcpy(&a, nb + 4 * i, 4); memcpy(&x, D + 8 * i, 8);
                p = uns ? (uint64_t)a * (uint32_t)s : (uint64_t)((int64_t)(int32_t)a * s); x = op == 0 ? x + p : op == 1 ? x - p : p; memcpy(D + 8 * i, &x, 8); }
        }
        return 1;
    }
    return a32_crypto(w, c, d, n, m);
}
