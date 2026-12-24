// The plan of the frame generation passes (gfx_vk_framegen.c): which images there are, which shader reads and writes which of them, and in what order. No Vulkan
// here, so tests/test_framegen_plan.py checks it on the host.
// The passes are those of Lossless Scaling's LSFG 3.1 "performance" shaders, which the player's own Lossless.dll holds. What each shader reads and writes, the image
// formats, the samplers and the uniform block were learned from lsfg-vk 1.0.0 (MIT, dm/third_party/lsfg-vk/LICENSE); the planning and the ordering are this file's.
//   mips      the newest frame's brightness at 7 sizes (the flow scale sets the first)
//   alpha     each size's features, kept for the last 3 frames
//   beta      how the features changed over those 3 frames, at 6 sizes
//   gamma     the motion, from the coarsest size to the finest (7 steps), for one moment between two frames
//   delta     beside gamma's last 3 steps: a second motion and a mask
//   generate  the picture at that moment, from both frames and the finest motions
// mips, alpha and beta run once per game frame; the rest once per generated frame. Passes that do not read each other's results share a stage, and only a new stage
// needs a barrier: 10 stages for the shared part and 36 for a generated frame, where a barrier after every pass would be 34 and 66
#pragma once
#include <stdint.h>
#include <string.h>

enum { FG_SHADERS = 25, FG_MAXGEN = 3, FG_LEVELS = 7, FG_HISTORY = 3 };
// The shaders in the bundle's order (porter/framegen.py SHADERS: resource 255, 256, then 280 to 302)
enum { FGS_MIPS, FGS_GENERATE, FGS_FLOW0, FGS_DELTA5, FGS_GAMMA1, FGS_GAMMA2, FGS_GAMMA3, FGS_GAMMA4, FGS_DELTA1, FGS_DELTA2, FGS_DELTA3, FGS_DELTA4,
       FGS_ALPHA0, FGS_ALPHA1, FGS_ALPHA2, FGS_ALPHA3, FGS_DELTA6, FGS_DELTA7, FGS_DELTA8, FGS_DELTA9, FGS_BETA0, FGS_BETA1, FGS_BETA2, FGS_BETA3, FGS_BETA4 };
// ubo: it reads the uniform block; samplers; in: sampled images; out: storage images; tile: log2 of its workgroup's side; white: outside the image its first sampler
// reads opaque white (else transparent black; a second sampler always repeats the edge)
typedef struct { uint8_t ubo, samplers, in, out, tile, white; } fg_shader;
static const fg_shader FG_SHADER[FG_SHADERS] = {
    [FGS_MIPS]   = {1, 1, 1, 7, 6, 0}, [FGS_GENERATE] = {1, 2, 5, 1, 4, 0}, [FGS_FLOW0]  = {1, 2, 5, 3, 3, 1}, [FGS_DELTA5] = {1, 2, 6, 1, 3, 1},
    [FGS_GAMMA1] = {0, 1, 3, 2, 3, 0}, [FGS_GAMMA2]   = {0, 1, 2, 2, 3, 0}, [FGS_GAMMA3] = {0, 1, 2, 2, 3, 0}, [FGS_GAMMA4] = {1, 2, 4, 1, 3, 0},
    [FGS_DELTA1] = {0, 1, 3, 2, 3, 0}, [FGS_DELTA2]   = {0, 1, 2, 2, 3, 0}, [FGS_DELTA3] = {0, 1, 2, 2, 3, 0}, [FGS_DELTA4] = {1, 2, 4, 1, 3, 0},
    [FGS_ALPHA0] = {0, 1, 1, 1, 3, 0}, [FGS_ALPHA1]   = {0, 1, 1, 1, 3, 0}, [FGS_ALPHA2] = {0, 1, 1, 2, 3, 0}, [FGS_ALPHA3] = {0, 1, 2, 2, 3, 0},
    [FGS_DELTA6] = {0, 1, 1, 1, 3, 0}, [FGS_DELTA7]   = {0, 1, 1, 1, 3, 0}, [FGS_DELTA8] = {0, 1, 1, 1, 3, 0}, [FGS_DELTA9] = {1, 2, 2, 1, 3, 0},
    [FGS_BETA0]  = {0, 1, 6, 2, 3, 1}, [FGS_BETA1]    = {0, 1, 2, 2, 3, 0}, [FGS_BETA2]  = {0, 1, 2, 2, 3, 0}, [FGS_BETA3]  = {0, 1, 2, 2, 3, 0},
    [FGS_BETA4]  = {1, 1, 2, 6, 5, 0},
};
// The images' kinds. FGI_FRAME: a game frame (blitted in); FGI_RESULT: the generated frame; FGI_NONE: the 1x1 black image that stands in where a first step has no
// earlier step to read
enum { FGI_FRAME, FGI_RESULT, FGI_NONE, FGI_R8, FGI_RGBA8, FGI_RGBA16F };
enum { FG_FRAME0 = 0, FG_FRAME1, FG_RESULT, FG_NONE, FG_MAXIMG = 176, FG_MAXPASS = 112, FG_MAXIN = 6, FG_MAXOUT = 7 };
enum { FGT_START, FGT_MIDDLE, FGT_MOMENT };                    // the uniform block's time: 0, 0.5, or the generated frame's place between the two
enum { FGF_NONE, FGF_FIRST_GAMMA, FGF_FIRST_DELTA, FG_FLAGS };   // and its "there is no earlier step" flags
typedef struct { uint8_t kind; uint32_t w, h; } fg_image;
// turns: how many descriptor sets it has, taken in turn by the game frame's number (the history images rotate instead of being copied)
typedef struct { uint8_t shader, stage, flag, time, turns; uint32_t gx, gy; int16_t in[FG_HISTORY][FG_MAXIN], out[FG_HISTORY][FG_MAXOUT]; } fg_pass;
// nown: the first passes, which read their own game frame only; nshared: those and the ones that compare the history, run once per game frame
typedef struct { int nimg, npass, nown, nshared, nset; fg_image img[FG_MAXIMG]; fg_pass pass[FG_MAXPASS]; } fg_plan;

