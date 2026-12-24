"""Unity's frame time in whole vsyncs (hle_fpslock.c ustep_next) against a model of Unity's clock: uneven frames of a steady rate each get the same number of physics steps, and the
game's time follows the real one."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

SRC = Path(__file__).resolve().parents[1] / 'nxnative/dm/host/hle_fpslock.c'

HARNESS = r"""
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
@CODE@
#define CHECK(c) do { if (!(c)) { printf("line %d (rate %g, max %g): %s\n", __LINE__, hz, (double)max, #c); return 1; } } while (0)
// frames of 1/hz s, each presented up to 4 ms early or late, at `per` vsyncs of the display a frame
static int run(double hz, int per, float max) {
    ustep_t u = {0}; double time = 0, fixed = 0, real = 1, t0 = 0, r0 = 0; float dt = 0, step = 0.0167f; int other = 0; uint32_t seed = 7;
    for (int f = 0; f < 60000; f++) {
        real += per / hz; seed = seed * 1664525u + 1013904223u; double at = real + ((seed >> 8) % 8001 - 4000.0) * 1e-6;
        ustep_next(&u, (uint64_t)(at * 1e9), time, fixed, step, max, &dt, &step);
        time += (double)dt; int n = 0; while (fixed + (double)step <= time) { fixed += (double)step; n++; }
        if (f == 600) { t0 = time; r0 = real; }
        if (f > 600 && n != per) other++;
        CHECK(f < 600 || (dt > 0.0163f * per && dt < 0.0170f * per));
    }
    CHECK(!other); CHECK(fabs((time - t0) - (real - r0)) < 0.03);
    return 0;
}
int main(void) {
    if (run(60, 2, 1.0f / 30) || run(60, 1, 1.0f / 30) || run(59.94, 2, 0.1f) || run(60.1, 2, 0.1f) || run(59.94, 1, 0.1f) || run(60, 3, 0.1f)) return 1;
    double hz = 60; float max = 0.1f, dt, step; ustep_t u = {0};
    ustep_next(&u, 1000000000, 0, 0, 0.0167f, max, &dt, &step); ustep_next(&u, 3000000000, 0, 0, step, max, &dt, &step);
    CHECK(fabsf(dt - 0.1f) < 0.002f);                         // a two-second load: maximumDeltaTime, and what is over it is dropped
    ustep_next(&u, 3016666667, 0, 0, step, max, &dt, &step); CHECK(dt < 0.0170f);
    puts("ok"); return 0;
}
"""


@unittest.skipUnless(shutil.which('cc'), 'a host C compiler is required')
class UnityStep(unittest.TestCase):
    def test_uneven_frames_get_the_same_number_of_steps(self):
        src = SRC.read_text(encoding='utf-8').replace('\r\n', '\n')
        code = src[src.index('typedef struct { uint64_t last; double behind; } ustep_t;'):src.index('enum { UT_CAPTURE')]
        with tempfile.TemporaryDirectory(prefix='nx2a-unity-step-') as tmp:
            c = Path(tmp) / 'harness.c'; c.write_text(HARNESS.replace('@CODE@', code), encoding='utf-8')
            exe = c.with_suffix('.exe' if os.name == 'nt' else '')
            r = subprocess.run(['cc', '-std=gnu11', '-O1', '-Wall', str(c), '-lm', '-o', str(exe)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


if __name__ == '__main__':
    unittest.main()
