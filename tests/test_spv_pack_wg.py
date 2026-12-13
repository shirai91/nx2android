import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DM = ROOT / "nxnative/dm"


def spv_op(op, *args):
    return [(len(args) + 1) << 16 | op, *args]


def spv_header(bound):
    return [0x07230203, 0x00010500, 0, bound, 0]


def make_cs(wg_x, subgroup=False, barrier=False):
    caps = spv_op(17, 1)  # Capability Shader
    if subgroup:
        caps += spv_op(17, 61)  # Capability GroupNonUniform
    w = []
    w += spv_op(14, 0, 1)  # MemoryModel Logical GLSL450
    w += spv_op(15, 5, 1, 0x6E69616D, 0, 2)  # EntryPoint GLCompute %1 "main" %2
    w += spv_op(16, 1, 17, wg_x, 1, 1)  # ExecutionMode %1 LocalSize wg_x 1 1
    w += spv_op(71, 2, 11, 28)  # Decorate %2 BuiltIn GlobalInvocationId
    w += spv_op(19, 3)  # TypeVoid
    w += spv_op(33, 4, 3)  # TypeFunction %4 -> %3
    w += spv_op(21, 5, 32, 0)  # TypeInt 32 0
    w += spv_op(23, 6, 5, 3)  # TypeVector %5 3
    w += spv_op(32, 7, 1, 6)  # TypePointer Input %6
    w += spv_op(59, 7, 2, 1)  # Variable %2 Input
    if subgroup:
        w += spv_op(43, 5, 8, 3)  # Constant %5 = 3 (Subgroup scope)
        w += spv_op(43, 5, 9, 0)  # Constant %5 = 0
    w += spv_op(54, 3, 1, 0, 4)  # Function %1
    w += spv_op(248, 10)  # Label %10
    w += spv_op(61, 6, 11, 2)  # Load %11 = %2
    if barrier:
        w += spv_op(43, 5, 12, 2)  # Constant 2
        w += spv_op(224, 12, 12, 12)  # ControlBarrier
    if subgroup:
        w += spv_op(334, 5, 13, 8, 9)  # GroupNonUniformBroadcast %13
    w += spv_op(253)  # Return
    w += spv_op(56)  # FunctionEnd
    return spv_header(14) + caps + w


HARNESS_C = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "spv_pack96.h"

int main(int argc, char **argv) {
    if (argc < 4) return 2;
    const char *mode = argv[1];
    uint32_t sz = (uint32_t)strtoul(argv[2], NULL, 10);
    FILE *fi = fopen(argv[3], "rb");
    if (!fi) return 3;
    fseek(fi, 0, SEEK_END);
    long nb = ftell(fi);
    fseek(fi, 0, SEEK_SET);
    size_t nw = (size_t)nb / 4;
    uint32_t *w = (uint32_t *)malloc(nw * 4 + 4);
    if (!w || fread(w, 4, nw, fi) != nw) { fclose(fi); free(w); return 4; }
    fclose(fi);
    if (!strcmp(mode, "wanted")) {
        int r = spv_pack_wg_wanted(w, nw, sz);
        free(w);
        printf("%d\n", r);
        return 0;
    }
    if (argc < 5) { free(w); return 2; }
    size_t cap = nw + 512;
    uint32_t *out = (uint32_t *)malloc(cap * 4);
    size_t n = spv_pack_wg(w, nw, out, cap, sz);
    FILE *fo = fopen(argv[4], "wb");
    if (!fo || (n && fwrite(out, 4, n, fo) != n)) { if (fo) fclose(fo); free(w); free(out); return 5; }
    fclose(fo);
    free(w);
    free(out);
    return 0;
}
"""


class TestSpvPackWg(unittest.TestCase):
    def _compile_cli(self, tmp):
        cc = shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")
        if not cc:
            self.skipTest("a C compiler is needed")
        src = Path(tmp) / "pack_cli.c"
        exe = Path(tmp) / ("pack_cli.exe" if sys.platform == "win32" else "pack_cli")
        src.write_text(HARNESS_C, encoding="utf-8")
        subprocess.run(
            [cc, "-std=gnu11", "-O2", "-Wall", "-Werror", f"-I{DM / 'android'}", str(src), "-o", str(exe)],
            check=True,
        )
        return exe

    def test_pack_96_and_32_validate(self):
        sval = shutil.which("spirv-val")
        with tempfile.TemporaryDirectory() as tmp:
            exe = self._compile_cli(tmp)
            for src_sz, dst_sz in ((96, 192), (32, 64)):
                mod = make_cs(src_sz)
                inp = Path(tmp) / f"in_{src_sz}.spv"
                outp = Path(tmp) / f"out_{src_sz}.spv"
                inp.write_bytes(struct.pack(f"<{len(mod)}I", *mod))
                subprocess.run([str(exe), "pack", str(src_sz), str(inp), str(outp)], check=True)
                raw = outp.read_bytes()
                out = list(struct.unpack(f"<{len(raw) // 4}I", raw))
                self.assertGreater(len(out), len(mod))
                localsizes = []
                i = 5
                while i < len(out):
                    n, op = out[i] >> 16, out[i] & 0xFFFF
                    if op == 16 and out[i + 2] == 17:
                        localsizes.append((out[i + 3], out[i + 4], out[i + 5]))
                    i += n
                self.assertEqual(localsizes, [(dst_sz, 1, 1)])
                if sval:
                    subprocess.run([sval, "--target-env", "vulkan1.3", str(outp)], check=True)

    def test_rejects_subgroup_and_barrier(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = self._compile_cli(tmp)
            for idx, mod in enumerate((make_cs(32, subgroup=True), make_cs(96, barrier=True))):
                inp = Path(tmp) / f"rej_{idx}.spv"
                inp.write_bytes(struct.pack(f"<{len(mod)}I", *mod))
                for sz in (32, 96):
                    r = subprocess.run([str(exe), "wanted", str(sz), str(inp)], check=True, capture_output=True, text=True)
                    self.assertEqual(r.stdout.strip(), "0")


if __name__ == "__main__":
    unittest.main()
