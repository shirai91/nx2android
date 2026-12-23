"""Unreal 4.26 IoStore (TOC version below 4) keeps its material shaders inline in the export bundle chunks."""
from pathlib import Path
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1])); sys.path.insert(0, str(Path(__file__).resolve().parent))
from porter.upstream import uepak
from test_iostore_detection import container


class IoInlineTocs(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix='nx2a_io_inline_'); self.addCleanup(self.temp.cleanup)
        self.dir = Path(self.temp.name)

    def test_old_toc_with_ucas_is_inline(self):
        container(self.dir / 'Game', version=2)
        self.assertEqual(uepak.io_inline_tocs(str(self.dir)), [str(self.dir / 'Game.utoc')])

    def test_new_toc_keeps_the_decode_step(self):
        container(self.dir / 'Game', version=4)
        self.assertEqual(uepak.io_inline_tocs(str(self.dir)), [])

    def test_one_new_toc_among_old_ones_rejects_all(self):
        container(self.dir / 'A', version=2); container(self.dir / 'B', version=4)
        self.assertEqual(uepak.io_inline_tocs(str(self.dir)), [])

    def test_missing_ucas_and_empty_folder(self):
        self.assertEqual(uepak.io_inline_tocs(str(self.dir)), [])
        container(self.dir / 'Game', version=2); (self.dir / 'Game.ucas').unlink()
        self.assertEqual(uepak.io_inline_tocs(str(self.dir)), [])

    def test_encrypted_toc_is_rejected(self):
        container(self.dir / 'Game', version=2)
        p = self.dir / 'Game.utoc'; b = bytearray(p.read_bytes()); b[80] |= 2; p.write_bytes(b)
        self.assertEqual(uepak.io_inline_tocs(str(self.dir)), [])

    def test_chunks_of_any_version_by_type(self):
        container(self.dir / 'Game', version=2, library=False)
        t = uepak.Toc(str(self.dir / 'Game.utoc'))
        self.assertEqual(t.of_type_any(1), [0])
        self.assertEqual(t.of_type_any(uepak.IO_EXPORT_BUNDLE), [])


if __name__ == '__main__': unittest.main()
