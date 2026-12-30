# nxnative/dm/gfx/tools/uepak.py: shaders kept inline in cooked Unreal Engine 4.26 / 4.27 data (export bundles of an IoStore container and the pak's global shader cache), read as LZ4
# blocks and written as a version 2 shader code archive. Synthetic data, no game files. python -m unittest discover tests
import struct, sys, tempfile, unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))
import lz4.block  # noqa: E402
from porter.upstream import uepak  # noqa: E402


def record(tag, name, fill):
    """An LSLG record of the layout uepak.lslg reads: the header with the shader's name, the code area, the control section"""
    code = bytes((i * fill) % 251 for i in range(0x200)); control = b'\x34\x12\x76\x98' + bytes(0x700) + struct.pack('<I', len(code)) + bytes(0x880 - 0x708)
    return b'LSLG' + tag + b'\0\0\0\0\x01\0' + name + b'\0' + struct.pack('<I', len(code)) + code + struct.pack('<I', len(control)) + control + bytes(24)


def entry(rec, fr):
    """One FShaderMapResourceCode entry: i32 length, the LZ4 block, i32 raw size, u8 frequency"""
    blk = lz4.block.compress(rec, store_size=False)
    return struct.pack('<i', len(blk)) + blk + struct.pack('<iB', len(rec), fr)


def container(stem, chunks, blocks=None):
    """An Unreal 4.26 IoStore container (TOC version 2) with these export bundle chunks, stored"""
    data = b''.join(chunks); size = 0x100000; head = bytearray(144); head[:16] = uepak.TOC_MAGIC; head[16] = 2
    struct.pack_into('<9I', head, 20, 144, len(chunks), 1, 12, 0, 0, size, 0, 1); toc = bytes(head); at = 0
    for i, _ in enumerate(chunks): toc += struct.pack('<QHBB', i + 1, 0, 0, uepak.IO_EXPORT_BUNDLE)
    for c in chunks: toc += at.to_bytes(5, 'big') + len(c).to_bytes(5, 'big'); at += len(c)
    toc += (0).to_bytes(5, 'little') + len(data).to_bytes(3, 'little') * 2 + b'\0'
    Path(f'{stem}.utoc').write_bytes(toc if blocks is None else toc[:-blocks]); Path(f'{stem}.ucas').write_bytes(data)


class Pak:
    def __init__(self, files): self.files = files
    def read(self, name): return self.files[name]


class Inline(unittest.TestCase):
    A, B, CACHE = record(b'SV', b'', 7), record(b'SP', b'in_texcoord0', 37), 'Engine/GlobalShaderCache-SF_GLSL_SWITCH.bin'

    def test_blocks_are_found_between_other_bytes(self):
        d = b'\x07\x00' * 5 + entry(self.A, 0) + b'\xff' * 9 + entry(self.B, 3) + b'LSLGnot a block' + b'\0' * 7
        self.assertEqual(uepak.lz4_inline(d), [(0, self.A), (3, self.B)])

    def test_long_literal_run(self):   # no repeats in the name: more than 525 literals, so the run's length takes four bytes after the token
        import random
        rec = record(b'SV', random.Random(1).randbytes(700).replace(b'\x34', b'\x35').replace(b'LSLG', b'lslg'), 7)
        self.assertEqual(lz4.block.compress(rec, store_size=False).find(b'LSLG'), 5); self.assertEqual(uepak.lz4_inline(entry(rec, 5)), [(5, rec)])

    def test_garbage_is_not_a_shader(self):
        self.assertEqual(uepak.lz4_inline(b'\0' * 50 + b'LSLG' + b'\1' * 40), [])
        cut = entry(self.A, 0); self.assertEqual(uepak.lz4_inline(cut[:-1]), []); self.assertEqual(uepak.lz4_inline(cut[:-5] + b'\1\0\0\0\0'), [])

    def test_archive_roundtrip(self):
        b = uepak.inline_archive([(0, self.A), (3, self.B), (0, self.A)]); a = uepak.archive(b)   # a duplicate drops out
        self.assertEqual([(s[2], s[3]) for s in a['shaders']], [(len(self.A), 0), (len(self.B), 3)])
        self.assertEqual([b[a['code'] + off:a['code'] + off + size] for off, size, _, _ in a['shaders']], [self.A, self.B])

    def test_a_pak_and_the_container_beside_it(self):
        with tempfile.TemporaryDirectory() as t:
            pak = str(Path(t) / 'Game.pak'); container(Path(t) / 'Game', [b'x' * 11 + entry(self.B, 3), b'no shader']); p = Pak({self.CACHE: entry(self.A, 0)})
            self.assertEqual([s[3] for s in uepak.archive(uepak.inline_shaders(p, pak))['shaders']], [0, 3])
            self.assertIsNone(uepak.inline_shaders(Pak({'a.uexp': b''}), pak))
            container(Path(t) / 'Game', [b'no shader'])
            with self.assertRaisesRegex(ValueError, 'no shader found'): uepak.inline_shaders(Pak({self.CACHE: b'none'}), pak)
            container(Path(t) / 'Game', [entry(self.B, 3)], blocks=4)   # the block table cut short
            with self.assertRaisesRegex(ValueError, 'truncated'): uepak.inline_shaders(p, pak)


if __name__ == '__main__': unittest.main()
