"""The stand-in for nn::web::OfflineWebSession (dm/host/hle_web.c): ready at once, closed when it appears, and the game's wait for its end returns."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

HOST = Path(__file__).resolve().parents[1] / 'nxnative/dm/host'
HLE_H = r'''
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef uint32_t Result;
#define RES_OK 0u
#define LOG(...) ((void)0)
#define HLE_FORCE(sym, desc, ret, name, ...) static ret name(__VA_ARGS__)
static int g_sig;
static void hle_bind_system_event(void *e, int m) { (void)e; (void)m; }
static void hle_clear_system_event(void *e) { (void)e; g_sig = 0; }
static void hle_signal_system_event(void *e) { (void)e; g_sig++; }
'''
CODE = r'''
#include "hle_web.c"
#include <assert.h>
int main(void) {
    char s[0x100], m[8] = "x"; void *ev = NULL; size_t n = 9; static uint8_t rv[0x1010];
    h_webs_Ctor(s); assert(h_webs_WorkSize() == 0xd0); h_webs_Init(s, NULL, 0); assert(!h_webs_Needs(s));
    assert(!h_webs_Recv(s, &n, m, sizeof m));                              // no page, no message
    assert(h_webs_Start(s, &ev, NULL) == RES_OK && ev && !g_sig && h_webs_Needs(s));
    assert(h_webs_Recv(s, &n, m, sizeof m) == 1 && !n && !m[0] && !h_webs_Recv(s, &n, m, sizeof m));   // the ready message, once
    assert(h_webs_Send(s, "{}", 2) == 1 && !g_sig);
    assert(h_webs_Appear(s) == 1 && g_sig == 1); h_webs_ReqExit(s); assert(g_sig == 1);   // closed by Appear; a second end signals nothing
    memset(rv, 0xff, sizeof rv); assert(h_webs_Wait(s, rv) == RES_OK && !rv[0] && !rv[7] && !rv[8] && !rv[0x1008] && !g_sig && !h_webs_Needs(s));
    h_webs_Start(s, NULL, NULL); h_webs_ReqExit(s); assert(g_sig == 1 && h_webs_Wait(s, rv) == RES_OK && rv[0] == 2);   // the game closes it
    h_webs_Start(s, &ev, NULL); h_webs_Fini(s); assert(g_sig == 1 && !h_webs_Needs(s)); h_webs_Dtor(s);
    return 0;
}
'''


SAN = [] if sys.platform == 'win32' else ['-fsanitize=address,undefined']   # MinGW ships no sanitizer libraries


@unittest.skipUnless(shutil.which('cc'), 'needs a C compiler')
class OfflineWebSession(unittest.TestCase):
    def test_life(self):
        with tempfile.TemporaryDirectory() as t:
            t = Path(t); (t / 'hle.h').write_text(HLE_H, encoding='utf-8'); (t / 'hle_web.c').write_text((HOST / 'hle_web.c').read_text(encoding='utf-8'), encoding='utf-8')
            (t / 't.c').write_text(CODE, encoding='utf-8')
            subprocess.run(['cc', '-std=gnu11', '-O1', '-g', '-Wall', '-Wno-unused-function', '-Werror', *SAN, f'-I{t}', t / 't.c', '-o', t / 't', '-lpthread'], check=True)
            r = subprocess.run([t / 't'], capture_output=True, text=True, timeout=20)
            self.assertEqual(r.returncode, 0, r.stderr[-2000:])


if __name__ == '__main__':
    unittest.main()
