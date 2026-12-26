"""An NRO in a .nrolz file, as NERD's Hagi packs it (dm/tools/nro_collect.py nrolz): the size as a big-endian u32, then one LZ4 block."""
from pathlib import Path
import importlib.util
import struct
import sys
import unittest

TOOLS = Path(__file__).resolve().parents[1] / 'nxnative/dm/tools'
sys.path.insert(0, str(TOOLS))
import nro_collect  # noqa: E402


@unittest.skipUnless(importlib.util.find_spec('lz4'), 'needs lz4')
class Nrolz(unittest.TestCase):
    def setUp(self):
        import lz4.block
        self.nro = b'\0' * 0x10 + b'NRO0' + bytes(range(256)) * 40
        self.block = lz4.block.compress(self.nro, store_size=False)

    def test_unpacks(self):
        self.assertEqual(nro_collect.nrolz(struct.pack('>I', len(self.nro)) + self.block), self.nro)

    def test_refuses_what_is_none(self):
        for raw in (b'', b'\0\0', struct.pack('<I', len(self.nro)) + self.block, struct.pack('>I', len(self.nro) + 1) + self.block,
                    struct.pack('>I', 0xFFFFFFFF) + self.block, struct.pack('>I', len(self.nro)) + self.block[:-9]):
            self.assertEqual(nro_collect.nrolz(raw), b'')


if __name__ == '__main__':
    unittest.main()
