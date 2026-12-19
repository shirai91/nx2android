"""A game that loads Vulkan by name (Minecraft: main imports no graphics API and looks vkGetInstanceProcAddr up through nn::ro) is a Vulkan game (profile_guess.shader_sources)."""
import sys, unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'nxnative/dm/games'))
import profile_guess as pg


def graphics(imports, **kw):
    return pg.shader_sources(set(imports), 0, [], 0, 0, **kw)['graphics'][0]


class VkLookupDetection(unittest.TestCase):
    def test_loader_by_name_is_vulkan(self):
        self.assertEqual(graphics([pg.RO_LOOKUP], vk_names=True), 'vulkan')

    def test_names_or_lookup_alone_are_not(self):
        self.assertEqual(graphics([pg.RO_LOOKUP]), 'nvn')
        self.assertEqual(graphics([], vk_names=True), 'nvn')

    def test_another_graphics_api_wins(self):   # SDL carries the Vulkan names in an NVN or OpenGL game too
        self.assertEqual(graphics([pg.RO_LOOKUP, 'nvnBootstrapLoader'], vk_names=True), 'nvn')
        self.assertEqual(graphics([pg.RO_LOOKUP, 'eglCreateWindowSurface'], vk_names=True, gl_names=1), 'gl')

    def test_imports_still_decide(self):
        self.assertEqual(graphics(['vkCreateInstance', 'vkGetInstanceProcAddr']), 'vulkan')
        self.assertEqual(graphics(['vkGetInstanceProcAddr']), 'nvn')

    def test_both_apis(self):   # Muv-Luv REMASTERED: a Vulkan renderer beside an NVN device for its movies
        both = [*pg.VK_DRAWS, 'nvnBootstrapLoader']
        self.assertEqual(graphics(both, main_spirv=470), 'vulkan')
        self.assertEqual(graphics(both), 'nvn')
        self.assertEqual(graphics(both, main_spirv=470, main_nvn=1), 'nvn')
        self.assertEqual(graphics([*both, 'glslcCompile'], main_spirv=470), 'nvn')
        self.assertEqual(graphics(both, main_spirv=470, romfs_nvn=1), 'nvn')   # it draws with the NVN programs in its RomFS
        self.assertEqual(graphics(['vkCreateInstance', 'nvnBootstrapLoader'], main_spirv=1), 'nvn')

    def test_nvn_programs_in_the_romfs(self):
        import struct, tempfile
        from pathlib import Path
        ctl = bytearray(0x800); ctl[:4] = pg.NVN_CTL_MAGIC; struct.pack_into('<I', ctl, 0x704, 0x240)
        with tempfile.TemporaryDirectory() as t:
            t = Path(t); (t / 'data').mkdir()
            (t / 'data/empty').write_bytes(b''); (t / 'data/a.spv').write_bytes(pg.SPIRV_MAGIC + bytes(0x900))
            (t / 'data/chance.tex').write_bytes(b'x' * 0x101 + pg.NVN_CTL_MAGIC + bytes(0x900))   # the four bytes alone, off a word boundary
            (t / 'data/chance2.tex').write_bytes(b'x' * 0x100 + pg.NVN_CTL_MAGIC + b'\xff' * 0x900)   # and with no code length behind them
            self.assertEqual(pg.nvn_program_files(t), 0)
            (t / 'data/pack.arc').write_bytes(b'ARC0' + bytes(0xffc) + ctl); self.assertEqual(pg.nvn_program_files(t), 1)
            (t / 'data/b.bnsh').write_bytes(b'BNSH' + bytes(0x40)); self.assertEqual(pg.nvn_program_files(t), 2)


if __name__ == '__main__':
    unittest.main()
