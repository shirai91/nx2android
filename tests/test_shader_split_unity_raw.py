"""GLSLC outputs a Unity asset carries as raw bytes, outside Shader objects (shader_split.py unity_shaders): Shadowverse: Champion's Battle keeps its effect library's 1,654 outputs, a vertex
and a pixel shader each, in one TextAsset."""
import importlib.util
import os
from pathlib import Path
import struct
import sys
import unittest
from unittest.mock import patch

TOOLS = Path(__file__).resolve().parents[1] / 'nxnative/dm/gfx/tools'
MAGIC = struct.pack('<I', 0x19866891)


@unittest.skipUnless(importlib.util.find_spec('lz4'), 'no lz4')
class UnityRaw(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        sys.path.insert(0, str(TOOLS))
        import unityfs
        cls.unityfs = unityfs
        spec = importlib.util.spec_from_file_location('split_unity_raw', TOOLS / 'shader_split.py')
        cls.s = importlib.util.module_from_spec(spec)
        with patch.dict(os.environ, {'DM_GAME': '0100000000010000'}): spec.loader.exec_module(cls.s)

    def stage(self, kind, fill):
        """(control, code) of a graphics stage: the SPH's word 0 holds the stage in bits 10-13 (1 vertex, 5 pixel)"""
        code = self.s.GFX_MAGIC + bytes(0x2c) + struct.pack('<I', kind << 10) + bytes([fill]) * 0xcc
        ctl = bytearray(0x880); ctl[:4] = self.s.CTL_MAGIC
        struct.pack_into('<I', ctl, 0x20, len(ctl)); struct.pack_into('<I', ctl, 0x704, len(code))
        return bytes(ctl), code

    def output(self, stages):
        head = bytearray(0x90 * (len(stages) + 1)); body = b''
        for i, (ctl, code) in enumerate(stages):
            struct.pack_into('<3I', head, 0x90 * (i + 1), len(ctl) + len(code), len(head) + len(body), 0)
            struct.pack_into('<4I', head, 0x90 * (i + 1) + 0x30, 0, len(ctl), len(code), len(ctl)); body += ctl + code
        head[:4] = MAGIC; struct.pack_into('<I', head, 0x44, len(head) + len(body)); struct.pack_into('<I', head, 0x4c, len(stages))
        return bytes(head) + body

    def split(self, asset):
        out = []
        with patch.object(self.s, 'COMMON', {}), patch.object(self.unityfs, 'is_serialized', return_value=True), patch.object(self.unityfs, 'serialized_objects', return_value=[]):
            self.s.unity_shaders(asset, '/Data/resources.assets', out, {})
        return out

    def test_outputs_in_a_text_asset_are_read_and_their_stages_paired(self):
        vs, ps, ps2 = self.stage(1, 1), self.stage(5, 2), self.stage(5, 3)
        found = self.split(b'text before' + self.output([ps, vs]) + b'between' + self.output([ps2, vs]))
        self.assertEqual([(st, ctl, code) for _, st, ctl, code in found], [('ps', *ps), ('vs', *vs), ('ps', *ps2), ('vs', *vs)])
        k = self.s.skey
        self.assertEqual(self.s.var_pairs(found), {(k(*vs), k(*ps)), (k(*vs), k(*ps2))})

    def test_the_magic_alone_or_a_cut_output_gives_no_shader(self):
        whole = self.output([self.stage(5, 2), self.stage(1, 1)])
        for asset in (b'no shader here', b'x' * 64 + MAGIC, b'x' * 64 + MAGIC + b'y' * 4096, whole[:-1], whole[:0x100]):
            with self.subTest(size=len(asset)): self.assertEqual(self.split(asset), [])


if __name__ == '__main__': unittest.main()
