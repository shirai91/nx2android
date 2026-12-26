"""The BL engine's Shader.dat (Tactics Ogre: Reborn): a ZIP of one ARC behind a bit rotation and two XOR tables that main holds; synthetic data, no game assets."""
import importlib.util
import io
import os
from pathlib import Path
import random
import struct
import sys
import unittest
from unittest.mock import patch
import zipfile

TOOLS = Path(__file__).resolve().parents[1] / 'nxnative/dm/gfx/tools'
LABEL = '/Data/Shaders/Shader.dat'


def scrambled(masks, corrupt=False):
    """the file as the game ships it, its member an ARC with a payload; corrupt: one byte of the member changed after its CRC was taken"""
    out = io.BytesIO()
    with zipfile.ZipFile(out, 'w', zipfile.ZIP_STORED if corrupt else zipfile.ZIP_DEFLATED) as z:
        z.writestr('shaders.pac', b'ARC\0\0\1' + bytes(26) + b'payload ' * 40); z.comment = bytes((3 - out.tell()) % 4)
    d = bytearray(out.getvalue()); seed = d[15] & 0x7f
    if corrupt: d[30 + len('shaders.pac') + 7] ^= 1
    for o in range(0, len(d) - 3, 4):
        m = masks[(8 + o // 4) % 15] ^ (masks[15 + (seed + (o - 16) // 4) % 17] if o >= 16 else 0)
        struct.pack_into('<I', d, o, struct.unpack_from('<I', d, o)[0] ^ m)
    return bytes((b >> 3) | ((d[i - 1] & 7) << 5) for i, b in enumerate(d))


class BLShaderArchive(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        sys.path.insert(0, str(TOOLS))
        spec = importlib.util.spec_from_file_location('split_bl_test', TOOLS / 'shader_split.py')
        cls.split = importlib.util.module_from_spec(spec)
        with patch.dict(os.environ, {'DM_GAME': '0100B0C0086B0000'}): spec.loader.exec_module(cls.split)
        rng = random.Random(28); cls.masks = [rng.getrandbits(32) for _ in range(32)]
        cls.main = bytes(92) + struct.pack('<32I', *cls.masks) + bytes(8)

    def read(self, data, image):
        with patch.object(self.split, 'glslc_shaders', side_effect=lambda raw, label: [(label, raw)]): return self.split.bl_shader_archive(data, image, LABEL)

    def test_the_member_wherever_main_keeps_the_tables(self):
        want = [(LABEL + '#shaders.pac', b'ARC\0\0\1' + bytes(26) + b'payload ' * 40)]
        for image in (self.main, bytes(44) + self.main): self.assertEqual(self.read(scrambled(self.masks), image), want)

    def test_nothing_without_the_tables(self): self.assertEqual(self.read(scrambled(self.masks), bytes(len(self.main))), [])

    def test_a_bad_member_is_reported(self):
        with self.assertRaisesRegex(SystemExit, 'Bad CRC'): self.read(scrambled(self.masks, corrupt=True), self.main)


if __name__ == '__main__': unittest.main()
