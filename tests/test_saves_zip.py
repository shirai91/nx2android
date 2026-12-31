"""The save manager on the PC: saves_android.c and zip_android.c themselves, built with stubs for the host, over real zips and folders."""
import hashlib, os, re, shutil, subprocess, sys, tempfile, unittest, zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
A = ROOT / 'nxnative/dm/android'
TID = '0123456789ABCDEF'
MAIN = r'''
#include "saves_android.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
unsigned long long dm_fs_commit_count(void) { return 0; }
int main(int c, char **v) {   // <files root> <label> start | list | check <zip> | all <zip>
    dm_saves_game_name(v[2]);
    if (!strcmp(v[3], "start")) { dm_saves_start(v[1]); return 0; }
    dm_saves_paths(v[1]);
    if (!strcmp(v[3], "list")) { static dm_save_entry e[64]; int n = dm_saves_list(e, 64); for (int i = 0; i < n; i++) printf("%s|%s|%ld\n", e[i].name, dm_saves_short(e[i].name), e[i].files); return 0; }
    dm_save_entry s = {{0}}; char other[17], err[300] = ""; int r = (strcmp(v[3], "all") ? dm_saves_check : dm_saves_check_all)(v[4], &s, other, err, sizeof err);
    printf("%d|%ld|%lld|%d|%s|%s\n", r != 0, s.files, s.bytes, s.device, other, err); return 0;
}
'''


