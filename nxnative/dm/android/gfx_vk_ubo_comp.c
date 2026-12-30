// Android port, Vulkan backend: uniform buffer loads that pick a vector component at a run-time index, rewritten as a load of the whole vector and
// OpVectorExtractDynamic (see gfx_vk.h; called by gfx_vk_shader.c vk_shader when DM_VK_UBO_COMPONENT is on).
// Plain C over the SPIR-V words, without Vulkan, so tests/test_vk_ubo_component.py builds and checks it on the PC.
//
// Maxwell reads a constant buffer at a register offset (LDC) per thread; the translator writes it as an access chain into the uniform block's vec4 array:
// row offset >> 4, then component (offset >> 2) & 3, both computed in the shader. Vulkan allows both to differ between invocations. The Turnip (Mesa) driver
// shipped as vulkan.ad07xx.so (AYN Odin 2, Adreno 740) does not give each invocation its own component when that index is not a constant: Pokémon Violet's
// deferred lighting shader 8bc9341cecc2ce7d reads material parameters at (G-buffer material id & 7) * 16 + 496, and in a wave that holds both hair and skin
// pixels the hair pixels came out white. Those waves are 8 pixel rows high, so every hair edge over skin or background was a staircase of white 8-row steps.
// NonUniform decorations and Volatile loads changed nothing; a loop over the wave's distinct indices fixed it at 9 points of GPU busy (66 % to 75 % in the
// intro's office scene); loading the row's vector at the same per-pixel row index and taking the component from it fixes it at no measurable cost.
// A load is rewritten when its access chain's base is a Uniform variable of a Block struct, the chain's last index is not a constant and selects a component of
// a vector, the chain is used by the OpLoad right after it alone, and the indices before the last walk arrays and (with constant indices) struct members.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint32_t *spv_ubo_component(const uint32_t *w, uint32_t nw, uint32_t *onw, uint32_t *nsites);

enum { BLOCK = 1, UBO = 2, CONST = 4, VEC = 8, ARR = 16, STRUCT = 32 };

static int is_const(uint32_t op) { return op == 41 || op == 42 || op == 43 || op == 44 || op == 46 || (op >= 48 && op <= 51); }   // OpConstant*, OpSpecConstant*

// the vector type whose component the chain at w[i] (n words) picks with its last index, 0 when the chain is not that shape
// (type: a variable's pointer type; aux: an array's element type, a struct's instruction, a constant's value)
static uint32_t chain_vec(const uint32_t *w, uint32_t i, uint32_t n, uint32_t bound, const uint8_t *flag, const uint32_t *type, const uint32_t *ptr_to, const uint32_t *aux) {
    if (n < 5 || w[i + 3] >= bound || !(flag[w[i + 3]] & UBO) || (w[i + n - 1] < bound && flag[w[i + n - 1]] & CONST)) return 0;
    uint32_t t = type[w[i + 3]] < bound ? ptr_to[type[w[i + 3]]] : 0;
    for (uint32_t k = 4; k < n - 1; k++) {
        if (!t || t >= bound) return 0;
        if (flag[t] & ARR) t = aux[t];
        else if (flag[t] & STRUCT && w[i + k] < bound && flag[w[i + k]] & CONST) { uint32_t s = aux[t], m = aux[w[i + k]]; if (m + 2 >= (w[s] >> 16)) return 0; t = w[s + 2 + m]; }
        else return 0;
    }
    return t && t < bound && flag[t] & VEC ? t : 0;
}

typedef struct { uint32_t *w; uint32_t n, cap; } out_t;
static int put(out_t *o, const uint32_t *x, uint32_t n) {
    if (o->n + n > o->cap) { uint32_t c = o->cap ? o->cap : 1024; while (c < o->n + n) c *= 2; uint32_t *p = realloc(o->w, (size_t)c * 4); if (!p) return 0; o->w = p; o->cap = c; }
    memcpy(&o->w[o->n], x, (size_t)n * 4); o->n += n; return 1;
}

