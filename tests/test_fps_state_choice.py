"""The pause menu's 30 / 60 fps choice in a game whose frame step the host decides (hle_nvn.c fps_state_choice)."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / 'nxnative/dm/gfx/nvn/hle_nvn.c'
HEAD = r'''
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "dm_pacing.h"
#ifdef _WIN32   // MinGW has no setenv
#include <stdio.h>
static int setenv(const char *k, const char *v, int o) { char s[256]; (void)o; snprintf(s, sizeof s, "%s=%s", k, v); return _putenv(s); }
#endif
static _Alignas(8) uint8_t page[0x40]; static uint8_t *dm_fps_state = page;
'''
MAIN = r'''
static void set(float f) { memcpy(page, &f, sizeof f); }
static float get(void) { float f; memcpy(&f, page, sizeof f); return f; }
int main(void) {
    setenv("DM_FPS_TARGET", "30", 1); set(60); fps_state_choice(); assert(get() == 60);   // no Frame rate row: the target of the start stays
    setenv("DM_FPS_CHOICE", "1", 1); fps_state_choice(); assert(get() == 30 && fps_step_cap() == 30);
    setenv("DM_FPS_TARGET", "60", 1); fps_state_choice(); assert(get() == 60 && fps_step_cap() == 60);
    page[4] = 1; assert(fps_step_cap() == 30); fps_state_choice(); assert(get() == 60 && page[4] == 1); page[4] = 0;   // a prerendered movie holds 30 by itself
    set(0); fps_state_choice(); assert(get() == 0);                                       // the game's own limit was chosen at the start
    dm_fps_state = NULL; fps_state_choice();
    return 0;
}
'''

SAN = [] if sys.platform == 'win32' else ['-fsanitize=address,undefined']   # MinGW ships no sanitizer libraries


@unittest.skipUnless(shutil.which('cc'), 'needs a C compiler')
class FpsStateChoice(unittest.TestCase):
    def test_choice(self):
        text = SRC.read_text(encoding='utf-8')
        body = ''
        for name in ('fps_step_cap', 'fstep_on', 'fps_state_choice'):
            i = text.index(f'static {"void" if name == "fps_state_choice" else "int"} {name}(void) {{')
            one = text[i:text.index('\n', i)]
            body += (one if one.count('{') == one.count('}') else text[i:text.index('\n}\n', i) + 3]) + '\n'
        with tempfile.TemporaryDirectory() as t:
            c, x = Path(t) / 't.c', Path(t) / 't'
            c.write_text(HEAD + body + MAIN, encoding='utf-8')
            (Path(t) / 'game_profile.h').write_text('#define DM_GAME_FPS_TARGET 60\n#define DM_GAME_FPS_CEILING 0\n#define DM_GAME_FPS_HOLD 1\n#define DM_GAME_PRESENT_DISPLAY 0\n', encoding='utf-8')
            host = ROOT / 'nxnative/dm/host'
            subprocess.run(['cc', '-std=gnu11', '-g', '-Wall', '-Werror', *SAN, f'-I{t}', f'-I{host}', c, host / 'dm_pacing.c', '-o', x], check=True)
            r = subprocess.run([x], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr[-2000:])


if __name__ == '__main__':
    unittest.main()
