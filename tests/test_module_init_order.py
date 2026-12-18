"""Verify run_module_inits calls module DT_INIT in reverse load order (sdk -> subsdk* -> main)."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import csrc  # noqa: E402


@unittest.skipUnless(shutil.which('cc'), 'host C compiler required')
class ModuleInitOrderTests(unittest.TestCase):
    def test_reverse_load_order_and_skips(self):
        src = csrc.read('nxnative/dm/host/loader.c')
        fn = csrc.function(src, 'void run_module_inits(void) {', 'loader.c')
        code = (
            '#include <assert.h>\n'
            '#include <stdint.h>\n'
            '#include <string.h>\n'
            '#define LOG(...) ((void)0)\n'
            'typedef struct {\n'
            '    const char *name;\n'
            '    uint64_t base, init, init_arraysz;\n'
            '    int nro;\n'
            '} module_t;\n'
            'static module_t g_mod[8];\n'
            'static int g_nmod;\n'
            'static int g_order[8];\n'
            'static int g_norder;\n'
            'static void init_main(void) { g_order[g_norder++] = 1; }\n'
            'static void init_subsdk0(void) { g_order[g_norder++] = 2; }\n'
            'static void init_sdk(void) { g_order[g_norder++] = 3; }\n'
            'static void init_nro(void) { g_order[g_norder++] = 99; }\n'
            + fn +
            'int main(void) {\n'
            '    /* Load order: main, subsdk0, sdk, plus a no-init module and an NRO. */\n'
            '    g_nmod = 5;\n'
            '    g_mod[0] = (module_t){"main", (uint64_t)(uintptr_t)init_main - 0x30, 0x30, 808, 0};\n'
            '    g_mod[1] = (module_t){"noinit", 0x1000, 0, 0, 0};\n'
            '    g_mod[2] = (module_t){"subsdk0", (uint64_t)(uintptr_t)init_subsdk0 - 0x30, 0x30, 360, 0};\n'
            '    g_mod[3] = (module_t){"nro0", (uint64_t)(uintptr_t)init_nro - 0x30, 0x30, 8, 1};\n'
            '    g_mod[4] = (module_t){"sdk", (uint64_t)(uintptr_t)init_sdk - 0x30, 0x30, 776, 0};\n'
            '    run_module_inits();\n'
            '    assert(g_norder == 3);\n'
            '    assert(g_order[0] == 3); /* sdk first */\n'
            '    assert(g_order[1] == 2); /* subsdk0 second */\n'
            '    assert(g_order[2] == 1); /* main last */\n'
            '    return 0;\n'
            '}\n'
        )
        with tempfile.TemporaryDirectory(prefix='nx2a-modinit-') as d:
            c_path = Path(d) / 'test.c'
            exe = Path(d) / ('test.exe' if sys.platform == 'win32' else 'test')
            c_path.write_text(code, encoding='utf-8')
            subprocess.run(['cc', '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror', str(c_path), '-o', str(exe)],
                           check=True, capture_output=True, text=True)
            r = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)


if __name__ == '__main__':
    unittest.main()
