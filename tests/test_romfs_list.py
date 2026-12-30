"""porter/romfs_list.py: the list of a RomFS (android.tsv romfs_list) from which dm/host/hle_fs.c answers directory listings (romfs_list_load)"""
import shutil
import subprocess
import sys
import tempfile
import types
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'nxnative/dm/android/tools'))
import android_profile as A  # noqa: E402
from porter import romfs_list as L  # noqa: E402

HARNESS = r'''
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif
#undef DT_DIR
#undef DT_REG
#define DT_DIR 4
#define DT_REG 8
#undef X_OK
#define X_OK 0
static int reds;
#define LOG(...) do { char l[2048]; snprintf(l, sizeof l, __VA_ARGS__); reds += !strncmp(l, "[RED]", 5); } while (0)
#define die(m) abort()
static char *g_list;
#define getenv(n) g_list
'''
MAIN = r'''
static const dir_index *at(const char *root, const char *rel) {
    char p[2048]; snprintf(p, sizeof p, "%s%s%s", root, *rel ? "/" : "", rel); return dir_index_find(p, fnv1a(p));
}
static const name_ent *in(const dir_index *x, const char *name) {
    name_ent key = {.guest = name}; return bsearch(&key, x->e, x->n, sizeof *x->e, name_ent_cmp);
}
int main(int argc, char **argv) {   // the RomFS, the list, whether the list is whole
    assert(argc == 4); const char *root = argv[1]; g_list = argv[2]; romfs_list_load(root);
    if (*argv[3] == '0') { assert(reds == 1 && !at(root, "") && !at(root, "Data")); return 0; }
    assert(!reds);
    const dir_index *r = at(root, ""), *d = at(root, "Data"), *many = at(root, "Data/many"), *none = at(root, "empty");
    assert(r && r->listed && r->n == 3 && d && d->n == 2 && many && many->n == 100 && none && none->n == 0 && !at(root, "Data/many/f1.bin") && !at(root, "nope"));
    const name_ent *e = in(r, "Data"); assert(e && e->dt == DT_DIR);
    e = in(r, "a b.txt"); assert(e && e->dt == DT_REG && e->size == 2 && !strcmp(e->phys, "a b.txt"));
    e = in(many, "f37.bin"); assert(e && e->size == 37);
    e = in(d, "\xe7\x89\xa7.bin"); assert(e && e->size == 5);
    assert(!in(r, "data"));   // names are case-sensitive, as on the console
    return 0;
}
'''


class RomfsList(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(); self.t = Path(self.tmp.name); self.addCleanup(self.tmp.cleanup)
        r = self.r = self.t / 'RomFS'; (r / 'Data/many').mkdir(parents=True); (r / 'empty').mkdir()
        (r / 'a b.txt').write_bytes(b'hi'); (r / 'Data/牧.bin').write_bytes(b'12345')
        for i in range(100): (r / f'Data/many/f{i}.bin').write_bytes(bytes(i))

    def test_list(self):
        got = list(L.lines(self.r))
        self.assertEqual(got[:5], ['NXRL 1', 'D\t', 'S\tData', 'F\t2\ta b.txt', 'S\tempty'])
        self.assertEqual(got[-1], 'E\t4')
        self.assertIn('D\tData/many', got); self.assertIn('F\t37\tf37.bin', got); self.assertIn('F\t5\t牧.bin', got)

    def test_name_that_does_not_fit(self):
        real = L.os.scandir
        class One:   # (Windows has no such file name to make)
            name = 'a\tb'
        class It(list):
            def __enter__(self): return self
            def __exit__(self, *a): pass
        L.os.scandir = lambda p: It([One()])
        try: self.assertFalse(L.write(self.r, self.t / 'x.lst'))
        finally: L.os.scandir = real
        self.assertFalse((self.t / 'x.lst').exists())

    def test_host_reads_it(self):
        cc = shutil.which('cc') or shutil.which('clang')
        if not cc: self.skipTest('a C compiler is needed')
        src = (ROOT / 'nxnative/dm/host/hle_fs.c').read_text(encoding='utf-8')
        a = src.index('typedef struct { const char *guest, *phys;'); b = src.index('// Returns NULL when it cannot be built', a)
        c, exe = self.t / 'check.c', self.t / 'check.exe'; c.write_text(HARNESS + src[a:b] + MAIN, encoding='utf-8')
        r = subprocess.run([cc, '-std=gnu11', '-Wall', '-Werror', str(c), '-o', str(exe)], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        good = self.t / 'romfs.lst'; self.assertTrue(L.write(self.r, good)); text = good.read_bytes()
        cases = {'whole': (text, '1'), 'cut': (text[:len(text) // 2], '0'), 'no end': (text[:text.rindex(b'E\t')], '0'), 'other version': (text.replace(b'NXRL 1', b'NXRL 2'), '0'),
                 'wrong count': (text.replace(b'E\t4', b'E\t5'), '0'), 'bad line': (text.replace(b'F\t2\ta b', b'Q\t2\ta b'), '0'), 'empty': (b'', '0')}
        for name, (data, ok) in cases.items():
            with self.subTest(name):
                f = self.t / 'case.lst'; f.write_bytes(data)
                r = subprocess.run([str(exe), self.r.as_posix(), f.as_posix(), ok], capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, r.stderr)

    def test_profile_key(self):
        def prof(row):
            (self.t / 'android.tsv').write_text('status\tplayable\npackage\torg.nx2a.x\n' + row, encoding='utf-8')
            return A.AndroidProfile(types.SimpleNamespace(id='0100000000000000', dir=self.t))
        self.assertTrue(prof('romfs_list\tyes\n').romfs_list); self.assertTrue(prof('').romfs_list); self.assertFalse(prof('romfs_list\tno\n').romfs_list)
        with self.assertRaises(A.ProfileError): prof('romfs_list\tmaybe\n').check()


if __name__ == '__main__':
    unittest.main()