uint32_t *spv_ubo_component(const uint32_t *w, uint32_t nw, uint32_t *onw, uint32_t *nsites) {
    *nsites = 0;
    if (nw < 5 || w[0] != 0x07230203) return NULL;
    uint32_t bound = w[3];
    uint8_t *flag = calloc(bound, 1); uint32_t *type = calloc(bound, 4), *ptr_sc = calloc(bound, 4), *ptr_to = calloc(bound, 4), *uses = calloc(bound, 4), *aux = calloc(bound, 4), *pu = calloc(bound, 4);
    out_t o = {0}; uint32_t *res = NULL, first_fn = 0, sites = 0;
    if (!flag || !type || !ptr_sc || !ptr_to || !uses || !aux || !pu) goto done;
    for (uint32_t i = 5; i < nw;) {
        uint32_t n = w[i] >> 16, op = w[i] & 0xffff; if (!n || i + n > nw) goto done;
        if (op == 71 && n >= 3 && w[i + 2] == 2 && w[i + 1] < bound) flag[w[i + 1]] |= BLOCK;   // OpDecorate Block
        else if (op == 32 && n == 4 && w[i + 1] < bound) {   // OpTypePointer; pu: the first Uniform pointer to each type
            ptr_sc[w[i + 1]] = w[i + 2]; ptr_to[w[i + 1]] = w[i + 3]; if (w[i + 2] == 2 && w[i + 3] < bound && !pu[w[i + 3]]) pu[w[i + 3]] = w[i + 1]; }
        else if (op == 23 && n == 4 && w[i + 1] < bound) flag[w[i + 1]] |= VEC;
        else if ((op == 28 || op == 29) && n >= 3 && w[i + 1] < bound) { flag[w[i + 1]] |= ARR; aux[w[i + 1]] = w[i + 2]; }
        else if (op == 30 && n >= 2 && w[i + 1] < bound) { flag[w[i + 1]] |= STRUCT; aux[w[i + 1]] = i; }
        else if (op == 59 && n >= 4 && w[i + 2] < bound && w[i + 1] < bound) {   // OpVariable: a Uniform one of a Block struct is a uniform buffer
            type[w[i + 2]] = w[i + 1];
            if (w[i + 3] == 2 && ptr_sc[w[i + 1]] == 2 && ptr_to[w[i + 1]] < bound && flag[ptr_to[w[i + 1]]] & BLOCK) flag[w[i + 2]] |= UBO; }
        else if (op == 54 && !first_fn) first_fn = i;
        if (is_const(op) && n >= 3 && w[i + 2] < bound) { flag[w[i + 2]] |= CONST; if (op == 43 && n == 4) aux[w[i + 2]] = w[i + 3]; }
        if (op == 61 && n >= 4 && w[i + 3] < bound) uses[w[i + 3]]++;   // OpLoad's pointer
        else { for (uint32_t k = op == 65 || op == 66 ? 3 : 1; k < n; k++) if (w[i + k] < bound) uses[w[i + k]] += 2; }   // a chain's base and indices, any other
                                                                                                                       // mention (literals too: only ever fewer rewrites)
        i += n;
    }
    if (!first_fn) goto done;
    // the sites: OpAccessChain / OpInBoundsAccessChain of that shape, loaded once right after; the vector types that have no Uniform pointer yet
#define SITE(i, n) (((w[i] & 0xffff) == 65 || (w[i] & 0xffff) == 66) && (n) <= 24 && (i) + (n) < nw && (w[(i) + (n)] & 0xffff) == 61 && (w[(i) + (n)] >> 16) >= 4 && \
                    (w[(i) + (n)] >> 16) <= 7 && w[(i) + (n) + 3] == w[(i) + 2] && w[(i) + 2] < bound && uses[w[(i) + 2]] == 1)
    for (uint32_t i = first_fn; i < nw;) {
        uint32_t n = w[i] >> 16, v;
        if (SITE(i, n) && (v = chain_vec(w, i, n, bound, flag, type, ptr_to, aux))) { sites++; if (!pu[v]) pu[v] = UINT32_MAX; }
        i += n;
    }
    if (!sites) goto done;
    uint32_t nb = bound;
    if (!put(&o, w, first_fn)) goto done;   // header, types and globals; then the Uniform pointers the vectors need, before the first function
    for (uint32_t t = 0; t < bound; t++) if (pu[t] == UINT32_MAX) { pu[t] = nb++; uint32_t p[4] = {4u << 16 | 32, pu[t], 2, t}; if (!put(&o, p, 4)) goto done; }
    for (uint32_t i = first_fn; i < nw;) {
        uint32_t n = w[i] >> 16, v;
        if (SITE(i, n) && (v = chain_vec(w, i, n, bound, flag, type, ptr_to, aux))) {
            // %pv = chain to the vector (the indices but the last); %vv = OpLoad vector %pv (the load's memory operands); %r = OpVectorExtractDynamic %scalar %vv %last
            uint32_t ln = w[i + n] >> 16, pv = nb++, vv = nb++, ch[24], ld[8];
            memcpy(ch, &w[i], (size_t)(n - 1) * 4); ch[0] = (n - 1) << 16 | (w[i] & 0xffff); ch[1] = pu[v]; ch[2] = pv;
            memcpy(ld, &w[i + n], (size_t)ln * 4); ld[1] = v; ld[2] = vv; ld[3] = pv;
            uint32_t x[5] = {5u << 16 | 77, w[i + n + 1], w[i + n + 2], vv, w[i + n - 1]};
            if (!put(&o, ch, n - 1) || !put(&o, ld, ln) || !put(&o, x, 5)) goto done;
            (*nsites)++; i += n + ln; continue;
        }
        if (!put(&o, &w[i], n)) goto done;
        i += n;
    }
