"""Handle type 2 (Witcher 3): the texture is the first word of the handle in the driver's table c2; the sampler ID is a raw word of the game's uniform buffer
(shader_vk.py classify → samp_ubo_raw → SAMP_UBO_RAW; the host reads it in gfx_vk_exec_descriptors.inc samp_for RS_UBO_RAW)."""
from pathlib import Path
import re
import struct
import unittest

REPO = Path(__file__).resolve().parent.parent
_src = (REPO / 'nxnative/dm/android/tools/shader_vk.py').read_text(encoding='utf-8')   # shader_vk.py reads its arguments at import: run classify alone
_env = {'re': re, 'GAME': {}, 'TYPE2': True, 'TEX_BASE': 0x20, 'IMG_BASE': 0x120, 'IMG_SLOTS': 8, 'SEPTEX_BASE': 0x168, 'SEPTEX_SLOT0': 128, 'SAMP_BASE': 0x568, 'SSBO': {}}
exec(_src[_src.index('def classify('):_src.index('# Binary reflection')], _env)
classify = _env['classify']


def bind(name):
    return {'name': name, 'type': 'sampled', 'count': 1, 'binding': 1}


class Type2(unittest.TestCase):
    def test_sampler_is_a_raw_uniform_word(self):   # cb 0xB0002: texture buffer c2, sampler buffer slot 10 (ubo 7); word 8 = c2 byte 32 = texture slot 0, sampler word 1
        e = classify('ps', bind('fp_t_cb720898_20004008'), {})
        self.assertEqual((e['kind'], e['reg']), ('tex', 0))
        self.assertEqual(e['samp_ubo_raw'], [7, 4])
        self.assertNotIn('samp', e); self.assertNotIn('samp_tex', e)

    def test_texture_comes_from_the_first_word_only(self):   # the second word is a sampler word of the uniform buffer, never a texture slot
        e = classify('ps', bind('fp_t_cb720898_20008008'), {})   # o0 = 8 (slot 0), o1 = 2
        self.assertEqual(e['reg'], 0); self.assertEqual(e['samp_ubo_raw'], [7, 8])
        e = classify('ps', bind('fp_t_cb720898_20000005'), {})   # o0 = 5 is no texture slot: none, even though o1 = 0 is no better
        self.assertIsNone(e['reg'])

    def test_off_by_default(self):   # a profile without android_handle_type2 on keeps the words path: no raw sampler source
        e = dict(_env, TYPE2=False); exec(_src[_src.index('def classify('):_src.index('# Binary reflection')], e)
        self.assertNotIn('samp_ubo_raw', e['classify']('ps', bind('fp_t_cb720898_20004008'), {}))
        self.assertIn("TYPE2 = GAME.get('android_handle_type2', 'off') == 'on'", _src)

    def test_reflection_record_carries_the_source(self):
        src = _src
        self.assertIn("SAMP_UBO_RAW = 0, 1, 2, 3, 4, 5", src)
        self.assertIn("samp, sarg = SAMP_UBO_RAW,", src)
        host = (REPO / 'nxnative/dm/android/gfx_vk.h').read_text(encoding='utf-8')
        self.assertIn('RS_NONE, RS_TEX, RS_SLOT, RS_ID, RS_UBO, RS_UBO_RAW', host)
        d = (REPO / 'nxnative/dm/android/gfx_vk_exec_descriptors.inc').read_text(encoding='utf-8')
        self.assertIn('case RS_UBO_RAW: sid = (int)(mem_handle((uint64_t)(ubo_word(st, b->samp_arg & 0xff, b->samp_arg >> 8) & 0xfff) << 20) >> 20)', d)


if __name__ == '__main__':
    unittest.main()
