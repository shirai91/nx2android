"""Frostbite's simulation rate and frame regulator, found by name in main (hle_fpslock.c): fps_frostbite_harness.c on a main in miniature."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
CASES = {0: 'found and written', 2: 'another object in the cache word', 3: 'two regulators', 4: 'type info through a relocated pointer', 5: 'not Frostbite', 6: 'a 32-bit main without a key page',
         7: 'the class name outside the read-only data'}


@unittest.skipUnless(shutil.which('cc') and sys.platform == 'darwin', "needs a C compiler and macOS's mach headers")
class Frostbite(unittest.TestCase):
    def test_cases(self):
        with tempfile.TemporaryDirectory() as t:
            (Path(t) / 'game_profile.h').write_text('')
            x = Path(t) / 't'; dm = ROOT / 'nxnative/dm'
            r = subprocess.run(['cc', '-std=gnu11', '-g', '-w', '-fsanitize=address,undefined', f'-I{t}', f'-I{dm / "host"}', f'-I{dm}', ROOT / 'tests/fps_frostbite_harness.c', '-o', x], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr[-3000:])
            for n, what in CASES.items():
                with self.subTest(what):
                    r = subprocess.run([x, str(n)], capture_output=True, text=True); self.assertEqual(r.returncode, 0, r.stderr[-3000:])


if __name__ == '__main__': unittest.main()
