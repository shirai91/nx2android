"""A domain shader's tessellation mode: OpenGL enums in its control section → the translator job's 'tess' field."""
from pathlib import Path
import struct
import sys
import unittest

REPO = Path(__file__).resolve().parent.parent
# shader_vk.py reads its arguments at import: take the tess code (from its marker comment to job_for) and run that alone
_src = (REPO / 'nxnative/dm/android/tools/shader_vk.py').read_text(encoding='utf-8')
_code = _src[_src.index('GL_PATCH = '):_src.index('def job_for(')]
shader_vk = type('shader_vk', (), {})()
_env = {'struct': struct}
exec(_code, _env)
shader_vk.tess_for = _env['tess_for']


def ctl(prim, spacing, order):
    c = bytearray(0x880); struct.pack_into('<3I', c, 0x738, prim, spacing, order); struct.pack_into('<I', c, 0x740, 0); c[:4] = bytes.fromhex('34127698')
    struct.pack_into('<3I', c, 0x738, prim, 0, 0); struct.pack_into('<I', c, 0x73c, spacing); struct.pack_into('<I', c, 0x744, order)
    return bytes(c)


class Tess(unittest.TestCase):
    def test_witcher3_domain_shaders(self):   # the 9 of the game: GL_QUADS, GL_FRACTIONAL_EVEN, GL_CW
        self.assertEqual(shader_vk.tess_for('k', ctl(7, 0x8e7c, 0x900)), {'patch': 2, 'spacing': 1, 'cw': True})

    def test_other_modes(self):
        self.assertEqual(shader_vk.tess_for('k', ctl(4, 0x8e7b, 0x901)), {'patch': 1, 'spacing': 2, 'cw': False})
        self.assertEqual(shader_vk.tess_for('k', ctl(0x8e7a, 0x202, 0x901)), {'patch': 0, 'spacing': 0, 'cw': False})

    def test_unknown_words_stop_the_build(self):
        for bad in (ctl(0, 0x8e7c, 0x900), ctl(7, 3, 0x900), ctl(7, 0x8e7c, 0)):
            with self.assertRaises(SystemExit): shader_vk.tess_for('k', bad)
        with self.assertRaises(SystemExit): shader_vk.tess_for('k', bytes(0x700))


    def test_only_a_profile_that_asks_for_it(self):   # job_for adds 'tess' for domain shaders only with android_tessellation on
        self.assertIn("if stage == 'ds' and GAME.get('android_tessellation', 'off') == 'on': j['tess'] = tess_for(", _src)


if __name__ == '__main__':
    unittest.main()
