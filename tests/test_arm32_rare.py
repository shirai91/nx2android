"""nxnative/dm/host/arm32_rare.h: the ARM32 instructions the runtime executes itself, against what a Snapdragon 8 Gen 2 computed in AArch32 state.

Each row of REFERENCE is an instruction word and the CRC-32 of the whole state (R0-R7, the Q flag, D0-D31, 64 bytes of memory at R1) it left in four runs. The inputs come from
the generator in HARNESS, the same one the reference program on the device used: random state, then a run near the positive and one at the negative end of the integer range."""
import platform, shutil, subprocess, tempfile, unittest, zlib
from pathlib import Path

HOST = Path(__file__).resolve().parents[1] / 'nxnative/dm/host'
REFERENCE = '''
e1042053 cc395f3b 022495a3 7f55a77c 36a19f95
e1242053 5b108f07 3b7410a9 dae971f4 18af8648
e1442053 c2b2c25d 33bbe3ea d914e462 e13d4040
e1655055 0017c1c6 0e22dde1 39c785f5 9e2ec6e6
e1006056 2e859e50 a17dc181 a0620164 605ac607
f2644b6c 51369d62 bc7db790 f14a26d5 52317470
f2142b46 2178c32e 9e4dc12b 56bc7d37 ec881176
f3242b46 25b4e1d3 67c1af0e 562649ee 4c09a562
f2221b03 16a78ea2 769b4dc8 cf8d36c3 c91116b3
f3521b2f 1e35e97f eed13831 c325a73a 5238f1ba
f3f00520 9fc0ab12 7c57264c f67ae521 8dce9799
f3b0854a d655fa45 bcf9322c ec6f992c 4f9e8fdb
f2e302c1 7edb7045 5c4e414d c4c2a711 ff9bbb95
f2d302e9 3534379e ad734449 a0ebcaac eb82a0bb
f3946665 78239811 bff17f82 642bf69e c0b510fd
f3a46a65 c53004fe 96aa1960 5a6ae266 69fc6bef
f2946a4f 1604c539 d0e9f8e4 743e5544 055266cf
f2a4066f 413057c6 5352fdeb cead62a8 20f53950
f3a2224f e679252a b0b638fe b9e2381b 024d8cf3
f3f00322 76b9ed0c 26cca97f fe1d9372 7a0730d7
f3f00364 f01fedd1 79861c60 9243dcaf 82e1da70
f3f003a0 a8f8de04 00d7bb6d c40152c1 1377f3ba
f3b063c2 f400de89 146f08f4 aab1a327 7136b738
f3f9c2e0 80066a43 c4d7003e d4a6a2fb 560700c8
f276ece4 f8dbf1cf 90d1a255 764e094e f082ec41
f3fae3a2 f07e46a8 0b11c341 599b9571 41b90bce
f3022cea e3207701 59503187 b2c3c1c0 47d4174f
f3506cea e41314cd 80030051 c6416503 bee2fe38
f3fa43e8 4aa3fb42 d0c9f34e 81a4859a c221d87b
f36a4cec b48a78ff 138d2dc8 16b88d50 bd793e8e
f2102c6e f3319121 f50c1578 a6f4b8e5 994a66ae
f2002c6c 0fa58b42 27b07b30 bee30426 210e37a3
f22e2cec 46d6e19e 8b1d1c1e 9199bca1 d2b260d5
f4e10b47 65c22211 298087a5 728470d2 e3f1d297
f4e10bc7 9abb374b 695e2b88 f6890868 6c2a576e
f4a107ed ae9e7c1e edc39e33 7cb813a3 2630f28b
f4a102af 37687403 1fbe01ec 40c09f65 a2c2c872
f4a11587 67d4bc05 50827003 5e23918c 4de1b64b
f4a130ed 7288d439 8bb1d908 bcc540f4 dc65e9eb
f4c10b8d c7ef317a 0e7876ad be7e49cf ee784437
f4c1e44f 909a0c36 a6a56091 d6befc6a 500451da
f4c1e987 1328a298 dc3161bd 90245b78 43582212
f4a14cad a0146bbe 9e489c2c 6434e207 c414a2dc
f4a14c0f bb98d65c 0a0a7a3e 046b9797 6aca85e2
f4a14d6f bf3b5d9a 2d51ea65 ee2c133b 79e3b161
f4a14e0d 85c48ebb 569292c5 b361aa86 a3135d61
f4a14fa7 3dcb0943 759399a5 d49bf81a bea6a11d
'''
HARNESS = r'''
#include <stdio.h>
#include "arm32_rare.h"
static uint32_t S = 1;
static uint32_t rn(void) { S = S * 1103515245u + 12345u; uint32_t a = S >> 16; S = S * 1103515245u + 12345u; return a << 16 | S >> 16; }
struct st { uint32_t r[8], q, pad; uint8_t v[256], m[64]; };
int main(int argc, char **argv) {
    static struct st s; static arm32_ctx_t c;
    for (int i = 1; i < argc; i++) for (int k = 0; k < 4; k++) {
        uint32_t w = (uint32_t)strtoul(argv[i], NULL, 16);
        for (unsigned j = 0; j < sizeof s / 4; j++) ((uint32_t *)&s)[j] = rn();
        s.q = s.pad = 0; s.r[1] = 0x10; s.r[7] = 8;
        if (k == 1) { s.r[3] = 0x7fffffff; s.r[4] = 0x70000000; s.r[0] = 1; s.r[6] = 0x7fffffff; }
        if (k == 2) { s.r[3] = 0x80000000; s.r[4] = 0x80000000; memset(s.v, 0x80, 256); }
        memcpy(c.r, s.r, 32); memcpy(c.v, s.v, 256); c.q_ge = 0;
        if (!arm32_rare_insn(w, &c, s.m)) { printf("unknown\\n"); continue; }
        memcpy(s.r, c.r, 32); memcpy(s.v, c.v, 256); s.q = c.q_ge & 1u << 27;
        for (unsigned j = 0; j < sizeof s; j++) printf("%02x", ((uint8_t *)&s)[j]);
        printf("\\n");
    }
    return 0;
}
'''.replace('\\\\n', '\\n')


@unittest.skipUnless(shutil.which('cc') and platform.machine() in ('arm64', 'aarch64'), 'needs an AArch64 computer with a C compiler')
class RareInstructions(unittest.TestCase):
    def test_against_a_cpu(self):
        rows = [r.split() for r in REFERENCE.split('\n') if r]
        with tempfile.TemporaryDirectory() as t:
            src = Path(t) / 't.c'; src.write_text(HARNESS)
            subprocess.run(['cc', '-O1', '-Wall', '-Werror', '-Wno-unused-function', '-include', 'stddef.h', '-include', 'stdlib.h', f'-I{HOST}', str(src), '-o', f'{t}/t'], check=True)
            out = subprocess.run([f'{t}/t'] + [r[0] for r in rows], check=True, capture_output=True, text=True).stdout.split('\n')
        for i, (word, *crcs) in enumerate(rows):
            for k, crc in enumerate(crcs):
                with self.subTest(word=word, run=k):
                    self.assertNotEqual(out[4 * i + k], 'unknown')
                    self.assertEqual(f'{zlib.crc32(bytes.fromhex(out[4 * i + k])):08x}', crc)


if __name__ == '__main__': unittest.main()
