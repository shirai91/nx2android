"""A thread that waits by reading the clock sleeps between its reads (dm/host/tick_nap.h, DM_TICK_NAP)."""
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
#include "tick_nap.h"
int main(void) {
    tick_run_t r = {0}; uint64_t t = 1000000000u, first = t;
    for (; t - first < TICK_RUN_NS; t += 100) assert(!tick_nap_due(&r, 1, t));      // a short wait stays exact
    assert(tick_nap_due(&r, 1, t));                                                 // then it sleeps
    t += 150000; r.last = t; assert(tick_nap_due(&r, 1, t + 100));                  // the sleep itself does not end the run
    assert(!tick_nap_due(&r, 2, t + 200));                                          // another gate: a new run
    assert(!tick_nap_due(&r, 1, t + 300));
    for (int i = 0; i < 1000; i++) { t += TICK_GAP_NS + 1; assert(!tick_nap_due(&r, 1, t)); }   // work between the reads: never
    return 0;
}
'''


@unittest.skipUnless(shutil.which('cc'), 'needs a C compiler')
class TickNap(unittest.TestCase):
    def test_runs(self):
        with tempfile.TemporaryDirectory() as t:
            c, x = Path(t) / 't.c', Path(t) / 't'
            c.write_text(CODE, encoding='utf-8')
            subprocess.run(['cc', '-std=gnu11', '-O1', '-g', '-Wall', '-Werror', *SAN, f'-I{HOST}', c, '-o', x], check=True)
            r = subprocess.run([x], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr[-2000:])


if __name__ == '__main__':
    unittest.main()