#undef SITE
    o.w[3] = nb; *onw = o.n; res = o.w; o.w = NULL;
done:
    free(o.w); free(flag); free(type); free(ptr_sc); free(ptr_to); free(uses); free(aux); free(pu);
    if (!res) *nsites = 0;
    return res;
}

// DM_VK_UBO_CONST_COMPONENT: the same chains, when the component index is in fact a constant. The translator computes a constant buffer read at byte offset
// x as vector (x >> 2) >> 2 and component (x >> 2) & 3, with x = (bone index * 48) + a constant: the low bits come from the constant alone, but the driver
// cannot see that through the shifts and the function variables the values pass through, so every component is its own scalar load at a run-time offset.
// Crash Team Racing Nitro-Fueled's skinning vertex shader aa6513a5485a1bc5 makes 322 such loads per vertex, ~42 ms of a ~48 ms frame on the Odin 2 (Turnip).
// Each integer is followed as (R >> s) + c, R an id whose low bits are known zero (a product by a constant, a left shift), through OpIAdd and OpISub by a
// constant, OpShiftRightLogical, OpBitwiseAnd with 2^t - 1, OpBitcast, OpCopyObject, and function variables stored once (in a block that dominates the
// load's). A chain whose last index is then a constant gets that constant, and its vector index becomes (R >> s) + c written out before the chain, so loads
// of one row share a base and differ by constants. R is used only where it dominates the chain (R's block dominates the store's, which dominates the load's, so the value loaded is the current R's in a loop too).
// Atelier Resleriana's surface shaders work out a light's row offset in the light loop, then read its shadow matrix behind an if: 12 to 24 of ~50 reads each.
enum { FVAR = 1, FVAR_BAD = 2, INT32 = 4, HAS = 8, KCONST = 16 };
typedef struct { uint32_t r, c; uint8_t s; } aff_t;   // value = (r >> s) + c; r == 0: the constant c