// ---- when to generate, and when to try again ----
// The game frame made at `at` follows the one made at `last` (ns): after a longer gap (a load, the pause menu) the picture between them would mix two moments that
// have nothing to do with each other. A game that asks for few frames a second has its own period between them, so two of those always follow
static int fg_follows(uint64_t last, uint64_t at, double period) {
    double most = period * 2 > 0.1 ? period * 2 : 0.1;
    return last && at >= last && (double)(at - last) <= most * 1e9;
}
// How long to wait before trying again when memory ran out `times` times in a row (1 or more): 1, 2, 4, 8, then 10 seconds
enum { FG_WAIT_MOST = 10 };
static uint32_t fg_wait_s(int times) { return times > 4 ? FG_WAIT_MOST : 1u << (times - 1); }

static uint32_t fg_least1(uint32_t v) { return v ? v : 1; }
static int fg_img(fg_plan *p, int kind, uint32_t w, uint32_t h) { p->img[p->nimg] = (fg_image){(uint8_t)kind, fg_least1(w), fg_least1(h)}; return p->nimg++; }
static fg_pass *fg_add(fg_plan *p, int shader, int stage, int turns, uint32_t w, uint32_t h) {   // w, h: the size its workgroups cover
    fg_pass *a = &p->pass[p->npass++]; memset(a, 0, sizeof *a); uint32_t up = (1u << FG_SHADER[shader].tile) - 1;
    a->shader = (uint8_t)shader; a->stage = (uint8_t)stage; a->turns = (uint8_t)turns; a->gx = (fg_least1(w) + up) >> FG_SHADER[shader].tile; a->gy = (fg_least1(h) + up) >> FG_SHADER[shader].tile;
    p->nset += turns; return a;
}
static void fg_io(fg_pass *a, int turn, const int *in, const int *out) {   // the images of one turn, as many as the shader takes
    for (int i = 0; i < FG_SHADER[a->shader].in; i++) a->in[turn][i] = (int16_t)in[i];
    for (int i = 0; i < FG_SHADER[a->shader].out; i++) a->out[turn][i] = (int16_t)out[i];
}
#define FG_IO(a, turn, outs, ...) fg_io(a, turn, (const int[]){__VA_ARGS__}, outs)

