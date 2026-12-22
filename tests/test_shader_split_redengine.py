"""shader_split: REDengine 3's shader caches (The Witcher 3: Wild Hunt — Complete Edition). shadernx.cache (rdhs_shaders) is a run of records {u64 hash, u8 1, u32 raw length,
u32 stored length, one zstd frame}, each a whole GLSLC output, ended by an index and the footer {u64 index offset, 'RDHS', u32 3}; staticshadernx.cache (fzlc_shaders) is a
'FZLC' header and a table of chunks whose joined zstd frames hold the GLSLC outputs, which run across chunk boundaries. Synthetic bytes only."""
import contextlib
import io
import struct
import tempfile
import unittest
from pathlib import Path

import importlib.util
import os
import sys

TOOLS = Path(__file__).resolve().parents[1] / 'nxnative/dm/gfx/tools'
sys.path.insert(0, str(TOOLS))
os.environ.setdefault('DM_GAME', '0100000000010000')
_spec = importlib.util.spec_from_file_location('split_redengine_under_test', TOOLS / 'shader_split.py')
ss = importlib.util.module_from_spec(_spec); _spec.loader.exec_module(ss)


def stage(sph_type):
    """(control section, code area) of one synthetic stage; sph_type bits 10..13 are the stage."""
    code = bytearray(ss.GFX_MAGIC + bytes(0x2c)); code += struct.pack('<I', sph_type) + bytes(0x4c); code += bytes.fromhex('0f00000000000000') * 8
    ctl = bytearray(0x880); ctl[:4] = ss.CTL_MAGIC; struct.pack_into('<I', ctl, 0x20, 0x880); struct.pack_into('<I', ctl, 0x704, len(code))
    return bytes(ctl), bytes(code)


VS, PS = stage(0x0461), stage(0x1462)


def glslc(stages):
    """A GLSLC output of several stages (the layout glslc_program reads)."""
    d = bytearray(0x90 * (len(stages) + 1)); d[:4] = bytes.fromhex('91688619'); struct.pack_into('<I', d, 0x4c, len(stages))
    for i, (ctl, code) in enumerate(stages):
        at = len(d); d += ctl + code
        h = 0x90 + 0x90 * i; struct.pack_into('<III', d, h, len(ctl) + len(code), at, 0); struct.pack_into('<4I', d, h + 0x30, 0, len(ctl), len(code), len(ctl))
    struct.pack_into('<I', d, 0x44, len(d))
    return bytes(d)

ZSTD = ss.zstd_mod()


def program(salt):
    """A GLSLC output of a vertex and a pixel stage whose code differs by salt, so each program has keys of its own"""
    stages = []
    for ctl, code in (VS, PS):
        code = bytearray(code); code[-8:] = bytes.fromhex('0f00000000000000'); code[-16:-8] = struct.pack('<Q', 0x0f00 + salt); stages.append((ctl, bytes(code)))
    return glslc(stages)


def rdhs(blobs, index=b'materials/a.w2mg\0', raw_delta=0):
    d = bytearray()
    for i, b in enumerate(blobs):
        z = ZSTD.compress(b); d += struct.pack('<QBII', 0x1000 + i, 1, len(b) + raw_delta, len(z)) + z
    at = len(d)
    return bytes(d) + index + struct.pack('<Q4sI', at, ss.RDHS, 3)


def fzlc(data, chunk, compress=True):
    parts = [data[i:i + chunk] for i in range(0, len(data), chunk)]
    stored = [ZSTD.compress(p) if compress else p for p in parts]
    at = 12 + 12 * len(parts); head = bytearray(ss.FZLC + struct.pack('<II', len(parts), at)); pos = at
    for p, s in zip(parts, stored): pos += len(s); head += struct.pack('<3I', len(s), len(p), pos)
    return bytes(head) + b''.join(stored)