// which blocks dominate which: a bit set per block (row b, bit d: d dominates b), found by the usual fixed point over the branches. no[label id] = the block's
// row + 1, *stride = words per row. NULL (no memory, a module over 4096 blocks): the caller knows only the entry block and a block itself
static uint32_t *dominators(const uint32_t *w, uint32_t nw, uint32_t first_fn, uint32_t bound, uint32_t *no, uint32_t *stride) {
    uint32_t nb = 0, ne = 0, ce = 0, (*edge)[2] = NULL;
    for (uint32_t i = first_fn; i < nw; i += w[i] >> 16) if ((w[i] & 0xffff) == 248 && w[i + 1] < bound) no[w[i + 1]] = ++nb;
    if (!nb || nb > 4096) return NULL;
    uint32_t st = (nb + 31) / 32, *dom = malloc((size_t)nb * st * 4), cur = 0; uint8_t *start = calloc(nb, 1);
    if (!dom || !start) goto fail;
    for (uint32_t i = first_fn, n, first = 0; i < nw; i += n) {
        uint32_t op = w[i] & 0xffff; n = w[i] >> 16;
        if (op == 54) first = 1;
        else if (op == 248) { cur = no[w[i + 1]] - 1; if (first) start[cur] = 1; first = 0; }
        else if (op == 249 || op == 250 || op == 251) {   // OpBranch, OpBranchConditional, OpSwitch (a literal that happens to be a label's id: an edge too many, so only ever fewer dominators)
            for (uint32_t k = op == 249 ? 1 : 2; k < n; k++) if (w[i + k] < bound && no[w[i + k]]) {
                if (ne == ce) { ce = ce ? ce * 2 : 256; void *q = realloc(edge, (size_t)ce * sizeof *edge); if (!q) goto fail; edge = q; }
                edge[ne][0] = cur; edge[ne++][1] = no[w[i + k]] - 1; }
        }
    }
    for (uint32_t b = 0; b < nb; b++) { memset(&dom[b * st], start[b] ? 0 : 0xff, (size_t)st * 4); if (start[b]) dom[b * st + b / 32] |= 1u << (b & 31); }
    for (int again = 1; again;) {
        again = 0;
        for (uint32_t e = 0; e < ne; e++) {
            uint32_t *d = &dom[edge[e][1] * st], b = edge[e][1]; const uint32_t *s = &dom[edge[e][0] * st];
            for (uint32_t k = 0; k < st; k++) { uint32_t x = d[k] & (s[k] | (k == b / 32 ? 1u << (b & 31) : 0)); if (x != d[k]) { d[k] = x; again = 1; } }
        }
    }
    free(edge); free(start); *stride = st; return dom;
fail:
    free(edge); free(dom); free(start); return NULL;
}

