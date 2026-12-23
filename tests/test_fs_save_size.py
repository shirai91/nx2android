"""Verify nn::fs::GetSaveDataSize and GetSaveDataSizeMax report journal strictly smaller than data size."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
import csrc  # noqa: E402


@unittest.skipUnless(shutil.which('cc'), 'host C compiler required')
class FsSaveSizeTests(unittest.TestCase):
    def test_save_data_size_exceeds_journal_size(self):
        src = csrc.read('nxnative/dm/host/hle_fs.c')
        fn_size = csrc.function(
            src,
            'HLE_FORCE("_ZN2nn2fs15GetSaveDataSizeEPlS1_RKNS_7account3UidE",',
            'hle_fs.c',
        )
        fn_max = csrc.function(
            src,
            'HLE_FORCE("_ZN2nn2fs18GetSaveDataSizeMaxEPlS1_",',
            'hle_fs.c',
        )
        code = (
            '#include <assert.h>\n'
            '#include <stdint.h>\n'
            '#include <stddef.h>\n'
            'typedef uint32_t Result;\n'
            '#define RES_OK 0u\n'
            '#define HLE_FORCE(sym, desc, ret, name, ...) static ret name(__VA_ARGS__)\n'
            + fn_size
            + fn_max +
            'int main(void) {\n'
            '    int64_t size = 0, journal = 0;\n'
            '    assert(h_fs_SaveSize(&size, &journal, NULL) == RES_OK);\n'
            '    assert(size > 0 && journal > 0);\n'
            '    assert(size > journal);\n'
            '    assert(size - journal >= (64ll << 20));\n'
            '    int64_t max_size = 0, max_journal = 0;\n'
            '    assert(h_fs_SaveSizeMax(&max_size, &max_journal) == RES_OK);\n'
            '    assert(max_size >= size && max_journal > 0 && max_size > max_journal);\n'
            '    /* NULL output pointers must be handled safely. */\n'
            '    assert(h_fs_SaveSize(NULL, NULL, NULL) == RES_OK);\n'
            '    assert(h_fs_SaveSizeMax(NULL, NULL) == RES_OK);\n'
            '    return 0;\n'
            '}\n'
        )
        with tempfile.TemporaryDirectory(prefix='nx2a-savesize-') as d:
            c_path = Path(d) / 'test.c'
            exe = Path(d) / ('test.exe' if sys.platform == 'win32' else 'test')
            c_path.write_text(code, encoding='utf-8')
            subprocess.run(['cc', '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror', str(c_path), '-o', str(exe)],
                           check=True, capture_output=True, text=True)
            r = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)


if __name__ == '__main__':
    unittest.main()
