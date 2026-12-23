"""The ARM32 to AArch64 translator (nxnative/dm/tools/arm32_xlate.c): t_arm32_xlate.c runs translated code on this computer's cpu and checks registers, flags and memory."""
import platform
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

DM = Path(__file__).resolve().parents[1] / 'nxnative/dm'


@unittest.skipUnless(shutil.which('cc'), 'needs a C compiler')
class Xlate(unittest.TestCase):
    def test_compiles_everywhere(self):
        """Plain C: the porter builds it with the player's compiler, or the bundle brings it built."""
        with tempfile.TemporaryDirectory() as t:
            subprocess.run(['cc', '-O1', '-w', f'-I{DM / "host"}', DM / 'tools/arm32_xlate.c', '-o', Path(t) / 'x'], check=True)

    def test_bad_input_refused(self):
        """A header that points outside the file, an image that does not fit the window and a cut Thumb record end the translation; nothing is written past a buffer."""
        with tempfile.TemporaryDirectory() as t:
            x, nso, raw = Path(t) / 'x', Path(t) / 'a.nso', Path(t) / 'raw'
            subprocess.run(['cc', '-O1', '-w', f'-I{DM / "host"}', DM / 'tools/arm32_xlate.c', '-o', x], check=True)

            def run(at=None, value=0):
                d = bytearray(0x110); d[:4] = b'NSO0'
                for i, (mem, size) in enumerate([(0, 16), (0x1000, 0), (0x2000, 0)]): struct.pack_into('<3I', d, 0x10 + i * 0x10, 0x100, mem, size)
                d[0x100:] = struct.pack('<4I', *[0xe12fff1e] * 4)   # bx lr
                if at is not None: struct.pack_into('<I', d, at, value)
                nso.write_bytes(d); return subprocess.run([x, nso, Path(t) / 'out'], capture_output=True).returncode
            self.assertEqual(run(), 0)
            self.assertEqual(run(0x3c, 374 << 20), 0)   # a bss bigger than the module region: the loader puts such a module into the heap region
            self.assertIn(f'# IMAGE_SIZE\t{(0x2000 + (374 << 20) + 0x3fff) & ~0x3fff:x}\n', (Path(t) / 'out.fixups.tsv').read_text())
            for what, at, value in [('text offset', 0x10, 0xfffffff8), ('text size', 0x18, 0x1000), ('no text', 0x18, 0), ('data address', 0x34, 0xfffffff0),
                                    ('data size', 0x38, 0x80000000), ('bss', 0x3c, 0xfffffff0)]:
                with self.subTest(what): self.assertEqual(run(at, value), 1)

            raw.write_bytes(struct.pack('<8I', *[0xe12fff1e] * 8))
            rec = struct.pack('<4I', 0x1a, 0, 0, 0xe320f000)   # a record with the byte that ends a text-mode stream on Windows
            def thumb(data): return subprocess.run([x, '--raw', raw, Path(t) / 'tr', Path(t) / 'idx', '--thumb'], input=data, capture_output=True).returncode
            self.assertEqual(thumb(rec), 0)
            self.assertNotEqual(thumb(rec + rec[:7]), 0)
            self.assertNotEqual(thumb(struct.pack('<4I', 16, 7, 0, 0)), 0)   # a condition without its call

    @unittest.skipUnless(sys.platform == 'darwin' and platform.machine() == 'arm64', 'runs AArch64 code on an Apple computer')
    def test_translated_code(self):
        with tempfile.TemporaryDirectory() as t:
            x, e = Path(t) / 'x', Path(t) / 't'
            subprocess.run(['cc', '-O2', '-w', f'-I{DM / "host"}', DM / 'tools/arm32_xlate.c', '-o', x], check=True)
            subprocess.run(['cc', '-O1', '-w', f'-I{DM / "host"}', DM / 'host/tests/t_arm32_xlate.c', DM / 'host/arm32_entry.S', '-o', e], check=True)
            r = subprocess.run([e, x], capture_output=True, text=True, cwd=t)
            self.assertEqual(r.returncode, 0, (r.stdout + r.stderr)[-2000:])
            self.assertIn('ALL ARM32 TRANSLATOR HARDWARE TESTS PASSED', r.stdout)


if __name__ == '__main__':
    unittest.main()