uint32_t *spv_ubo_const_component(const uint32_t *w, uint32_t nw, uint32_t *onw, uint32_t *nsites) {
    *nsites = 0;
    if (nw < 5 || w[0] != 0x07230203) return NULL;
    uint32_t bound = w[3];
    uint8_t *flag = calloc(bound, 1), *fl = calloc(bound, 1), *align = calloc(bound, 1); aff_t *a = calloc(bound, sizeof *a);
    uint32_t *type = calloc(bound, 4), *ptr_sc = calloc(bound, 4), *ptr_to = calloc(bound, 4), *aux = calloc(bound, 4), *rtype = calloc(bound, 4), *blk = calloc(bound, 4);
    uint32_t *nstore = calloc(bound, 4), *sval = calloc(bound, 4), *sblk = calloc(bound, 4), *bno = calloc(bound, 4), *dom = NULL, dst = 0;
    uint32_t (*kt)[3] = NULL; uint32_t nk = 0, ck = 0;   // integer constants: type, value, id (the module's, then new ones)
    out_t f = {0}, o = {0}; uint32_t *res = NULL, first_fn = 0, nb = bound, nnew = 0, sites = 0;
    if (!flag || !fl || !align || !a || !type || !ptr_sc || !ptr_to || !aux || !rtype || !blk || !nstore || !sval || !sblk || !bno) goto done;
#define KPUT(t, v, id) do { if (nk == ck) { ck = ck ? ck * 2 : 256; void *p = realloc(kt, (size_t)ck * sizeof *kt); if (!p) goto done; kt = p; } \
                            kt[nk][0] = (t); kt[nk][1] = (v); kt[nk][2] = (id); nk++; } while (0)
    for (uint32_t i = 5; i < nw;) {
        uint32_t n = w[i] >> 16, op = w[i] & 0xffff; if (!n || i + n > nw) goto done;
        if (op == 54 && !first_fn) first_fn = i;
        if (!first_fn) {
            if (op == 71 && n >= 3 && w[i + 2] == 2 && w[i + 1] < bound) flag[w[i + 1]] |= BLOCK;
            else if (op == 32 && n == 4 && w[i + 1] < bound) { ptr_sc[w[i + 1]] = w[i + 2]; ptr_to[w[i + 1]] = w[i + 3]; }
            else if (op == 21 && n == 4 && w[i + 1] < bound && w[i + 2] == 32) fl[w[i + 1]] |= INT32;
            else if (op == 23 && n == 4 && w[i + 1] < bound) flag[w[i + 1]] |= VEC;
            else if ((op == 28 || op == 29) && n >= 3 && w[i + 1] < bound) { flag[w[i + 1]] |= ARR; aux[w[i + 1]] = w[i + 2]; }
            else if (op == 30 && n >= 2 && w[i + 1] < bound) { flag[w[i + 1]] |= STRUCT; aux[w[i + 1]] = i; }
            else if (op == 59 && n >= 4 && w[i + 2] < bound && w[i + 1] < bound) {
                type[w[i + 2]] = w[i + 1];
                if (w[i + 3] == 2 && ptr_sc[w[i + 1]] == 2 && ptr_to[w[i + 1]] < bound && flag[ptr_to[w[i + 1]]] & BLOCK) flag[w[i + 2]] |= UBO; }
            if (is_const(op) && n >= 3 && w[i + 2] < bound) {
                flag[w[i + 2]] |= CONST; rtype[w[i + 2]] = w[i + 1];
                if (op == 43 && n == 4 && w[i + 1] < bound && fl[w[i + 1]] & INT32) { aux[w[i + 2]] = w[i + 3]; fl[w[i + 2]] |= KCONST | HAS; a[w[i + 2]].c = w[i + 3]; KPUT(w[i + 1], w[i + 3], w[i + 2]); }
            }
        } else {   // function variables: forwarded only when stored once, directly, and otherwise only loaded
            if (op == 59 && n >= 4 && w[i + 3] == 7 && w[i + 2] < bound) fl[w[i + 2]] |= FVAR;
            else if (op == 62 && n >= 3 && w[i + 1] < bound) nstore[w[i + 1]]++;
            for (uint32_t k = 1; k < n; k++) {
                uint32_t x = w[i + k]; if (x >= bound || !(fl[x] & FVAR)) continue;
                if (!((op == 61 && k == 3) || (op == 62 && k == 1) || (op == 59 && k == 2))) fl[x] |= FVAR_BAD;
            }
        }
        i += n;
    }
    if (!first_fn) goto done;
    uint32_t cur = 0, entry = 0;
    dom = dominators(w, nw, first_fn, bound, bno, &dst);
#define AFF(x) ((x) < bound && fl[x] & HAS ? a[x] : (aff_t){(x), 0, 0})
#define ROOT(id, al) do { a[id] = (aff_t){(id), 0, 0}; align[id] = (uint8_t)((al) > 31 ? 31 : (al)); fl[id] |= HAS; } while (0)
#define DOMS(b) ((b) == entry || (b) == cur || (dom && (b) && cur && bno[w[(b) + 1]] && bno[w[cur + 1]] && \
                 dom[(bno[w[cur + 1]] - 1) * dst + (bno[w[(b) + 1]] - 1) / 32] >> ((bno[w[(b) + 1]] - 1) & 31) & 1))   // the block at b dominates the current one
