"""AAC's AudioSpecificConfig for the movie decoder (dm/host/aac_config.h): SBR detection and the MP4 esds box."""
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
#include "aac_config.h"
#define SBR(want, wrate, ...) do { uint8_t a[] = {__VA_ARGS__}; int r = -1; assert(aac_sbr(a, sizeof a, &r) == want && r == wrate); } while (0)
int main(void) {
    SBR(1, 48000, 0x13, 0x10, 0x56, 0xe5, 0x98);   // LC 24 kHz stereo + SBR to 48 kHz (Pikmin 3 Deluxe)
    SBR(0, 0, 0x13, 0x10, 0x56, 0xe5, 0x00);       // the extension without its present flag
    SBR(0, 0, 0x11, 0x90);                         // LC 48 kHz stereo
    SBR(1, 48000, 0x2b, 0x11, 0x88, 0x00);         // object type 5, 24 -> 48 kHz
    SBR(1, 0, 0x2b, 0x11);                         // object type 5, cut short: SBR, rate unknown
    int r; assert(!aac_sbr(NULL, 0, &r) && !r);
    const uint8_t *asc;
    uint8_t e[] = {0, 0, 0, 0, 3, 0x80, 0x80, 0x80, 0x22, 0, 0, 0, 4, 0x80, 0x80, 0x80, 0x17, 0x40, 0x15, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 5, 0x80, 0x80, 0x80, 5, 0x13, 0x10, 0x56, 0xe5, 0x98, 6, 1, 2};
    assert(aac_esds(e, sizeof e, &asc) == 5 && asc == e + 35);
    assert(aac_esds(e + 4, sizeof e - 4, &asc) == 5 && asc == e + 35);   // no version and flags
    uint8_t s[] = {3, 0x19, 0, 1, 0, 4, 0x11, 0x40, 0x15, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 5, 2, 0x11, 0x90, 6, 1, 2};   // one-byte lengths
    assert(aac_esds(s, sizeof s, &asc) == 2 && !memcmp(asc, "\x11\x90", 2));
    for (size_t n = 0; n < sizeof e - 3; n++) assert(!aac_esds(e, n, &asc));   // cut short anywhere: nothing, no read past the end
    assert(!aac_esds((const uint8_t *)"\3\xff\xff\xff\xff\xff\xff\xff", 8, &asc));
    return 0;
}
'''


@unittest.skipUnless(shutil.which('cc'), 'needs a C compiler')
class AacConfig(unittest.TestCase):
    def test_config(self):
        with tempfile.TemporaryDirectory() as t:
            c, x = Path(t) / 't.c', Path(t) / 't'
            c.write_text(CODE, encoding='utf-8')
            subprocess.run(['cc', '-std=gnu11', '-O1', '-g', '-Wall', '-Werror', '-Wno-nonnull', *SAN, f'-I{HOST}', c, '-o', x], check=True)
            r = subprocess.run([x], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr[-2000:])


if __name__ == '__main__':
    unittest.main()
