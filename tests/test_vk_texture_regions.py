"""Run NVN WriteTexels through the actual partial Vulkan upload with a CPU copy sink."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

import host_cc

DM = Path(__file__).resolve().parents[1] / 'nxnative/dm'


def function(src, signature):
    start = src.index(signature)
    return src[start:src.index('\n}', start) + 2] + '\n'


@unittest.skipUnless(shutil.which('cc'), 'a host C compiler is required')
class TextureRegions(unittest.TestCase):
    def test_totk_opts_in(self):
        profile = (DM / 'games/0100F2C0115B6000/android.tsv').read_text(encoding='utf-8')
        self.assertIn('env\tDM_VK_PKG_PART=1', profile.splitlines())

    def test_compressed_updates(self):
        hle = (DM / 'gfx/nvn/hle_nvn.c').read_text(encoding='utf-8')
        vk = (DM / 'android/gfx_vk_tex.c').read_text(encoding='utf-8')
        code = function(hle, 'static int write_region_bl(') + function(hle, 'static void prepare_region(')
        code += vk[vk.index('static uint64_t pkg_hash('):vk.index('// since: only the levels')]
        code += function(vk, 'static size_t pkg_upload_(vkimg_t *im, const tex_t *t, const vkfmt_t *f, int track_writes, const uint64_t *since) {')
        harness = Path(__file__).with_name('vk_texture_regions.c').read_text(encoding='utf-8')
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / 'regions.c'
            src.write_text(harness.replace('/* INSERT */', code), encoding='utf-8')
            exe = src.with_suffix('.exe' if os.name == 'nt' else '')
            subprocess.run(['cc', '-std=c11', '-O1', '-Wall', '-Werror', '-I', str(DM / 'gfx/tex'),
                            str(src), str(DM / 'gfx/tex/nvn_deswizzle.c'), str(DM / 'gfx/nvn/nvn_tex.c'),
                            '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True, timeout=60)