#define OK(r) (!(r) || DOMS(blk[r]))
#define TZ(v) ((v) ? (uint32_t)__builtin_ctz(v) : 32u)
    for (uint32_t i = first_fn; i < nw;) {
        uint32_t n = w[i] >> 16, op = w[i] & 0xffff;
        if (op == 54) entry = 0;
        if (op == 248 && n == 2) { cur = i; if (!entry) entry = cur; }   // a block: the offset of its label
        // [op, result type, result id, ...]; the instructions without a result that have 3+ words are left out, and a definition comes before its uses
        int nores = op == 62 || op == 63 || op == 246 || op == 247 || op == 250 || op == 251 || op == 8 || op == 99 || op == 224 || op == 225 || op == 248;
        uint32_t id = n >= 3 && !nores ? w[i + 2] : 0;
        if (id && id < bound && !blk[id] && !rtype[id]) { blk[id] = cur; rtype[id] = w[i + 1]; }
        if (op == 62 && n >= 3 && w[i + 1] < bound) { sval[w[i + 1]] = w[i + 2]; sblk[w[i + 1]] = cur; }
        int isint = id && id < bound && w[i + 1] < bound && fl[w[i + 1]] & INT32;
        if (isint && op == 61 && n >= 4) {
            uint32_t p = w[i + 3];
            if (p < bound && (fl[p] & (FVAR | FVAR_BAD)) == FVAR && nstore[p] == 1 && sval[p] && DOMS(sblk[p])) {
                aff_t v = AFF(sval[p]); if (OK(v.r)) { a[id] = v; fl[id] |= HAS; } else ROOT(id, 0);
            } else ROOT(id, 0);
        } else if (isint && (op == 124 || op == 83) && n == 4) {   // OpBitcast, OpCopyObject
            uint32_t x = w[i + 3]; aff_t v = AFF(x);
            if (x < bound && fl[x] & HAS && (!v.r || (rtype[v.r] < bound && fl[rtype[v.r]] & INT32))) { a[id] = v; fl[id] |= HAS; } else ROOT(id, 0);
        } else if (isint && (op == 128 || op == 130) && n == 5) {   // OpIAdd, OpISub
            aff_t x = AFF(w[i + 3]), y = AFF(w[i + 4]);
            if (!y.r) { a[id] = (aff_t){x.r, op == 128 ? x.c + y.c : x.c - y.c, x.s}; fl[id] |= HAS; }
            else if (!x.r && op == 128) { a[id] = (aff_t){y.r, x.c + y.c, y.s}; fl[id] |= HAS; }
            else ROOT(id, 0);
        } else if (isint && op == 132 && n == 5) {   // OpIMul: the trailing zeros of a constant factor, and of the other when it is a root or constant
            aff_t x = AFF(w[i + 3]), y = AFF(w[i + 4]);
            if (!x.r && !y.r) { a[id] = (aff_t){0, x.c * y.c, 0}; fl[id] |= HAS; }
            else { aff_t k = !y.r ? y : x, v = !y.r ? x : y; uint32_t tv = v.r && !v.s && !v.c ? align[v.r] : 0; ROOT(id, (!k.r ? TZ(k.c) : 0) + tv); }
        } else if (isint && op == 196 && n == 5) {   // OpShiftLeftLogical by a constant
            aff_t x = AFF(w[i + 3]), y = AFF(w[i + 4]);
            if (!x.r && !y.r && y.c < 32) { a[id] = (aff_t){0, x.c << y.c, 0}; fl[id] |= HAS; }
            else ROOT(id, !y.r && y.c < 32 ? y.c + (x.r && !x.s && !x.c ? align[x.r] : 0) : 0);
        } else if (isint && op == 194 && n == 5) {   // OpShiftRightLogical by a constant: (R >> s) + c with R's low s + t bits zero shifts to (R >> s + t) + (c >> t)
            aff_t x = AFF(w[i + 3]), y = AFF(w[i + 4]);
            if (!y.r && y.c < 32 && !x.r) { a[id] = (aff_t){0, x.c >> y.c, 0}; fl[id] |= HAS; }
            else if (!y.r && y.c < 32 && x.s + y.c < 32 && align[x.r] >= x.s + y.c) { a[id] = (aff_t){x.r, (uint32_t)((int32_t)x.c >> y.c), (uint8_t)(x.s + y.c)}; fl[id] |= HAS; }
            else ROOT(id, 0);
        } else if (isint && op == 199 && n == 5) {   // OpBitwiseAnd with 2^t - 1
            aff_t x = AFF(w[i + 3]), y = AFF(w[i + 4]); if (x.r && !y.r) { } else { aff_t t = x; x = y; y = t; }
            uint32_t m = y.c, t = TZ(~m);
            if (!y.r && !x.r) { a[id] = (aff_t){0, x.c & m, 0}; fl[id] |= HAS; }
            else if (!y.r && m && !(m & (m + 1)) && x.s + t <= 32 && align[x.r] >= x.s + t) { a[id] = (aff_t){0, x.c & m, 0}; fl[id] |= HAS; }
            else ROOT(id, 0);
        } else if (id && id < bound && !(fl[id] & HAS) && isint) ROOT(id, 0);
        i += n;
    }
    // second pass: rewrite the chains; new instructions go to f, new constants to the list
