"""game.tsv romfs_programs: another program's RomFS files are moved into this program's (porter/pipeline.py move_missing)."""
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
            self.assertEqual(pipeline.move_missing(a, b), 1)
            self.assertEqual((b / 'Data/B4/x').read_bytes(), b'x'); self.assertEqual((b / 'Data/B2/y').read_bytes(), b'y')
            self.assertFalse((a / 'Data/B4/x').exists())   # moved: no hard link, which exFAT lacks
            c = self.tree(Path(t) / 'c', {'Data/B4/x': b'x'}); self.assertEqual(pipeline.move_missing(c, b), 0)   # nothing left to add

    def test_a_conflict_stops_the_port(self):
        with tempfile.TemporaryDirectory() as t:
            a = self.tree(Path(t) / 'a', {'f': b'1'}); b = self.tree(Path(t) / 'b', {'f': b'2'})
            with self.assertRaises(pipeline.BuildError): pipeline.move_missing(a, b)
            self.assertEqual((b / 'f').read_bytes(), b'2')

    def test_a_profile_without_the_key_extracts_nothing(self):   # nearly every profile: game.tsv has no such row
        port = pipeline.Port.__new__(pipeline.Port); port.g = pipeline.game.load('0100521017B2A000'); port.dirs = {'v0': Path('nowhere')}
        self.assertEqual(port.g.get('romfs_programs', ''), '')
        port.program_romfs(None, None, 'v0', None)

    def port(self, ids):
        port = pipeline.Port.__new__(pipeline.Port); port.g = {'romfs_programs': ids}; return port

    def test_an_unfinished_step_is_not_done(self):   # extract() then decompresses the dumps again
        with tempfile.TemporaryDirectory() as t:
            d = Path(t); port = self.port('2 3'); self.assertFalse(port.program_romfs_done(d))
            (d / 'romfs_programs').write_text('2\n'); self.assertFalse(port.program_romfs_done(d))   # the key was changed
            (d / 'romfs_programs').write_text('2 3\n'); self.assertTrue(port.program_romfs_done(d)); self.assertTrue(self.port('').program_romfs_done(d / 'none'))

    def test_a_merged_dump_is_refused(self):
        with tempfile.TemporaryDirectory() as t:
            port = self.port('2'); port.dirs = {'v0': Path(t)}; one = Path(t) / 'game.xci'
            with self.assertRaisesRegex(pipeline.BuildError, 'merged dump'): port.program_romfs(None, Path(t), 'v0', (one, one))


if __name__ == '__main__': unittest.main()
