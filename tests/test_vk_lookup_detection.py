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
        self.assertEqual(graphics(['vkCreateInstance', 'nvnBootstrapLoader'], main_spirv=1), 'nvn')


if __name__ == '__main__':
    unittest.main()