#define KGET(t, v, out) do { uint32_t _f = 0; for (uint32_t _k = 0; _k < nk; _k++) if (kt[_k][0] == (t) && kt[_k][1] == (v)) { _f = kt[_k][2]; break; } \
                             if (!_f) { _f = nb++; KPUT((t), (v), _f); nnew++; } (out) = _f; } while (0)
    cur = 0; entry = 0;
    uint32_t nk0 = nk;
    for (uint32_t i = first_fn; i < nw;) {
        uint32_t n = w[i] >> 16, op = w[i] & 0xffff;
        if (op == 54) entry = 0;
        if (op == 248 && n == 2) { cur = i; if (!entry) entry = cur; }
        if ((op == 65 || op == 66) && n >= 6 && n <= 24 && chain_vec(w, i, n, bound, flag, type, ptr_to, aux)) {
            uint32_t L = w[i + n - 1], P = w[i + n - 2]; aff_t l = AFF(L), p = AFF(P);
            int pchg = P < bound && fl[P] & HAS && (p.r != P || p.s || p.c) && OK(p.r);
            if (L < bound && P < bound && fl[L] & HAS && !l.r && l.c < 4 && rtype[L] && rtype[P]) {
                uint32_t ch[24], tp = rtype[P], tl = rtype[L], v = 0, kl; memcpy(ch, &w[i], (size_t)n * 4);
                KGET(tl, l.c, kl); ch[n - 1] = kl;
                if (!pchg) v = P;
                else if (!p.r) KGET(tp, p.c, v);
                else {
                    v = p.r;
                    if (p.s) { uint32_t ks, t1 = nb++; KGET(tp, p.s, ks); uint32_t x[5] = {5u << 16 | 194, tp, t1, v, ks}; if (!put(&f, x, 5)) goto done; v = t1; }
                    if (p.c || (v == p.r && rtype[p.r] != tp)) { uint32_t kc, t2 = nb++; KGET(tp, p.c, kc); uint32_t x[5] = {5u << 16 | 128, tp, t2, v, kc}; if (!put(&f, x, 5)) goto done; v = t2; }
                }
                ch[n - 2] = v;
                if (!put(&f, ch, n)) goto done;
                sites++; i += n; continue;
            }
        }
        if (!put(&f, &w[i], n)) goto done;
        i += n;
    }
    if (!sites) goto done;
    if (!put(&o, w, first_fn)) goto done;
    for (uint32_t k = nk0; k < nk; k++) { uint32_t x[4] = {4u << 16 | 43, kt[k][0], kt[k][2], kt[k][1]}; if (!put(&o, x, 4)) goto done; }
    if (!put(&o, f.w, f.n)) goto done;
    o.w[3] = nb; *onw = o.n; *nsites = sites; res = o.w; o.w = NULL;
done:
#undef KPUT
#undef KGET
#undef AFF
#undef ROOT
#undef OK
#undef DOMS
#undef TZ
    free(f.w); free(o.w); free(flag); free(fl); free(align); free(a); free(type); free(ptr_sc); free(ptr_to); free(aux); free(rtype); free(blk); free(nstore); free(sval); free(sblk); free(bno); free(dom); free(kt);
    (void)nnew;
    return res;
}
