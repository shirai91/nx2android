"""Atlus GFD shader containers ('GFS0' .GSC files); synthetic payloads, no game assets."""
import importlib.util
import os
from pathlib import Path
import struct
import sys
import tempfile
import unittest
from unittest.mock import patch

TOOLS = Path(__file__).resolve().parents[1] / 'nxnative/dm/gfx/tools'


class GscContainers(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        sys.path.insert(0, str(TOOLS))
        spec = importlib.util.spec_from_file_location('split_gsc_test', TOOLS / 'shader_split.py')
        cls.s = importlib.util.module_from_spec(spec)
        with patch.dict(os.environ, {'DM_GAME': '0100000000010000'}): spec.loader.exec_module(cls.s)

    def record(self, fill):
        ctl = bytearray(0x880); ctl[:4] = self.s.CTL_MAGIC
        code = self.s.CS_MAGIC + bytes([fill]) * 0xfc
        struct.pack_into('<I', ctl, 0x20, len(ctl)); struct.pack_into('<I', ctl, 0x704, len(code))
        rec = bytearray(b'HNSHV002' + bytes(0xb4) + bytes(ctl) + code); struct.pack_into('>I', rec, 8, len(rec))   # big-endian record length at +8
        return bytes(rec), bytes(ctl), code

    def test_every_record_is_read(self):
        (r1, c1, k1), (r2, c2, k2) = self.record(1), self.record(2)
        out = self.s.gsc_shaders(b'GFS0' + bytes(0x20) + r1 + bytes(0x10) + r2, 'BASE/X.GSC')
        self.assertEqual([(st, ctl, code) for _, st, ctl, code in out], [('cs', c1, k1), ('cs', c2, k2)])
        self.assertTrue(all(w.startswith('BASE/X.GSC#GSC@') for w, *_ in out))

    def test_record_without_control_section_is_refused(self):
        with self.assertRaises(SystemExit): self.s.gsc_shaders(b'GFS0' + b'HNSHV002' + bytes(0x500), 'X.GSC')

    def test_scan_blob_dispatches_gsc_files(self):
        r, ctl, code = self.record(3); out = []
        self.s.scan_blob(b'GFS0' + bytes(0x20) + r, 'X.GSC', out)
        self.assertEqual([(st, c, k) for _, st, c, k in out], [('cs', ctl, code)])


if __name__ == '__main__': unittest.main()
