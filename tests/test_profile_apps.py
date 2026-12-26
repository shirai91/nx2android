"""android.tsv app rows: the games of one program, each ported as an app of its own with --program N (porter/pipeline.py Port.pick_app, dm/android/tools/android_profile.py apps)."""
import types
import unittest
from unittest import mock

from porter import pipeline
from porter.upstream import android_profile

BUNDLE = '010002B013452000'   # Doodle Games Bundle: Doodle God and Doodle Mafia in one program


class ProfileApps(unittest.TestCase):
    def port(self, app):
        p = pipeline.Port.__new__(pipeline.Port); p.app, p.one_app, p.env = app, None, {'DM_PATCHES_EXTRA': 'an earlier run'}; p.o = types.SimpleNamespace(fps60=False); return p

    def test_a_game_of_the_program(self):
        p = self.port(int(BUNDLE, 16))
        with mock.patch.object(pipeline.nsp, 'PROGRAM', 2), mock.patch.object(pipeline, 'say'):
            p.pick_app(2); self.assertEqual(pipeline.nsp.PROGRAM, 0)   # the application's only program is ported
        self.assertEqual(p.one_app[:2], ('org.nx2a.doodlemafia', 'Doodle Mafia'))
        self.assertEqual(pipeline.app_stem(pipeline.game.load(BUNDLE), 'x', p.one_app), 'DoodleMafia')   # not the bundle's file name, which the other app has too
        p.fps_unlock(); self.assertEqual(p.env['DM_PATCHES_EXTRA'], str(p.one_app[2]))
        with self.assertRaises(pipeline.BuildError): self.port(int(BUNDLE, 16)).pick_app(3)

    def test_other_profiles_and_the_whole_bundle(self):
        p = self.port(0x0100521017B2A000)   # no app rows
        with mock.patch.object(pipeline.nsp, 'PROGRAM', 1): p.pick_app(1); self.assertEqual(pipeline.nsp.PROGRAM, 1)
        p.fps_unlock(); self.assertIsNone(p.one_app); self.assertNotIn('DM_PATCHES_EXTRA', p.env)

    def test_the_rows_are_checked(self):
        ap = android_profile.load(BUNDLE); keep = list(ap.rows)
        for bad in ('0 org.nx2a.a A', '3 org.nx2a.a', '3 nodots A', '3 org.nx2a.doodlegod Twice', '3 org.nx2a.a No cuts file'):
            ap.rows = keep + [('app', bad)]
            with self.assertRaises(android_profile.ProfileError, msg=bad): ap.check()
        ap.rows = keep; ap.check()

    def test_the_cuts_differ_only_in_the_game(self):
        ap = android_profile.load(BUNDLE); cuts = []
        for n in ap.apps:
            ns = {}; exec(ap.app_cuts(n).read_text(encoding='utf-8'), ns); cuts.append(next(iter(ns['CUTS'].values())))
        self.assertEqual([c[:2] for c in cuts[0]], [c[:2] for c in cuts[1]]); self.assertEqual(sum(a[2] != b[2] for a, b in zip(*cuts)), 1)


if __name__ == '__main__': unittest.main()
