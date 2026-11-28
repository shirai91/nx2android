"""shader_split.arh_entries: Monolith Soft's 'arh2' index (Xenoblade Chronicles X: Definitive Edition's sts.arh) is read with its aligned member offsets, zero-size members and header checks; the headerless stage-5 rule is the profile's call"""
import importlib.util, os, struct, sys, tempfile, unittest
from pathlib import Path
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
TOOLS = ROOT / 'nxnative/dm/gfx/tools'


def load_split():
    os.environ.setdefault('DM_GAME', '0100000000010000')   # the module reads a profile at import; any one in dm/games does
    sys.path.insert(0, str(TOOLS))
    spec = importlib.util.spec_from_file_location('shader_split_arh2_under_test', TOOLS / 'shader_split.py')
    m = importlib.util.module_from_spec(spec); spec.loader.exec_module(m)
    return m


class Arh2Index(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.s = load_split()

    def entries(self, data):
        with tempfile.TemporaryDirectory() as d:
            p = Path(d) / 'sts.arh'; p.write_bytes(data)
            return self.s.arh_entries(str(p))

    @staticmethod
    def index(align, entries):
        out = b'arh2' + struct.pack('<3I', len(entries), align, 0)   # count, alignment, a reserved word; entries from +0x10
        for key, size in entries:
            out += struct.pack('<Q2I', key, size, size)   # disk and expanded sizes equal: stored members
        return out

    def test_offsets_accumulate_aligned_sizes(self):
        r = self.entries(self.index(0x40, [(0x1122334455667788, 0x30), (0xaabbccddeeff0011, 0x20)]))
        self.assertEqual(r, [('/#1122334455667788', 0, 0x30, 0x30, 0), ('/#aabbccddeeff0011', 0x40, 0x20, 0x20, 0)])

    def test_zero_size_members_are_skipped(self):
        r = self.entries(self.index(0x10, [(1, 0x10), (2, 0), (3, 0x10)]))
        self.assertEqual(r, [('/#0000000000000001', 0, 0x10, 0x10, 0), ('/#0000000000000003', 0x10, 0x10, 0x10, 0)])

    def test_short_header_is_not_an_index(self):
        self.assertIsNone(self.entries(b'arh2' + b'\0' * 8))

    def test_alignment_must_be_a_power_of_two(self):
        for align in (0, 3, 0xc0000000):
            self.assertIsNone(self.entries(self.index(align, [(1, 0x10)])), align)

    def test_count_must_fit_the_index(self):
        data = b'arh2' + struct.pack('<3I', 4, 0x10, 0) + struct.pack('<Q2I', 1, 0x10, 0x10)
        self.assertIsNone(self.entries(data))

    def test_other_magics_are_not_an_index(self):
        self.assertIsNone(self.entries(b'arh3' + b'\0' * 64))


class Stage5Compute(unittest.TestCase):
    """the headerless stage-5 rule is a profile setting: on for Xenoblade Chronicles X, from shader_loose_monolith for Xenoblade Chronicles: Definitive Edition, off elsewhere"""

    def load(self, game):
        with patch.dict(os.environ, {'DM_GAME': game}):
            spec = importlib.util.spec_from_file_location(f'split_stage5_{game}', TOOLS / 'shader_split.py')
            m = importlib.util.module_from_spec(spec); spec.loader.exec_module(m)
        return m

    def test_profile_that_sets_it(self):
        self.assertTrue(self.load('0100453019AA8000').STAGE5_CS)

    def test_loose_monolith_profiles_keep_it(self):
        self.assertTrue(self.load('0100FF500E34A000').STAGE5_CS)

    def test_other_profiles_keep_the_old_rule(self):
        self.assertFalse(self.load('0100000000010000').STAGE5_CS)


if __name__ == '__main__':
    unittest.main()