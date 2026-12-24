"""The frame generation passes (dm/android/gfx_vk_framegen_plan.h): every image is written before it is read, nothing in one stage depends on another pass of it, the
shader table is the porter's, and when a frame follows the last one or a try that ran out of memory is made again."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from porter import framegen

ROOT = Path(__file__).resolve().parents[1]
HARNESS = r'''
#include <assert.h>
#include <stdio.h>
#include "gfx_vk_framegen_plan.h"
static fg_plan p;
static void check(uint32_t w, uint32_t h, int flow) {
    fg_plan_make(&p, w, h, flow);
    assert(p.nimg <= FG_MAXIMG && p.npass <= FG_MAXPASS && p.nimg == 160 && p.nown == 29 && p.nshared == 34 && p.npass == 100 && p.nset == 144);
    for (int i = 0; i < p.nimg; i++) assert(p.img[i].w && p.img[i].h && p.img[i].w <= w && p.img[i].h <= h);
    int stages[2] = {0};
    for (int i = 0; i < p.npass; i++) {
        assert(p.pass[i].gx && p.pass[i].gy); if (i) assert(p.pass[i].stage == p.pass[i - 1].stage || p.pass[i].stage == p.pass[i - 1].stage + 1);
        if (!i || p.pass[i].stage != p.pass[i - 1].stage) stages[i >= p.nshared]++;
    }
    assert(stages[0] == 10 && stages[1] == 36 && p.pass[p.nshared].stage != p.pass[p.nshared - 1].stage);
    // run it: when each image was last written (frame * 1000 + stage + 1), over game frames of two generated ones each
    static int at[FG_MAXIMG]; memset(at, 0, sizeof at); at[FG_NONE] = 1;
    for (int f = 0; f < 9; f++) {
        at[FG_FRAME0 + f % 2] = f * 1000 + 1;
        for (int run = 0; run < (f >= FG_HISTORY - 1 ? 3 : 1); run++) for (int i = run ? p.nshared : 0; i < (run ? p.npass : f < FG_HISTORY - 1 ? p.nown : p.nshared); i++) {
            const fg_pass *a = &p.pass[i]; int t = f % a->turns; const fg_shader *s = &FG_SHADER[a->shader];
            for (int k = 0; k < s->in; k++) assert(at[a->in[t][k]]);   // written before (by the first generated frame, the third game frame is in)
            for (int k = 0; k < s->out; k++) {
                int o = a->out[t][k], kind = p.img[o].kind; assert(kind != FGI_FRAME && kind != FGI_NONE);
                for (int j = run ? p.nshared : 0; j < (run ? p.npass : p.nshared); j++) if (p.pass[j].stage == a->stage) {   // no pass of its stage reads or writes it
                    const fg_pass *b = &p.pass[j]; int u = f % b->turns;
                    for (int q = 0; q < FG_SHADER[b->shader].in; q++) assert(b->in[u][q] != o);
                    for (int q = 0; q < FG_SHADER[b->shader].out; q++) assert((j == i && q == k) || b->out[u][q] != o);
                }
                at[o] = f * 1000 + a->stage + 1;
            }
        }
        if (f >= 2) {   // the generated picture is made of the frame before and this one, in that order
            const fg_pass *g = &p.pass[p.npass - 1]; int t = f % g->turns;
            assert(g->shader == FGS_GENERATE && g->in[t][0] == FG_FRAME0 + (f + 1) % 2 && g->in[t][1] == FG_FRAME0 + f % 2 && g->out[t][0] == FG_RESULT);
        }
    }
}
static void when(void) {
    const uint64_t ms = 1000000, t = 5000 * ms;
    assert(!fg_follows(0, t, 1 / 30.0) && !fg_follows(t, t - ms, 1 / 30.0));                             // the first frame; a clock that went back
    assert(fg_follows(t, t + 33 * ms, 1 / 30.0) && fg_follows(t, t + 90 * ms, 1 / 30.0));                // a few vsyncs late is still the same motion
    assert(!fg_follows(t, t + 120 * ms, 1 / 30.0) && !fg_follows(t, t + 3000 * ms, 1 / 60.0));           // a load, the pause menu
    assert(fg_follows(t, t + 150 * ms, 0.1) && !fg_follows(t, t + 250 * ms, 0.1));                       // a 10 fps game's own frames are 100 ms apart
    const uint32_t wait[] = {1, 2, 4, 8, 10, 10}; for (int i = 0; i < 6; i++) assert(fg_wait_s(i + 1) == wait[i]);
    assert(fg_wait_s(1000) == 10);
}
int main(void) {
    when(); check(1920, 1080, 75); check(1280, 720, 100); check(1280, 720, 25); check(1024, 576, 50); check(64, 36, 25); check(3840, 2160, 100);
    for (int i = 0; i < FG_SHADERS; i++) printf("%d %d %d %d\n", FG_SHADER[i].ubo, FG_SHADER[i].samplers, FG_SHADER[i].in, FG_SHADER[i].out);
    return 0;
}
'''


class FramegenPlan(unittest.TestCase):
    def test_passes_and_shader_table(self):
        cc = shutil.which('cc') or shutil.which('clang')
        if not cc: self.skipTest('a C compiler is needed for the frame generation plan check')
        with tempfile.TemporaryDirectory() as d:
            src, exe = Path(d) / 'plan.c', Path(d) / 'plan.exe'; src.write_text(HARNESS, encoding='utf-8')
            subprocess.run([cc, '-std=gnu11', '-Wall', '-Werror', '-I', str(ROOT / 'nxnative/dm/android'), str(src), '-o', str(exe)], check=True)
            rows = subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout.split('\n')[:-1]
        self.assertEqual([tuple(map(int, r.split())) for r in rows], list(framegen.SHADERS.values()))


if __name__ == '__main__':
    unittest.main()
