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
    unsigned char b[8]; const char *g = "u32:lang:en=0/ja=1/fr=2/de=3,0";
    #define IS(n, x, y) (launch_param_bytes(g, n, b, sizeof b) == 8 && b[0] == (x) && b[4] == (y) && !(b[1] | b[2] | b[3] | b[5] | b[6] | b[7]))
    assert(IS("de", 3, 0) && IS("de-DE", 3, 0) && IS("fr-CA", 2, 0) && IS("ja", 1, 0));
    assert(IS("es", 0, 0) && IS("d", 0, 0) && IS("", 0, 0) && IS(NULL, 0, 0));       // no number for the language: the first
    assert(!launch_param_bytes(g, "de", b, 7));                                      // does not fit
    g = "u32:0x10,7"; assert(IS("de", 16, 7));
    assert(launch_param_bytes("-R", "de", b, 8) == 3 && !memcmp(b, "-R", 3) && !launch_param_bytes("-R", "de", b, 2));
    g = "bin:lang8,f32=1.12,f32=2.24"; unsigned char c[16]; float f[2];
    assert(launch_param_bytes(g, "de", c, 16) == 16 && !memcmp(c, "de\0\0\0\0\0\0", 8)); memcpy(f, c + 8, 8); assert(f[0] == 1.12f && f[1] == 2.24f);
    assert(launch_param_bytes(g, "zh-Hans", c, 16) == 16 && !memcmp(c, "zh-Hans", 8) && launch_param_bytes(g, NULL, c, 16) == 16 && !memcmp(c, "en", 3));
    assert(!launch_param_bytes(g, "de", c, 15) && !launch_param_bytes(g, "de", c, 7));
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