class RedEngineCaches(unittest.TestCase):
    def scan(self, data, name):
        with tempfile.TemporaryDirectory() as t, contextlib.redirect_stdout(io.StringIO()) as log:
            path = Path(t) / 'cache'; path.write_bytes(data)
            result = ss.scan_file((str(path), name))
        return result, log.getvalue()

    def test_material_cache_records(self):
        (rel, keys, pairs, extra), log = self.scan(rdhs([program(1), program(2)]), 'content/content0/shadernx.cache')
        self.assertEqual(log, ''); self.assertEqual(extra, {})
        self.assertEqual(len(keys), 4); self.assertEqual(sorted(v[1] for v in keys.values()), ['ps', 'ps', 'vs', 'vs'])
        self.assertEqual(len(pairs), 2)

    def test_static_cache_joins_chunks(self):   # each program is cut across chunks: read chunk by chunk, no output would be whole
        data = program(1) + program(2)
        (rel, keys, pairs, extra), log = self.scan(fzlc(data, len(data) // 5), 'content/content0/staticshadernx.cache')
        self.assertEqual(log, ''); self.assertEqual(len(keys), 4); self.assertEqual(len(pairs), 2)

    def test_static_cache_stub(self):   # the DLCs' copies: one chunk kept uncompressed, no shaders
        (rel, keys, pairs, extra), log = self.scan(fzlc(bytes(28), 28, compress=False), 'dlc/dlc1/content/staticshadernx.cache')
        self.assertEqual((keys, log), ({}, ''))

    def stops(self, data, name, text):   # this splitter has no per-file recovery: a damaged cache ends the split with a [RED] line
        with self.assertRaises(SystemExit) as e: self.scan(bytes(data), name)
        self.assertIn(text, str(e.exception.code))

    def test_damaged_record_is_named(self):
        self.stops(rdhs([program(1)], raw_delta=4), 'content/patch0/shadernx.cache', 'content/patch0/shadernx.cache: record 0 at 0x0 decompresses to')

    def test_damaged_first_record_flag_is_named(self):
        data = bytearray(rdhs([program(1)])); data[8] = 2
        self.stops(data, 'content/patch0/shadernx.cache', 'record 0 at 0x0: flag 2')

    def test_zstd_errors_name_the_record_or_chunk(self):
        static = fzlc(program(1), len(program(1)))
        static_at = struct.unpack_from('<I', static, 8)[0]
        for name, cache, at, where in (('shadernx.cache', rdhs([program(1)]), 17, 'record 0 at 0x0'),
                                       ('staticshadernx.cache', static, static_at, f'chunk 0 at {static_at:#x}')):
            with self.subTest(name=name):
                data = bytearray(cache); data[at + 4] |= 0x08   # the Zstandard frame descriptor's reserved bit
                self.stops(data, name, f'{name}: {where}: invalid zstd frame')

    def test_missing_static_chunk_is_named(self):
        first = program(1)
        data = bytearray(fzlc(first + program(2), len(first), compress=False))
        struct.pack_into('<I', data, 24, 0)   # second chunk's stored length, with its declared raw length intact
        self.stops(data, 'content/content0/staticshadernx.cache', f'chunk 1 at {36 + len(first):#x}: {len(first)} decoded bytes but no stored data')

    def test_flag_without_footer_is_not_a_cache(self):   # byte 8 is 1 but there is no RDHS footer: read as a plain file, where the program is still found
        data = bytes(8) + b'\x01' + bytes(7) + program(1)
        (rel, keys, pairs, extra), log = self.scan(data, 'other.bin')
        self.assertEqual(log, ''); self.assertEqual(len(keys), 2)

    def test_lookalikes_are_read_as_plain_files(self):   # not the engine's filenames: a file that only starts with FZLC or ends in RDHS must not end the split (other games' files go through this reader too)
        bad_static = bytearray(ss.FZLC + struct.pack('<II', 1000, 12)) + program(1)   # table of 1000 chunks that does not fit
        (rel, keys, pairs, extra), log = self.scan(bytes(bad_static), 'other/data.bin')
        self.assertEqual(log, ''); self.assertEqual(len(keys), 2)
        bad_footer = bytes(8) + b'\x01' + bytes(7) + program(1) + struct.pack('<Q4sI', 5, ss.RDHS, 2)   # flag 1, 'RDHS' at the end, version 2
        (rel, keys, pairs, extra), log = self.scan(bad_footer, 'other/data.bin')
        self.assertEqual(log, ''); self.assertEqual(len(keys), 2)

    def test_engine_filenames_are_stopped_on_when_damaged(self):   # the same bytes under the engine's own name are a damaged cache
        self.stops(ss.FZLC + struct.pack('<II', 1000, 12), 'content/content0/staticshadernx.cache', 'staticshadernx.cache')
        self.stops(bytes(8) + b'\x01' + bytes(7) + struct.pack('<Q4sI', 5, ss.RDHS, 2), 'content/content0/shadernx.cache', 'shadernx.cache')


if __name__ == '__main__':
    unittest.main()
