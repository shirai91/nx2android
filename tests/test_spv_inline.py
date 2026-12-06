"""Tests for the shader helper-inlining patcher (nxnative/dm/android/tools/spv_inline.py).

The transform itself needs SPIRV-Tools and is exercised on the device bundles by the port; these tests pin the
D2R-adapted detection and the no-op/idempotent bundle path, which must never rewrite a bundle it cannot improve.
"""
import importlib.util, struct, sys, tempfile, unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TOOLS = ROOT / 'nxnative' / 'dm' / 'android' / 'tools'
sys.path.insert(0, str(TOOLS))
import spv_inline as S   # noqa: E402
import dmsv              # noqa: E402


def instr(op, operands):
    return [op | ((len(operands) + 1) << 16)] + list(operands)


def module(body):
    return struct.pack('<%dI' % (5 + len(body)), *([0x07230203, 0x10000, 0, 99, 0] + body))


class HelperSubgroupTest(unittest.TestCase):
    def test_subgroup_in_entry_is_not_a_helper(self):
        w = module(instr(15, [5, 10, 0]) + instr(54, [1, 10, 0, 2]) + instr(334, [0]) + instr(56, []))
        self.assertFalse(S.helper_has_subgroup(S.words_of(w)))

    def test_subgroup_in_called_function_is_a_helper(self):
        body = (instr(15, [5, 10, 0]) +                       # entry point id 10
                instr(54, [1, 20, 0, 2]) + instr(334, [0]) + instr(56, []) +   # helper 20 with a subgroup op
                instr(54, [1, 10, 0, 2]) + instr(56, []))     # the entry point itself
        self.assertTrue(S.helper_has_subgroup(S.words_of(module(body))))

    def test_no_subgroup_op(self):
        body = instr(15, [5, 10, 0]) + instr(54, [1, 10, 0, 2]) + instr(56, [])
        self.assertFalse(S.helper_has_subgroup(S.words_of(module(body))))

    def test_truncated_word_is_not_a_crash(self):
        self.assertFalse(S.helper_has_subgroup([0, 0, 0, 0, 0, 334]))


class NoOpBundleTest(unittest.TestCase):
    def test_bundle_without_compute_is_not_rewritten(self):
        if dmsv.zstd_mod() is None:
            self.skipTest('zstd not available')
        with tempfile.TemporaryDirectory() as d:
            src = Path(d) / 'shaders.dmsv'
            dmsv.write(src, [(1, 0, b'\x01' * 64, b''), (2, 1, b'\x02' * 64, b'')], level=3, jobs=1)
            before = src.read_bytes()
            out = Path(d) / 'out.dmsv'
            opt, val = Path(d) / 'spirv-opt', Path(d) / 'spirv-val'
            opt.touch(); val.touch()   # never invoked: nothing in the bundle needs inlining
            n, considered, version = S.inline_bundle(src, out, spirv_opt=str(opt), spirv_val=str(val), log=lambda *_: None)
            self.assertEqual((n, considered, version), (0, 0, 2))
            self.assertEqual(src.read_bytes(), before)
            self.assertFalse(out.exists(), 'a bundle with nothing to inline must not be rewritten')


if __name__ == '__main__':
    unittest.main()