// The five steps gamma and delta share: features of the last two frames and the step before (prev) into a motion (out), helped by beta's image of that size
typedef struct { int a[3], b[2], out; } fg_flow;
static void fg_flow_step(fg_plan *p, const fg_flow *f, int j, int stage, int delta, int flag, int feat[FG_HISTORY][2], int prev, int beta, uint32_t w, uint32_t h) {
    static const uint8_t SH[2][5] = {{FGS_FLOW0, FGS_GAMMA1, FGS_GAMMA2, FGS_GAMMA3, FGS_GAMMA4}, {FGS_FLOW0, FGS_DELTA1, FGS_DELTA2, FGS_DELTA3, FGS_DELTA4}};
    fg_pass *a = fg_add(p, SH[delta][j], stage, j == 0 ? FG_HISTORY : 1, w, h); a->flag = (uint8_t)flag; a->time = FGT_MOMENT;
    if (j == 0) for (int t = 0; t < FG_HISTORY; t++) FG_IO(a, t, f->a, feat[(t + 2) % 3][0], feat[(t + 2) % 3][1], feat[t][0], feat[t][1], prev);
    else if (j == 1) FG_IO(a, 0, f->b, f->a[0], f->a[1], f->a[2]);
    else if (j == 2) FG_IO(a, 0, f->a, f->b[0], f->b[1]);
    else if (j == 3) FG_IO(a, 0, f->b, f->a[0], f->a[1]);
    else FG_IO(a, 0, &f->out, f->b[0], f->b[1], prev, beta);
}
// w, h: the game's picture; flow: the flow scale in percent (the size the motion is searched at)
static void fg_plan_make(fg_plan *p, uint32_t w, uint32_t h, int flow) {
    memset(p, 0, sizeof *p); int stage = 0;
    fg_img(p, FGI_FRAME, w, h); fg_img(p, FGI_FRAME, w, h); fg_img(p, FGI_RESULT, w, h); fg_img(p, FGI_NONE, 1, 1);
    uint32_t fw = fg_least1(w * (uint32_t)flow / 100), fh = fg_least1(h * (uint32_t)flow / 100);
    int mip[FG_LEVELS]; for (int i = 0; i < FG_LEVELS; i++) mip[i] = fg_img(p, FGI_R8, fw >> i, fh >> i);
    fg_pass *a = fg_add(p, FGS_MIPS, stage++, 2, fw, fh); a->time = FGT_START;
    FG_IO(a, 0, mip, FG_FRAME0); FG_IO(a, 1, mip, FG_FRAME1);

    int feat[FG_LEVELS][FG_HISTORY][2], half[FG_LEVELS][2], quarter[FG_LEVELS][2]; uint32_t hw[FG_LEVELS], hh[FG_LEVELS], qw[FG_LEVELS], qh[FG_LEVELS];
    for (int i = 0; i < FG_LEVELS; i++) {
        hw[i] = (p->img[mip[i]].w + 1) >> 1; hh[i] = (p->img[mip[i]].h + 1) >> 1; qw[i] = (hw[i] + 1) >> 1; qh[i] = (hh[i] + 1) >> 1;
        for (int k = 0; k < 2; k++) { half[i][k] = fg_img(p, FGI_RGBA8, hw[i], hh[i]); quarter[i][k] = fg_img(p, FGI_RGBA8, qw[i], qh[i]); }
        for (int t = 0; t < FG_HISTORY; t++) for (int k = 0; k < 2; k++) feat[i][t][k] = fg_img(p, FGI_RGBA8, qw[i], qh[i]);
    }
    for (int i = 0; i < FG_LEVELS; i++) FG_IO(fg_add(p, FGS_ALPHA0, stage, 1, hw[i], hh[i]), 0, &half[i][0], mip[i]);
    stage++;
    for (int i = 0; i < FG_LEVELS; i++) FG_IO(fg_add(p, FGS_ALPHA1, stage, 1, hw[i], hh[i]), 0, &half[i][1], half[i][0]);
    stage++;
    for (int i = 0; i < FG_LEVELS; i++) FG_IO(fg_add(p, FGS_ALPHA2, stage, 1, qw[i], qh[i]), 0, quarter[i], half[i][1]);
    stage++;
    for (int i = 0; i < FG_LEVELS; i++) { a = fg_add(p, FGS_ALPHA3, stage, FG_HISTORY, qw[i], qh[i]); for (int t = 0; t < FG_HISTORY; t++) FG_IO(a, t, feat[i][t], quarter[i][0], quarter[i][1]); }
    stage++;

    p->nown = p->npass;
    int b1[2], b2[2], beta[FG_LEVELS - 1], (*f0)[2] = feat[0];
    for (int k = 0; k < 2; k++) { b1[k] = fg_img(p, FGI_RGBA8, qw[0], qh[0]); b2[k] = fg_img(p, FGI_RGBA8, qw[0], qh[0]); }
    for (int i = 0; i < FG_LEVELS - 1; i++) beta[i] = fg_img(p, FGI_R8, qw[0] >> i, qh[0] >> i);
    a = fg_add(p, FGS_BETA0, stage++, FG_HISTORY, qw[0], qh[0]);   // the oldest frame's features first
    for (int t = 0; t < FG_HISTORY; t++) { int o = (t + 1) % 3, m = (t + 2) % 3; FG_IO(a, t, b1, f0[o][0], f0[o][1], f0[m][0], f0[m][1], f0[t][0], f0[t][1]); }
    FG_IO(fg_add(p, FGS_BETA1, stage++, 1, qw[0], qh[0]), 0, b2, b1[0], b1[1]);
    FG_IO(fg_add(p, FGS_BETA2, stage++, 1, qw[0], qh[0]), 0, b1, b2[0], b2[1]);
    FG_IO(fg_add(p, FGS_BETA3, stage++, 1, qw[0], qh[0]), 0, b2, b1[0], b1[1]);
    a = fg_add(p, FGS_BETA4, stage++, 1, qw[0], qh[0]); a->time = FGT_MIDDLE; FG_IO(a, 0, beta, b2[0], b2[1]);
    p->nshared = p->npass;

    int gamma = FG_NONE, dmotion = FG_NONE, dmask = FG_NONE;   // the step before's results
    for (int i = 0; i < FG_LEVELS; i++) {
        int l = FG_LEVELS - 1 - i, bl = l < FG_LEVELS - 1 ? l : FG_LEVELS - 2, d = i - 4; uint32_t sw = qw[l], sh = qh[l]; fg_flow g, m = {{0}, {0}, 0}; int ma = 0, mb = 0, mask = 0;
        for (int k = 0; k < 3; k++) g.a[k] = fg_img(p, FGI_RGBA8, sw, sh);
        for (int k = 0; k < 2; k++) g.b[k] = fg_img(p, FGI_RGBA8, sw, sh);
        g.out = fg_img(p, FGI_RGBA16F, sw, sh);
        if (d >= 0) {
            for (int k = 0; k < 3; k++) m.a[k] = fg_img(p, FGI_RGBA8, sw, sh);
            for (int k = 0; k < 2; k++) m.b[k] = fg_img(p, FGI_RGBA8, sw, sh);
            m.out = fg_img(p, FGI_RGBA16F, sw, sh); ma = fg_img(p, FGI_RGBA8, sw, sh); mb = fg_img(p, FGI_RGBA8, sw, sh); mask = fg_img(p, FGI_RGBA16F, sw, sh);
        }
        int dg = d > 0 ? gamma : FG_NONE, df = d > 0 ? FGF_NONE : FGF_FIRST_DELTA;   // delta's first step takes nothing from gamma's step before
        for (int j = 0; j < 5; j++, stage++) {
            fg_flow_step(p, &g, j, stage, 0, i ? FGF_NONE : FGF_FIRST_GAMMA, feat[l], gamma, beta[bl], sw, sh);
            if (d < 0) continue;
            fg_flow_step(p, &m, j, stage, 1, df, feat[l], dg, beta[bl], sw, sh);
            static const uint8_t SH[5] = {FGS_DELTA5, FGS_DELTA6, FGS_DELTA7, FGS_DELTA8, FGS_DELTA9};
            a = fg_add(p, SH[j], stage, j == 0 ? FG_HISTORY : 1, sw, sh); a->flag = (uint8_t)df; a->time = FGT_MOMENT;
            if (j == 0) for (int t = 0; t < FG_HISTORY; t++) { int m2 = (t + 2) % 3; FG_IO(a, t, &ma, feat[l][m2][0], feat[l][m2][1], feat[l][t][0], feat[l][t][1], dg, dmotion); }
            else if (j == 4) FG_IO(a, 0, &mask, mb, dmask);
            else if (j & 1) FG_IO(a, 0, &mb, ma);
            else FG_IO(a, 0, &ma, mb);
        }
        gamma = g.out; if (d >= 0) { dmotion = m.out; dmask = mask; }
    }
    a = fg_add(p, FGS_GENERATE, stage, 2, w, h); a->time = FGT_MOMENT; const int result = FG_RESULT;   // the frame before, then the newest one
    FG_IO(a, 0, &result, FG_FRAME1, FG_FRAME0, gamma, dmotion, dmask); FG_IO(a, 1, &result, FG_FRAME0, FG_FRAME1, gamma, dmotion, dmask);
}
