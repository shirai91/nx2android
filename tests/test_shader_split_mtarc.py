"""MT Framework ARC version 7 archives with both entry sizes (0x90 bytes: The Great Ace Attorney Chronicles; 0x50 bytes: Mega Man 11); synthetic archives, no game assets."""
import importlib.util
import os
from pathlib import Path
import struct
import sys
import unittest
from unittest.mock import patch
import zlib

TOOLS = Path(__file__).resolve().parents[1] / 'nxnative/dm/gfx/tools'


def arc(entry_size, files):
    """'ARC\\0', version 7, the entry count, the entries, then the data (the first entry compressed, the others stored)"""
    table = 8 + entry_size * len(files)
    head, body = bytearray(b'ARC\0' + struct.pack('<HH', 7, len(files))), bytearray()
    for i, (path, data) in enumerate(files):
        stored = zlib.compress(data) if i == 0 else data
        name = path.replace('/', '\\').encode().ljust(entry_size - 0x10, b'\0')
        head += name + struct.pack('<4I', 0x241f5deb, len(stored), len(data) | 0x40000000, table + len(body))
        body += stored
    return bytes(head + body)


class MtArcMembers(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        sys.path.insert(0, str(TOOLS))
        spec = importlib.util.spec_from_file_location('split_mtarc_test', TOOLS / 'shader_split.py')
        cls.split = importlib.util.module_from_spec(spec)
        with patch.dict(os.environ, {'DM_GAME': '0100B0C0086B0000'}): spec.loader.exec_module(cls.split)

    def test_both_entry_sizes(self):
        files = [('sc/NX_64/root', b'SPK\0' + bytes(range(200)) * 3), ('st/st207/tex', b'stored bytes')]
        for es in (0x90, 0x50):
            with self.subTest(entry_size=hex(es)):
                self.assertEqual(list(self.split.mtarc_members(arc(es, files), 'test.arc')), files)

    def test_one_entry(self):
        files = [('a', b'x' * 64)]
        for es in (0x90, 0x50):
            with self.subTest(entry_size=hex(es)):
                self.assertEqual(list(self.split.mtarc_members(arc(es, files), 'one.arc')), files)


if __name__ == '__main__':
    unittest.main()
