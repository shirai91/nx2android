"""Whole-file gzip streams in the shader split (BlazBlue Centralfiction's *.bnshgz); synthetic payloads, no game assets."""
import gzip
import importlib.util
import os
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch

TOOLS = Path(__file__).resolve().parents[1] / 'nxnative/dm/gfx/tools'


@unittest.skipUnless(importlib.util.find_spec('lz4'), 'no lz4')
class GzipFiles(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        sys.path.insert(0, str(TOOLS))
        spec = importlib.util.spec_from_file_location('split_gzip_test', TOOLS / 'shader_split.py')
        cls.s = importlib.util.module_from_spec(spec)
        with patch.dict(os.environ, {'DM_GAME': '0100000000010000'}): spec.loader.exec_module(cls.s)
        ctl = bytearray(0x880); ctl[:4] = cls.s.CTL_MAGIC
        code = cls.s.CS_MAGIC + bytes(0xfc)
        struct.pack_into('<I', ctl, 0x20, len(ctl))
        struct.pack_into('<I', ctl, 0x704, len(code))
        h = bytearray(0x50); h[:4] = bytes.fromhex('91688619')
        struct.pack_into('<I', h, 0x44, len(h) + len(ctl) + len(code))
        cls.ctl, cls.code = bytes(ctl), code
        cls.body = bytes(0x40) + h + ctl + code

    def test_members_join(self):
        a, b = bytes(range(256)) * 50, b'second member'
        self.assertEqual(self.s.gunzip(gzip.compress(a) + gzip.compress(b)), a + b)

    def test_other_or_broken_streams_are_refused(self):
        z = gzip.compress(self.body)
        for d in (b'', self.body, z[:-9], z[:20], b'\x1f\x8b\x08\0' + bytes(60)):
            with self.subTest(data=d[:8]): self.assertIsNone(self.s.gunzip(d))

    def scan(self, data, name='mainps.bnshgz'):
        with tempfile.TemporaryDirectory() as td:
            p = Path(td) / name; p.write_bytes(data)
            return self.s.scan_file((str(p), 'gzip/shader/' + name))

    def test_scan_finds_the_same_shader_raw_and_gzipped(self):
        raw = self.scan(self.body, 'mainps.bnsh')[1]
        self.assertEqual(list(raw), [self.s.skey(self.ctl, self.code)])
        for name in ('mainps.bnshgz', 'any.pacgz', 'no_extension'):
            with self.subTest(name=name):
                rel, shaders, pairs, trees = self.scan(gzip.compress(self.body), name)
                self.assertEqual(rel, 'gzip/shader/' + name)
                self.assertEqual(list(shaders), list(raw))
                [(where, stage, ctl, code)] = shaders.values()
                self.assertEqual((stage, ctl, code), ('cs', self.ctl, self.code))

    def test_broken_gzip_reads_raw_without_error(self):
        self.assertEqual(self.scan(gzip.compress(self.body)[:-9])[1], {})


if __name__ == '__main__': unittest.main()
