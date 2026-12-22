"""Where a Game Freak Oodle title's decoder runs (pipeline.check_graphics): the Mac host on a Mac that can build it (Apple silicon and the Xcode command-line tools), which
runs the game's own arm64 OodleLZ_Decompress natively and needs no device, and the Android device everywhere else. The split's own Mac-host path (pipeline.mac_oodle) is
exercised by a port; this covers the choice, its fallback and the adb requirement."""
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

REPO = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(REPO))
from porter import pipeline


class Profile(dict):
    """The profile object check_graphics reads: dict-like rows, an id and the modules list."""
    id = '0100F43008C44000'
    def words(self, key): return ['main', 'sdk']


class OodleRoute(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix='nx2a-oodle-route-')
        self.addCleanup(self.tmp.cleanup)
        root = Path(self.tmp.name)
        p = self.port = object.__new__(pipeline.Port)
        p.work = root / 'build'; p.aw = p.work / 'android'; p.logs = p.work / 'logs'; p.logs.mkdir(parents=True)
        p.versions = ['v0']; p.pkg_ver = 'v0'; p.dirs = {'v0': root / 'extract/v0'}; p.game = p.dirs['v0']
        (p.game / 'RomFS').mkdir(parents=True)
        p.o = pipeline.Options(folder=root); p.cfg = {}; p.env = {}; p.app_name = 'Fixture'
        p.tools = {}   # no adb: a port that does not install may leave it out, but this game's shaders need it off a Mac
        p.g = Profile()
        self.src = {k: (False, '') for k in ('glslc_capture', 'oodle_packs', 'ue_decode', 'ue_legacy')}
        self.src.update(graphics=('nvn', 'NVN'), oodle_packs=(True, "1 Trinity pack file(s) (ONEPACK, arc/data.trpfs): Oodle-compressed"))
        for target, value in ((pipeline.profile_guess, 'build_sources'), (pipeline, 'say'), (pipeline, 'PROG')):
            patch.object(target, value, return_value=self.src if value == 'build_sources' else None).start()
        self.addCleanup(patch.stopall)

    def check(self, platform, apple_silicon, xcrun):
        with patch.object(pipeline.sys, 'platform', platform), \
             patch.object(pipeline.nsp, 'apple_silicon', return_value=apple_silicon), \
             patch.object(pipeline.shutil, 'which', return_value=xcrun):
            self.port.check_graphics()

    def test_macos_decodes_in_the_mac_host_and_needs_no_device(self):
        self.check('darwin', True, '/usr/bin/xcrun')
        self.assertTrue(self.port.oodle_mac)

    def test_an_intel_mac_falls_back_to_the_device(self):
        with self.assertRaisesRegex(pipeline.BuildError, 'needs adb'):
            self.check('darwin', False, '/usr/bin/xcrun')
        self.assertFalse(self.port.oodle_mac)

    def test_a_mac_without_the_xcode_tools_falls_back_to_the_device(self):
        with self.assertRaisesRegex(pipeline.BuildError, 'needs adb'):
            self.check('darwin', True, None)
        self.assertFalse(self.port.oodle_mac)

    def test_other_platforms_need_the_device(self):
        with self.assertRaisesRegex(pipeline.BuildError, 'needs adb'):
            self.check('win32', False, None)
        self.assertFalse(self.port.oodle_mac)

    def inline_unreal(self, **attrs):
        self.src.update(oodle_packs=(False, ''), ue_legacy=(True, '2 Unreal pak(s) with the shaders inline'))
        for k, v in attrs.items(): setattr(self.port, k, v)
        self.port.tools = {'adb': 'adb'}
        with patch.object(pipeline, 'Adb') as adb:
            self.port.check_graphics()
            adb.return_value.pick.assert_called_once()

    def test_a_provisional_profile_decodes_inline_unreal_shaders_on_the_device(self):
        self.inline_unreal(provisional=True)
        self.assertTrue(self.port.uel_why)

    def test_a_profile_without_the_key_is_still_refused(self):
        with self.assertRaisesRegex(pipeline.BuildError, 'cannot run yet'): self.inline_unreal(provisional=False)

    def test_a_profile_with_the_key_decodes_on_the_device(self):
        self.port.g['ue_legacy_decode'] = 'device'
        self.inline_unreal(provisional=False)
        self.assertTrue(self.port.uel_why)


if __name__ == '__main__':
    unittest.main()
