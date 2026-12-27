// One block-linear tile spans 64 bytes across and 2^tileH groups of eight block rows.
// Both WriteTexels and the upload must use the level's physical pitch, including padding.
#pragma once
#include "nvn_deswizzle.h"

typedef struct {
    uint64_t base;
    uint32_t cols, rows, tile_rows, tile_bytes;
    uint32_t width_bytes, height;
    unsigned th;
} nvn_bl_grid;

static inline int nvn_bl_grid_2d(const nvn_texdesc *d, const nvn_texlayout *layout, unsigned level, nvn_bl_grid *g) {
    uint64_t off, len; uint32_t slices, bpb; unsigned td;
    if (!nvn_tex_level_slice(d, layout, level, 0, &off, &len) ||
        nvn_deswizzle_geom(d, level, 0, &g->width_bytes, &g->height, &slices, &g->base, &g->th, &td, &bpb) ||
        g->base != off || slices != 1 || td || g->th > 5 || !g->width_bytes || !g->height || !bpb || 64 % bpb) return 0;
    g->cols = nvn_tex_level_gobs(d, level);
    g->tile_rows = 8u << g->th;
    g->tile_bytes = 64 * g->tile_rows;
    g->rows = 1 + (g->height - 1) / g->tile_rows;
    return g->cols == 1 + (g->width_bytes - 1) / 64 && (uint64_t)g->cols * g->rows <= len / g->tile_bytes;
}