class SavesZip(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if sys.platform == 'win32': raise unittest.SkipTest('the save manager needs a POSIX C library')
        cc = shutil.which('cc') or shutil.which('clang')
        if not cc: raise unittest.SkipTest('a C compiler is needed')
        cls.build = Path(tempfile.mkdtemp(prefix='nx2a_test_szip_')); b = cls.build
        (b / 'dm.h').write_text(f'#pragma once\n#include <stdint.h>\n#include <stdio.h>\n#define DM_GAME_PROGRAM_ID 0x{TID}ull\n#define LOG(...) (fprintf(stderr, __VA_ARGS__), fputc(10, stderr))\n')
        if sys.platform != 'darwin':
            (b / 'sys').mkdir()
            (b / 'sys/clonefile.h').write_text('#include <stdio.h>\n#define RENAME_SWAP 2\n'
                'static int renamex_np(const char *a, const char *z, unsigned f) { char t[2000]; (void)f; snprintf(t, sizeof t, "%s.swp", z); return rename(z, t) || rename(a, z) || rename(t, a); }\n')
        (b / 'main.c').write_text(MAIN)
        r = subprocess.run([cc, '-D_GNU_SOURCE', '-D_DARWIN_C_SOURCE', '-w', '-fsanitize=address,undefined', '-g', f'-I{b}', f'-I{A}', str(b / 'main.c'), str(A / 'saves_android.c'), str(A / 'zip_android.c'), '-lz', '-o', str(b / 't')],
                           capture_output=True, text=True)
        if r.returncode and 'zlib.h' in r.stderr: raise unittest.SkipTest('zlib is needed')
        assert not r.returncode, r.stderr

    @classmethod
    def tearDownClass(cls): shutil.rmtree(cls.build, ignore_errors=True)

    def setUp(self):
        self.t = Path(tempfile.mkdtemp(prefix='nx2a_test_szip_')); self.addCleanup(shutil.rmtree, self.t, True)
        self.save, self.saves = self.t / 'save', self.t / 'saves'; self.save.mkdir(); self.saves.mkdir()

    def run_(self, *a, label='My Game: II'):
        r = subprocess.run([str(self.build / 't'), str(self.t), label, *map(str, a)], capture_output=True, text=True, env={**os.environ, 'DM_SAVE': str(self.save)})
        self.assertEqual(r.returncode, 0, r.stderr); return r.stdout

    def zip(self, name, files, comp=zipfile.ZIP_DEFLATED):
        p = self.saves / name
        with zipfile.ZipFile(p, 'w', comp) as z:
            for n, d in files.items(): z.writestr(n, d)
        return p

    def tree(self, d): return {p.relative_to(d).as_posix(): p.read_bytes() for p in d.rglob('*') if p.is_file()} if d.is_dir() else {}

    def import_(self, name):
        (self.saves / 'import.txt').write_text(f'{name}\nrequest=t\n'); self.run_('start')
        return dict(ln.split('=', 1) for ln in (self.saves / 'result.txt').read_text().splitlines())

    def check(self, p): return self.run_('check', p).rstrip('\n').split('|')

    def test_the_list_has_the_newest(self):   # more backups than the list holds, the folder's order being any
        for i in range(90): p = self.zip(f'b{(i * 37) % 90:02d}.zip', {f'{TID}/s': b'x'}); os.utime(p, (10**9 + (i * 37) % 90,) * 2)
        self.zip('damaged.zip', {'x': b''}).write_bytes(b'no zip'); (self.saves / 'note.txt').write_text('x')
        self.assertEqual([ln.split('|')[0] for ln in self.run_('list').splitlines()], [f'b{i:02d}.zip' for i in range(89, 25, -1)])

    def test_export(self):   # Python's own reader takes it: names, contents, the title ID's folders, an empty folder; the name is the game's and the time
        big = os.urandom(200000) + b'\0' * 300000
        (self.save / 'sub/empty').mkdir(parents=True); (self.save / 'a.dat').write_bytes(big); (self.save / 'sub/ü.dat').write_bytes(b''); d = self.t / 'save_device'; d.mkdir(); (d / 'd').write_bytes(b'dev')
        (self.saves / 'export.txt').write_text('export\nrequest=t\n'); self.run_('start')
        z, = self.saves.glob('*.zip'); self.assertRegex(z.name, r'^My_Game_II_\d{4}(_\d\d){5}\.zip$')
        with zipfile.ZipFile(z) as f:
            self.assertIsNone(f.testzip()); import unicodedata
            self.assertEqual({unicodedata.normalize('NFC', n): f.read(n) for n in f.namelist()}, {f'{TID}/': b'', f'{TID}/sub/': b'', f'{TID}/sub/empty/': b'', f'{TID}/a.dat': big, f'{TID}/sub/ü.dat': b'', f'{TID}.device/': b'', f'{TID}.device/d': b'dev'})
        self.assertEqual(self.check(z), ['0', '3', str(len(big) + 3), '1', '', ''])
        self.assertFalse([p for p in self.saves.iterdir() if p.name.startswith('.')])

    def test_import_and_back(self):   # an emulator's zip replaces the save; the one replaced is a zip that brings it back
        (self.save / 'old').write_bytes(b'old')
        for comp in (zipfile.ZIP_STORED, zipfile.ZIP_DEFLATED):
            with self.subTest(comp):
                new = {'new0': b'n' * 100000, 'sub/new1': b''}
                self.zip('emu.zip', {f'{TID}/{k}': v for k, v in new.items()}, comp)
                r = self.import_('emu.zip'); self.assertEqual((r['result'], r['files']), ('ok', '2')); self.assertEqual(self.tree(self.save), new)
                self.assertRegex(r['backup'], r'^My_Game_II_.*-before-import(-\d+)?\.zip$')
                self.assertEqual(self.import_(r['backup'])['result'], 'ok'); self.assertEqual(self.tree(self.save), {'old': b'old'})
        self.assertFalse(list(self.t.glob('save*.import')))

    def test_delete(self):   # both saves are empty after it, and the backup brings them back; with no save nothing happens
        (self.save / 'sub').mkdir(); (self.save / 'sub/a').write_bytes(b'a'); d = self.t / 'save_device'; d.mkdir(); (d / 'd').write_bytes(b'd')
        def delete(): (self.saves / 'delete.txt').write_text('delete\nrequest=t\n'); self.run_('start'); return dict(ln.split('=', 1) for ln in (self.saves / 'result.txt').read_text().splitlines())
        r = delete(); self.assertEqual(r['result'], 'ok', r); self.assertRegex(r['backup'], '-before-delete.zip$'); self.assertEqual((self.save.is_dir(), self.tree(self.save), self.tree(d)), (True, {}, {}))
        self.assertEqual(delete()['result'], 'error'); self.assertFalse((self.saves / 'delete.txt').exists())
        self.assertEqual(self.import_(r['backup'])['result'], 'ok'); self.assertEqual((self.tree(self.save), self.tree(d)), ({'sub/a': b'a'}, {'d': b'd'}))

    def test_folder_of_an_earlier_version(self):
        (self.saves / '20261217-082134').mkdir(); (self.saves / '20261217-082134/x').write_bytes(b'x')
        self.assertEqual(self.import_('20261217-082134')['result'], 'ok'); self.assertEqual(self.tree(self.save), {'x': b'x'})

    def test_which_folder_is_the_save(self):
        other = '0100000000AB0000'
        for name, files, want in (('nested', {f'user/0001/{TID.lower()}/a': b'1', f'user/0001/{other}/a': b'2'}, {'a': b'1'}), ('named', {'My save/a': b'1', 'My save/b/c': b'2'}, {'a': b'1', 'b/c': b'2'}),
                                  ('loose', {'a': b'1', 'b/c': b'2', '.nx_save_meta.bin': b'm', '__MACOSX/x': b'm'}, {'a': b'1', 'b/c': b'2'}), ('other', {f'{other}/a': b'3'}, {'a': b'3'}), ('back', {'My save\\a': b'1'}, {'a': b'1'})):
            with self.subTest(name):
                r = self.import_(self.zip(name + '.zip', files).name); self.assertEqual(r['result'], 'ok', r); self.assertEqual(self.tree(self.save), want); self.assertEqual(r.get('other'), other if name == 'other' else None)
        shutil.rmtree(self.save); (self.save / 'Data').mkdir(parents=True); (self.save / 'Data/s').write_bytes(b'0')   # the save itself is one folder: it stays
        self.import_(self.zip('own.zip', {'Data/s': b'1'}).name); self.assertEqual(self.tree(self.save), {'Data/s': b'1'})

    def test_refused_and_nothing_changes(self):
        (self.save / 'old').write_bytes(b'old'); good = self.zip('good.zip', {f'{TID}/a': os.urandom(5000)}).read_bytes()
        flip = bytearray(good); flip[2000] ^= 255; (self.saves / 'crc.zip').write_bytes(flip); (self.saves / 'cut.zip').write_bytes(good[:3000]); (self.saves / 'text.zip').write_bytes(b'x' * 500); (self.saves / 'nil.zip').write_bytes(b'')
        self.zip('up.zip', {'../../evil': b'x'}); self.zip('abs.zip', {'/evil': b'x'}); self.zip('empty.zip', {f'{TID}/': b''}); self.zip('two.zip', {'0100000000AB0000/a': b'1', '0100000000AC0000/a': b'1'})
        self.zip('case.zip', {f'u1/{TID}/a': b'1', f'u2/{TID}/a': b'2'})
        for n in ('crc.zip', 'cut.zip', 'text.zip', 'nil.zip', 'up.zip', 'abs.zip', 'empty.zip', 'two.zip', 'case.zip', 'gone.zip', '../save', '.hidden.zip'):
            with self.subTest(n): self.assertEqual(self.import_(n)['result'], 'error'); self.assertEqual(self.tree(self.save), {'old': b'old'}); self.assertFalse((self.t / 'save.import').exists())

    def test_check_all_finds_damaged_contents(self):   # what the menu says about a picked file, before anything closes; nothing is written
        p = self.zip('good.zip', {f'{TID}/a': os.urandom(5000), f'{TID}.device/b': b'b' * 90000, 'note.txt': b'n'}); before = sorted(self.t.rglob('*'))
        self.assertEqual(self.run_('all', p).rstrip('\n'), '0|2|95000|1||')
        flip = bytearray(p.read_bytes()); flip[2000] ^= 255; p.write_bytes(flip)
        self.assertEqual(self.check(p)[0], '0'); self.assertTrue(self.run_('all', p).rstrip('\n').endswith('|it is damaged')); self.assertEqual(sorted(self.t.rglob('*')), before)

    def test_names_and_list(self):
        (self.save / 'a').write_bytes(b'a')
        for label, want in (('HARVESTELLA', 'HARVESTELLA'), ('  A/B: "C" - D? ', 'A_B_C_-_D'), ('Pokémon', 'Pokémon'), ('', 'Save'), ('x' * 200, None)):
            with self.subTest(label):
                for p in self.saves.glob('*'): p.unlink()
                (self.saves / 'export.txt').write_text('export\n'); self.run_('start', label=label)
                name, short, files = self.run_('list', label=label).strip().split('|')
                self.assertRegex(short, r'^\d{4}(_\d\d){5}\.zip$'); self.assertEqual(files, '1')
                if want: self.assertEqual(name, f'{want}_{short}')
                self.assertLess(len(name), 90)

    def test_dex_is_the_source(self):   # devtools/make_save_picker.py was run after the last change to the class
        src = (A / 'java/org/nx2a/SavePicker.java').read_bytes().replace(b'\r\n', b'\n')
        self.assertEqual((A / 'save_picker.dex.sha256').read_text().strip(), hashlib.sha256(src).hexdigest()); self.assertEqual((A / 'save_picker.dex').read_bytes()[:4], b'dex\n')


if __name__ == '__main__': unittest.main()
