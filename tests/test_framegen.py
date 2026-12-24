"""Frame generation's shaders out of the player's Lossless.dll (porter/framegen.py): a made-up library with a resource table, and libraries that are not the right one."""
from pathlib import Path
import struct
import tempfile
import unittest

from porter import framegen
from porter.pipeline import Options, Port
from porter.upstream import BuildError


def spirv(counts, model=5, name=b'main'):
    """A SPIR-V module with an entry point and one decorated binding for each resource"""
    entry = name + bytes(4 - len(name) % 4); words = struct.unpack(f'<{len(entry) // 4}I', entry); body = [(3 + len(words)) << 16 | 15, model, 1, *words]
    for group, n in enumerate(counts):
        for k in range(n): body += [4 << 16 | 71, 10 + 16 * group + k, 33, 16 * group + k]
    return struct.pack(f'<{5 + len(body)}I', 0x07230203, 0x10300, 0, 100, 0, *body)


def library(resources, kind=10):
    """A PE32+ file that is only headers and a resource section holding {id: bytes} of one type"""
    n = len(resources); types, langs = 24, 24 + 16 + 8 * n; leaves = langs + 24 * n; data = leaves + 16 * n; table, blobs = bytearray(), b''
    table += struct.pack('<IIHHHH', 0, 0, 0, 0, 0, 1) + struct.pack('<II', kind, types | 1 << 31)
    table += struct.pack('<IIHHHH', 0, 0, 0, 0, 0, n) + b''.join(struct.pack('<II', rid, (langs + 24 * i) | 1 << 31) for i, rid in enumerate(sorted(resources)))
    for i in range(n): table += struct.pack('<IIHHHH', 0, 0, 0, 0, 0, 1) + struct.pack('<II', 1033, leaves + 16 * i)
    for rid in sorted(resources): table += struct.pack('<IIII', 0x1000 + data + len(blobs), len(resources[rid]), 0, 0); blobs += resources[rid]
    section = bytes(table) + blobs; opt = bytearray(240); struct.pack_into('<H', opt, 0, 0x20b); struct.pack_into('<II', opt, 112 + 16, 0x1000, len(section))
    head = b'MZ' + bytes(58) + struct.pack('<I', 64) + b'PE\0\0' + struct.pack('<HHIIIHH', 0x8664, 1, 0, 0, 0, len(opt), 0) + bytes(opt)
    head += b'.rsrc\0\0\0' + struct.pack('<IIII', len(section), 0x1000, len(section), 512) + bytes(16)
    return head.ljust(512, b'\0') + section


def shaders():
    return {rid + add: spirv(want) for rid, want in framegen.SHADERS.items() for add in (framegen.HALF, framegen.FULL)}


class FramegenShaders(unittest.TestCase):
    def test_bundle_holds_each_shader_in_both_precisions(self):
        res = shaders(); res[255 + framegen.HALF] += struct.pack('<I', 1 << 16)   # (told apart from the full precision one by its length)
        out = framegen.bundle(library(res)); magic, version, count = struct.unpack_from('<4sII', out)
        self.assertEqual((magic, version, count), (b'NXFG', 1, 25)); end = 12 + 20 * count
        for i, (rid, want) in enumerate(framegen.SHADERS.items()):
            row = 12 + 20 * i; self.assertEqual(tuple(out[row:row + 4]), want)
            for k, add in enumerate((framegen.HALF, framegen.FULL)):
                at, size = struct.unpack_from('<II', out, row + 4 + 8 * k)
                self.assertEqual(at, end); self.assertEqual(at % 4, 0); self.assertEqual(out[at:at + size], res[rid + add]); end = at + size
        self.assertEqual(end, len(out))

    def test_another_library_is_refused(self):
        missing = shaders(); del missing[290 + framegen.FULL]
        other = shaders(); other[290 + framegen.HALF] = spirv((0, 1, 2, 1))
        graphics = shaders(); graphics[290 + framegen.HALF] = spirv(framegen.SHADERS[290], model=4)
        good = library(shaders())
        for name, data, words in (('empty', b'', 'not a Windows library'), ('text', b'MZ' + bytes(200), 'not a Windows library'), ('no resources', library({}, kind=3), 'no shader 304'),
                                  ('one missing', library(missing), 'no shader 388'), ('other bindings', library(other), 'shader 339 is another one'),
                                  ('not compute', library(graphics), 'shader 339 is another one'), ('cut short', good[:len(good) // 2], 'runs past the end'), ('cut in the table', good[:600], 'cannot be read')):
            with self.subTest(name), self.assertRaisesRegex(framegen.FramegenError, words): framegen.bundle(data)

    def test_option_packs_the_bundle_and_nothing_without_it(self):
        with tempfile.TemporaryDirectory() as d:
            d = Path(d); dll = d / 'Lossless.dll'; dll.write_bytes(library(shaders()))
            port = Port.__new__(Port); port.o = Options(folder=d); port.aw = d
            self.assertEqual(port.framegen(), [])
            port.o.lossless_dll = dll; flag, asset = port.framegen(); name, file = asset.split('=', 1)
            self.assertEqual((flag, name), ('--asset', 'framegen/shaders.bin')); self.assertEqual(Path(file).read_bytes(), framegen.bundle(dll.read_bytes()))
            dll.write_bytes(b'MZ')
            with self.assertRaisesRegex(BuildError, 'Lossless.dll'): port.framegen()


if __name__ == '__main__':
    unittest.main()
