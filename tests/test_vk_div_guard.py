"""Normalized reciprocal branch guard (nxnative/dm/android/spv_div_guard.h), built with the host C compiler.

Checks both direct if (count > 0) and negated if-else (!cond -> else) forms, leaves unrelated
branches or clobbered divisors untouched, and runs spirv-val when available.
"""
import os
import shutil
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path

HEADER = Path(__file__).resolve().parents[1] / "nxnative/dm/android/spv_div_guard.h"
HARNESS = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "%s"
int main(int argc, char **argv) {
    (void)argc;
    FILE *f = fopen(argv[1], "rb");
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint32_t *w = malloc((size_t)n);
    if (fread(w, 1, (size_t)n, f) != (size_t)n) return 2;
    fclose(f);
    uint32_t no = 0, *o = spv_div_guard(w, (uint32_t)(n / 4), &no);
    if (o) {
        f = fopen(argv[2], "wb"); fwrite(o, 4, no, f); fclose(f);
        puts("rewritten");
        free(o);
    } else {
        puts("unchanged");
    }
    free(w);
    return 0;
}
""" % str(HEADER).replace("\\", "\\\\")

CAP, MEMMODEL, ENTRY, EXECMODE = 17, 14, 15, 16
VOID, BOOL, INT, FLOAT, POINTER, FUNCTYPE = 19, 20, 21, 22, 32, 33
CONST = 43
FUNCTION, LABEL, FUNCEND, RETURN = 54, 248, 56, 253
VARIABLE, LOAD, STORE = 59, 61, 62
FMUL, FDIV = 133, 136
LOGICAL_OR, LOGICAL_AND, LOGICAL_NOT = 166, 167, 168
SGT = 173
FORD_LT, FORD_GT = 184, 186
SELMERGE, BRANCH, BRANCHCOND = 247, 249, 250


def ins(op, *args):
    return [(len(args) + 1) << 16 | op, *args]


def f32_bits(val):
    return struct.unpack("<I", struct.pack("<f", val))[0]


def s_words(text):
    b = text.encode() + b"\0"
    b += b"\0" * (-len(b) % 4)
    return list(struct.unpack(f"<{len(b) // 4}I", b))


def parse(words):
    out, i = [], 5
    while i < len(words):
        n = words[i] >> 16
        out.append(list(words[i:i + n]))
        i += n
    return out


class Ids:
    def __init__(self):
        self.next = 1

    def __getattr__(self, name):
        if name.startswith("__"):
            raise AttributeError(name)
        setattr(self, name, self.next)
        self.next += 1
        return self.next - 1


def build_fragment_module(i, extra_decls, body_insts, bound):
    w = [0x07230203, 0x00010300, 0, bound, 0]
    w += ins(CAP, 1)
    w += ins(MEMMODEL, 0, 1)
    w += ins(ENTRY, 4, i.main, *s_words("main"))
    w += ins(EXECMODE, i.main, 7)
    w += ins(VOID, i.t_void)
    w += ins(BOOL, i.t_bool)
    w += ins(INT, i.t_int, 32, 1)
    w += ins(FLOAT, i.t_f32, 32)
    w += ins(POINTER, i.t_pf32, 7, i.t_f32)
    w += ins(POINTER, i.t_pint, 7, i.t_int)
    w += ins(POINTER, i.t_pbool, 7, i.t_bool)
    w += ins(FUNCTYPE, i.t_fn, i.t_void)
    w += ins(CONST, i.t_int, i.int0, 0)
    w += ins(CONST, i.t_int, i.int1, 1)
    w += ins(CONST, i.t_f32, i.f0, 0)
    w += ins(CONST, i.t_f32, i.f1, f32_bits(1.0))
    for d in extra_decls:
        w += d
    w += ins(FUNCTION, i.t_void, i.main, 0, i.t_fn)
    w += ins(LABEL, i.entry)
    for x in body_insts:
        w += x
    w += ins(RETURN)
    w += ins(FUNCEND)
    w[3] = i.next
    return struct.pack(f"<{len(w)}I", *w)


class DivGuardTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        src = Path(cls.tmp.name) / "harness.c"
        exe = Path(cls.tmp.name) / "harness"
        src.write_text(HARNESS)
        cc = os.environ.get("CC", "cc")
        subprocess.run([cc, "-O2", "-Wall", "-Wextra", "-Werror", str(src), "-o", str(exe)], check=True)
        cls.exe = str(exe)
        cls.val = os.environ.get("SPIRV_VAL") or shutil.which("spirv-val")

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def run_pass(self, raw_spv):
        in_p = Path(self.tmp.name) / "in.spv"
        out_p = Path(self.tmp.name) / "out.spv"
        in_p.write_bytes(raw_spv)
        if self.val:
            subprocess.run([self.val, "--target-env", "vulkan1.3", str(in_p)], check=True)
        res = subprocess.run([self.exe, str(in_p), str(out_p)], capture_output=True, text=True, check=True).stdout.strip()
        if res == "unchanged":
            return "unchanged", None
        out_bytes = out_p.read_bytes()
        if self.val:
            subprocess.run([self.val, "--target-env", "vulkan1.3", str(out_p)], check=True)
        words = list(struct.unpack(f"<{len(out_bytes) // 4}I", out_bytes))
        return res, parse(words)

    def test_negated_if_else_store_load_pattern(self):
        i = Ids()
        body = [
            ins(VARIABLE, i.t_pint, i.v_cnt, 7),
            ins(VARIABLE, i.t_pf32, i.v_w, 7),
            ins(VARIABLE, i.t_pf32, i.v_sum, 7),
            ins(VARIABLE, i.t_pf32, i.v_out, 7),
            ins(VARIABLE, i.t_pbool, i.v_cond, 7),
            ins(VARIABLE, i.t_pf32, i.v_inv, 7),
            ins(STORE, i.v_cnt, i.int1),
            ins(STORE, i.v_w, i.f0),
            ins(STORE, i.v_sum, i.f0),
            ins(STORE, i.v_out, i.f0),
            ins(LOAD, i.t_int, i.c_ld, i.v_cnt),
            ins(SGT, i.t_bool, i.cmp_res, i.c_ld, i.int0),
            ins(STORE, i.v_cond, i.cmp_res),
            ins(LOAD, i.t_bool, i.cond_ld, i.v_cond),
            ins(LOGICAL_NOT, i.t_bool, i.cond_not, i.cond_ld),
            ins(SELMERGE, i.l_merge, 0),
            ins(BRANCHCOND, i.cond_not, i.l_else, i.l_then),
            ins(LABEL, i.l_else),
            ins(STORE, i.v_out, i.f0),
            ins(BRANCH, i.l_merge),
            ins(LABEL, i.l_then),
            ins(LOAD, i.t_f32, i.w_ld, i.v_w),
            ins(FDIV, i.t_f32, i.inv, i.f1, i.w_ld),
            ins(STORE, i.v_inv, i.inv),
            ins(LOAD, i.t_f32, i.inv_ld, i.v_inv),
            ins(LOAD, i.t_f32, i.s_ld, i.v_sum),
            ins(FMUL, i.t_f32, i.avg, i.inv_ld, i.s_ld),
            ins(STORE, i.v_out, i.avg),
            ins(BRANCH, i.l_merge),
            ins(LABEL, i.l_merge),
        ]
        res, insts = self.run_pass(build_fragment_module(i, [], body, 1))
        self.assertEqual(res, "rewritten")
        ops = [x[0] & 0xffff for x in insts]
        self.assertIn(FORD_GT, ops)
        self.assertIn(FORD_LT, ops)
        self.assertIn(LOGICAL_OR, ops)
        self.assertIn(LOGICAL_AND, ops)

    def test_direct_if_pattern(self):
        i = Ids()
        body = [
            ins(VARIABLE, i.t_pint, i.v_cnt, 7),
            ins(VARIABLE, i.t_pf32, i.v_w, 7),
            ins(VARIABLE, i.t_pf32, i.v_sum, 7),
            ins(VARIABLE, i.t_pf32, i.v_out, 7),
            ins(STORE, i.v_cnt, i.int1),
            ins(STORE, i.v_w, i.f0),
            ins(STORE, i.v_sum, i.f0),
            ins(LOAD, i.t_int, i.c_ld, i.v_cnt),
            ins(SGT, i.t_bool, i.cmp_res, i.c_ld, i.int0),
            ins(SELMERGE, i.l_merge, 0),
            ins(BRANCHCOND, i.cmp_res, i.l_then, i.l_merge),
            ins(LABEL, i.l_then),
            ins(LOAD, i.t_f32, i.w_ld, i.v_w),
            ins(FDIV, i.t_f32, i.inv, i.f1, i.w_ld),
            ins(LOAD, i.t_f32, i.s_ld, i.v_sum),
            ins(FMUL, i.t_f32, i.avg, i.inv, i.s_ld),
            ins(STORE, i.v_out, i.avg),
            ins(BRANCH, i.l_merge),
            ins(LABEL, i.l_merge),
        ]
        res, insts = self.run_pass(build_fragment_module(i, [], body, 1))
        self.assertEqual(res, "rewritten")
        bc = [x for x in insts if (x[0] & 0xffff) == BRANCHCOND][0]
        and_id = [x[2] for x in insts if (x[0] & 0xffff) == LOGICAL_AND][0]
        self.assertEqual(bc[1], and_id)

    def test_clobbered_divisor_left_unchanged(self):
        i = Ids()
        body = [
            ins(VARIABLE, i.t_pint, i.v_cnt, 7),
            ins(VARIABLE, i.t_pf32, i.v_w, 7),
            ins(VARIABLE, i.t_pf32, i.v_sum, 7),
            ins(VARIABLE, i.t_pf32, i.v_out, 7),
            ins(STORE, i.v_cnt, i.int1),
            ins(STORE, i.v_w, i.f0),
            ins(STORE, i.v_sum, i.f0),
            ins(LOAD, i.t_int, i.c_ld, i.v_cnt),
            ins(SGT, i.t_bool, i.cmp_res, i.c_ld, i.int0),
            ins(SELMERGE, i.l_merge, 0),
            ins(BRANCHCOND, i.cmp_res, i.l_then, i.l_merge),
            ins(LABEL, i.l_then),
            ins(STORE, i.v_w, i.f1),
            ins(LOAD, i.t_f32, i.w_ld, i.v_w),
            ins(FDIV, i.t_f32, i.inv, i.f1, i.w_ld),
            ins(LOAD, i.t_f32, i.s_ld, i.v_sum),
            ins(FMUL, i.t_f32, i.avg, i.inv, i.s_ld),
            ins(STORE, i.v_out, i.avg),
            ins(BRANCH, i.l_merge),
            ins(LABEL, i.l_merge),
        ]
        res, _ = self.run_pass(build_fragment_module(i, [], body, 1))
        self.assertEqual(res, "unchanged")


if __name__ == "__main__":
    unittest.main()
