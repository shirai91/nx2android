"""game.tsv romfs_programs: another program's RomFS files are linked into this program's (porter/pipeline.py link_missing)."""
import tempfile
import unittest
from pathlib import Path

from porter import pipeline


class LinkMissing(unittest.TestCase):
    def tree(self, root, files):
        for name, body in files.items():
            p = root / name; p.parent.mkdir(parents=True, exist_ok=True); p.write_bytes(body)
        return root

    def test_adds_what_is_missing_and_keeps_the_rest(self):
        with tempfile.TemporaryDirectory() as t:
            a = self.tree(Path(t) / 'a', {'Data/B4/x': b'x', 'DLC/same': b's'}); b = self.tree(Path(t) / 'b', {'Data/B2/y': b'y', 'DLC/same': b's'})
            self.assertEqual(pipeline.link_missing(a, b), 1)
            self.assertEqual((b / 'Data/B4/x').read_bytes(), b'x'); self.assertEqual((b / 'Data/B2/y').read_bytes(), b'y')
            self.assertEqual(pipeline.link_missing(a, b), 0)   # again: nothing left to add

    def test_a_conflict_stops_the_port(self):
        with tempfile.TemporaryDirectory() as t:
            a = self.tree(Path(t) / 'a', {'f': b'1'}); b = self.tree(Path(t) / 'b', {'f': b'2'})
            with self.assertRaises(pipeline.BuildError): pipeline.link_missing(a, b)
            self.assertEqual((b / 'f').read_bytes(), b'2')

    def test_a_profile_without_the_key_extracts_nothing(self):   # nearly every profile: game.tsv has no such row
        port = pipeline.Port.__new__(pipeline.Port); port.g = pipeline.game.load('0100521017B2A000'); port.dirs = {'v0': Path('nowhere')}
        self.assertEqual(port.g.get('romfs_programs', ''), '')
        port.program_romfs(None, None, 'v0', None)


if __name__ == '__main__': unittest.main()
