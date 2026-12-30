"""The rewriter's per-build patch files (dm/tools/sdk_patches.py, dm/games/<id>/patches.py, loaded by dm/tools/patch_nso.py): no build ID is claimed twice, every entry has
the form patch_nso.py expects, a game's file names only builds of its own profile's non-sdk modules, sdk_patches.py only sdk modules some profile ships; and the NSP script's
rewrite step keys its reuse on the patch files of the game's builds only. No game files needed (temporary files only in a temporary folder)."""
import importlib.util
from pathlib import Path
import re
import shutil
import sys
import tempfile
import unittest

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / 'dm/tools')); sys.path.insert(0, str(REPO / 'dm/games'))
sys.path.insert(0, str(REPO / 'dm/android/tools'))   # a profile's patches.py may import spv_post for its SPIR-V patch (patch_nso.py puts the folder on the path the same way)
import game   # noqa: E402

FILES = [REPO / 'dm/tools/sdk_patches.py'] + sorted((REPO / 'dm/games').glob('*/patches.py'))


def load(path, n):
    spec = importlib.util.spec_from_file_location(f'patches_{n}', path); m = importlib.util.module_from_spec(spec); spec.loader.exec_module(m)
    return m


MODS = {p: load(p, n) for n, p in enumerate(FILES)}
HEX = re.compile(r'[0-9a-f]+$')


def builds_of(g):   # {build ID: module name} of a profile's build rows and nro_build rows (a profile or its title ID)
    g = game.load(g) if isinstance(g, str) else g
    nros = {bid: m for _, *mods in g.values('nro_build') for m, bid in (x.split('=', 1) for x in mods)}
    return {bid: m for row in g.builds().values() for m, bid in row.items() if m != 'display'} | nros


class Registry(unittest.TestCase):
    def test_no_build_claimed_twice(self):
        for kind in ('CUTS', 'OBS', 'FRAME_STEP'):
            seen = {}
            for p, m in MODS.items():
                for bid in getattr(m, kind, {}):
                    self.assertNotIn(bid, seen, f'{kind} of {bid} in {seen.get(bid)} and {p}'); seen[bid] = p

    def test_entry_forms(self):
        for p, m in MODS.items():
            for bid, cuts in getattr(m, 'CUTS', {}).items():
                self.assertRegex(bid, r'^[0-9a-f]{32}$')
                for off, ob, nb, why in cuts:
                    self.assertTrue(isinstance(off, int) and HEX.match(ob) and HEX.match(nb) and len(ob) == len(nb) and len(ob) % 8 == 0 and why, f'{p} {bid} {off:#x}')
            for bid, gates in getattr(m, 'OBS', {}).items():
                for off, oid, word, why in gates:
                    self.assertTrue(isinstance(off, int) and isinstance(oid, int) and HEX.match(word) and len(word) == 8 and why, f'{p} {bid} {off:#x}')
            for bid, fn in getattr(m, 'FRAME_STEP', {}).items():
                self.assertTrue(callable(fn), f'{p} {bid}')
            for key, fn in getattr(m, 'SPIRV', {}).items():   # a profile's SPIR-V patch: read by the Android shader build (shader_vk.py spirv_patches), not by patch_nso.py
                self.assertRegex(key, r'^[0-9a-f]{16}$'); self.assertTrue(callable(fn), f'{p} {key}')
            self.assertFalse({k for k, v in vars(m).items() if k.isupper() and isinstance(v, dict)
                              and k not in ('CUTS', 'OBS', 'FRAME_STEP', 'FPS60', 'SPIRV')} - set(dir(__import__('nso_asm'))),
                             f'{p}: a table patch_nso.py does not read')

    def test_fps60_tables(self):   # FPS60: the code cuts of `porter port --fps60` (porter/pipeline.py), which the rewriter applies after the CUTS of the same build
        for p, m in MODS.items():
            for bid, rows in getattr(m, 'FPS60', {}).items():
                self.assertEqual(p.name, 'patches.py'); self.assertEqual(builds_of(p.parent.name).get(bid), 'main', f'{p}: FPS60 of {bid}')
                byte = {off + i: v for off, _, nb, _ in getattr(m, 'CUTS', {}).get(bid, []) for i, v in enumerate(bytes.fromhex(nb))}
                for off, ob, nb, why in rows:
                    self.assertTrue(HEX.match(ob) and HEX.match(nb) and len(ob) == len(nb) and len(ob) % 8 == 0 and why, f'{p} {bid} {off:#x}')
                    for i, v in enumerate(bytes.fromhex(ob)): self.assertEqual(byte.get(off + i, v), v, f'{p} {bid} {off + i:#x}: the original bytes are those the CUTS leave')

    def test_game_files_name_their_own_builds(self):
        for p, m in MODS.items():
            if p.name != 'patches.py': continue
            own = builds_of(p.parent.name)
            for kind in ('CUTS', 'OBS', 'FRAME_STEP'):
                for bid in getattr(m, kind, {}):
                    self.assertIn(bid, own, f'{p}: {kind} of {bid}, which is no build of profile {p.parent.name}')
                    self.assertNotEqual(own[bid], 'sdk', f'{p}: {bid} is an sdk build; its patches go in dm/tools/sdk_patches.py')

    def test_sdk_file_names_sdk_builds(self):
        sdk = {bid for g in game.all_games() for bid, m in builds_of(g).items() if m == 'sdk'}
        m = MODS[REPO / 'dm/tools/sdk_patches.py']
        self.assertFalse(getattr(m, 'OBS', {}) or getattr(m, 'FRAME_STEP', {}))
        for bid in m.CUTS: self.assertIn(bid, sdk, f'sdk_patches.py: {bid} is no sdk build of any profile')


class RewriteKey(unittest.TestCase):
    def test_patch_files_of_the_games_builds(self):
        spec = importlib.util.spec_from_file_location('build_ipa_from_nsp', REPO / 'scripts/build_ipa_from_nsp.py')
        nsp = importlib.util.module_from_spec(spec); spec.loader.exec_module(nsp)
        tmp = Path(tempfile.mkdtemp()); self.addCleanup(shutil.rmtree, tmp)
        gid = '0100ECD018EBE000'   # Paper Mario: The Thousand-Year Door: a main in its own patches.py, an sdk build in sdk_patches.py
        for bid, m in builds_of(gid).items():
            if m in ('main', 'sdk'): (tmp / m).write_bytes(b'NSO0' + bytes(0x3c) + bytes.fromhex(bid))
        got = nsp.patch_files(REPO, tmp, ['main', 'sdk'])
        self.assertEqual(got, [REPO / 'dm/tools/sdk_patches.py', REPO / 'dm/games' / gid / 'patches.py'])
        # Zero-filled instruction padding can match patch_files' conservative text
        # search. Use a deterministic synthetic ID absent from every patch file.
        unknown = '1234567890abcdef1234567890abcdef'
        self.assertTrue(all(unknown not in p.read_text(encoding='utf-8') for p in FILES))
        for name in ('main', 'sdk'):
            (tmp / name).write_bytes(b'NSO0' + bytes(0x3c) + bytes.fromhex(unknown))
        self.assertEqual(nsp.patch_files(REPO, tmp, ['main', 'sdk']), [])   # an unregistered build: no patch file counts
        g = game.load(gid)
        self.assertNotIn(REPO / 'dm/games' / gid / 'patches.py', nsp.profile_files(g))   # only the rewrite step reads it


if __name__ == '__main__':
    unittest.main()
