"""A sparse texture's tiled levels and tile size (nvn_tex.c nvn_tex_sparse_tiles, what nvnTexture(Builder)GetSparseTileLayout answers). The tile shapes and the
zero tile of a texture with no tiled level are what SDK 4.5.0's own NVN computes (its nnSdk, +0x2d4248 to +0x2d4544)."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

NVN = Path(__file__).resolve().parents[1] / 'nxnative/dm/gfx/nvn'

HARNESS = r'''
#include <stdint.h>
#include <stdio.h>
#include "nvn_tex.h"
int main(void) {
    static const struct { nvn_texdesc d; int n; uint32_t w, h, z; } t[] = {   // target, format, flags, samples, width, height, depth, levels, stride, block height
        {{1, 0x25, 0x20, 0, 32, 32, 1, 1, 0, 0}, 0, 0, 0, 0},           // RGBA8 smaller than a tile: all mip tail (Ys VIII's "white")
        {{1, 0x25, 0x20, 0, 128, 64, 1, 1, 0, 0}, 0, 0, 0, 0},          // one side smaller
        {{1, 0x25, 0x20, 0, 128, 128, 1, 1, 0, 0}, 1, 128, 128, 1},     // exactly one tile
        {{1, 0x25, 0x20, 0, 512, 512, 1, 10, 0, 0}, 3, 128, 128, 1},    // 512, 256, 128; the rest is the tail
        {{1, 0x01, 0x20, 0, 512, 512, 1, 1, 0, 0}, 1, 256, 256, 1},     // R8
        {{1, 0x42, 0x20, 0, 1024, 512, 1, 1, 0, 0}, 1, 512, 256, 1},    // BC1: 128x64 blocks
        {{1, 0x25, 0, 0, 512, 512, 1, 1, 0, 0}, 0, 0, 0, 0},            // not sparse
    };
    for (unsigned i = 0; i < sizeof t / sizeof *t; i++) {
        uint32_t w = 9, h = 9, z = 9; int n = nvn_tex_sparse_tiles(&t[i].d, &w, &h, &z);
        if (n != t[i].n || w != t[i].w || h != t[i].h || z != t[i].z) { fprintf(stderr, "case %u: %d levels, tile %ux%ux%u\n", i, n, w, h, z); return 1; }
    }
    return 0;
}
'''


@unittest.skipUnless(shutil.which('cc'), 'a host C compiler is required')
class SparseTiles(unittest.TestCase):
    def test_tiles(self):
        with tempfile.TemporaryDirectory(prefix='nx2a-sparse-') as tmp:
            c = Path(tmp) / 'harness.c'; c.write_text(HARNESS, encoding='utf-8')
            exe = c.with_suffix('.exe' if os.name == 'nt' else '')
            subprocess.run(['cc', '-std=c11', '-Wall', '-Werror', '-I', str(NVN), str(c), str(NVN / 'nvn_tex.c'), '-o', str(exe)], check=True, capture_output=True, text=True)
            r = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)


if __name__ == '__main__': unittest.main()
