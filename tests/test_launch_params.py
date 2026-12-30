"""The launch parameters of a program without its launcher (dm/host/launch_params.h, DM_LAUNCH_PARAMS)."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

HOST = Path(__file__).resolve().parents[1] / 'nxnative/dm/host'
SAN = [] if sys.platform == 'win32' else ['-fsanitize=address,undefined']   # MinGW ships no sanitizer libraries
CODE = r'''
#include <assert.h>
#include <string.h>
#include "launch_params.h"
int main(void) {
    const char *l = "-R|-O|-X -VJ"; char t[LAUNCH_PARAM_MAX], big[400];
    assert(launch_param_at(l, 0, t) && !strcmp(t, "-R"));
    assert(launch_param_at(l, 2, t) && !strcmp(t, "-X -VJ"));
    assert(!launch_param_at(l, 3, t));
    assert(launch_param_index(l, "-O") == 1 && launch_param_index(l, "") == 0 && launch_param_index(l, NULL) == 0);
    assert(launch_param_index(l, "-") == 0 && launch_param_index(l, "gone") == 0);   // not in the list any more: the first
    assert(launch_param_next(l, 0) == 1 && launch_param_next(l, 2) == 0);            // round again
    assert(launch_param_next("-R", 0) == 0);                                         // one entry: always that one
    memset(big, 'a', sizeof big - 1); big[sizeof big - 1] = 0;
    assert(launch_param_at(big, 0, t) && strlen(t) == LAUNCH_PARAM_MAX - 1);         // cut to the buffer
    return 0;
}
'''


@unittest.skipUnless(shutil.which('cc'), 'needs a C compiler')
class LaunchParams(unittest.TestCase):
    def test_choice(self):
        with tempfile.TemporaryDirectory() as t:
            c, x = Path(t) / 't.c', Path(t) / 't'
            c.write_text(CODE, encoding='utf-8')
            subprocess.run(['cc', '-std=gnu11', '-O1', '-g', '-Wall', '-Werror', *SAN, f'-I{HOST}', c, '-o', x], check=True)
            r = subprocess.run([x], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr[-2000:])


if __name__ == '__main__':
    unittest.main()
