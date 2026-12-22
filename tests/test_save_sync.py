"""The sync folder on the PC: save_sync_android.c over the real save manager and zip code; Android's folder is a plain one. Two devices share it."""
import os, shutil, subprocess, sys, tempfile, unittest, zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
A = ROOT / 'nxnative/dm/android'
TID = '0123456789ABCDEF'
FILE = f'Game_{TID}.zip'
MAIN = r'''
#include "dm.h"
#include "save_sync_android.h"
#include "saves_android.h"
#include "save_picker_android.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
static unsigned long long commits; unsigned long long dm_fs_commit_count(void) { return commits; }
static int copy(const char *a, const char *b, long max) { FILE *i = fopen(a, "rb"), *o = i ? fopen(b, "wb") : NULL; if (!o) return -1; int c; while (max-- && (c = getc(i)) != EOF) putc(c, o); fclose(i); fclose(o); return 0; }
static const char *file(void) { static char p[900]; snprintf(p, sizeof p, "%s/Game_%016llX.zip", getenv("FOLDER"), DM_GAME_PROGRAM_ID); return p; }
static int fail(void) { const char *e = getenv("FAIL"); return e ? atoi(e) : 0; }
int dm_save_tree_pull(ANativeActivity *a, const char *t, const char *p) { if (fail()) return fail(); return access(file(), F_OK) ? 0 : copy(file(), p, -1) ? -1 : 1; }
int dm_save_tree_push(ANativeActivity *a, const char *t, const char *p, const char *n) { if (fail()) return fail(); if (getenv("CUT")) { copy(p, file(), 60); _exit(0); } return copy(p, file(), -1); }
void dm_save_tree_release(ANativeActivity *a, const char *t) { printf("released %s\n", t); }
int main(int c, char **v) {   // <files root> <actions>...: a session of the app; "save=x" the game saves x; "leave"; "set", "use", "off" in the menu
    dm_saves_game_name("Game"); dm_saves_start(v[1]); dm_sync_start(NULL);
    for (int i = 2; i < c; i++) {
        if (!strncmp(v[i], "save=", 5)) { char p[900]; snprintf(p, sizeof p, "%s/s", getenv("DM_SAVE")); FILE *f = fopen(p, "w"); fputs(v[i] + 5, f); fclose(f); commits++; }
        else if (!strcmp(v[i], "leave")) dm_sync_now(1);
        else if (!strcmp(v[i], "wait")) sleep(6);
        else if (!strncmp(v[i], "set=", 4)) { dm_sync_set(v[i] + 4); dm_sync_now(1); }
        else if (!strcmp(v[i], "use")) { copy(file(), dm_saves_picked(), -1); if (dm_sync_use("content://x/tree/primary%3ADownload%2Ftmp")) return 1; }
        else if (!strcmp(v[i], "off")) dm_sync_off();
    }
    char l[128]; dm_sync_label(l, sizeof l); printf("%d|%d|%s\n", dm_sync_on(), dm_sync_state(), l); return 0;
}
'''


class SaveSync(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if sys.platform == 'win32': raise unittest.SkipTest('the save manager needs a POSIX C library')
        cc = shutil.which('cc') or shutil.which('clang')
        if not cc: raise unittest.SkipTest('a C compiler is needed')
        cls.build = Path(tempfile.mkdtemp(prefix='nx2a_test_sync_')); b = cls.build
        (b / 'dm.h').write_text(f'#pragma once\n#include <stdint.h>\n#include <stdio.h>\n#define DM_GAME_PROGRAM_ID 0x{TID}ull\n#define LOG(...) (fprintf(stderr, __VA_ARGS__), fputc(10, stderr))\n')
        (b / 'android').mkdir(); (b / 'android/native_activity.h').write_text('#pragma once\ntypedef struct ANativeActivity ANativeActivity;\n')
        if sys.platform != 'darwin':
            (b / 'sys').mkdir()
            (b / 'sys/clonefile.h').write_text('#include <stdio.h>\n#define RENAME_SWAP 2\n'
                'static int renamex_np(const char *a, const char *z, unsigned f) { char t[2000]; (void)f; snprintf(t, sizeof t, "%s.swp", z); return rename(z, t) || rename(a, z) || rename(t, a); }\n')
        (b / 'main.c').write_text(MAIN)
        r = subprocess.run([cc, '-D_GNU_SOURCE', '-D_DARWIN_C_SOURCE', '-w', '-fsanitize=address,undefined', '-g', f'-I{b}', f'-I{A}', str(b / 'main.c'),
                            *(str(A / n) for n in ('saves_android.c', 'save_sync_android.c', 'zip_android.c')), '-lz', '-lpthread', '-o', str(b / 't')], capture_output=True, text=True)
        if r.returncode and 'zlib.h' in r.stderr: raise unittest.SkipTest('zlib is needed')
        assert not r.returncode, r.stderr

    @classmethod
    def tearDownClass(cls): shutil.rmtree(cls.build, ignore_errors=True)

    def setUp(self):
        self.t = Path(tempfile.mkdtemp(prefix='nx2a_test_sync_')); self.addCleanup(shutil.rmtree, self.t, True)
        self.folder = self.t / 'shared'; self.folder.mkdir()
        for d in 'ab': (self.t / d / 'save').mkdir(parents=True)

    def run_(self, dev, *a, **env):
        r = subprocess.run([str(self.build / 't'), str(self.t / dev), *a], capture_output=True, text=True, env={**os.environ, 'DM_SAVE': str(self.t / dev / 'save'), 'FOLDER': str(self.folder), **env})
        self.assertEqual(r.returncode, 0, r.stderr); self.log = r.stderr; return r.stdout

    def has(self, dev): p = self.t / dev / 'save/s'; return p.read_text() if p.exists() else None

    def shared(self):
        with zipfile.ZipFile(self.folder / FILE) as z: self.assertIsNone(z.testzip()); return z.read(f'{TID}/s').decode()

    def kept(self, dev, what):
        out = []
        for p in sorted((self.t / dev / 'saves').glob(f'*{what}*.zip')):
            with zipfile.ZipFile(p) as z: out.append(z.read(f'{TID}/s').decode())
        return out

    SET = 'set=content://x/tree/primary%3ADownload%2Ftmp'

    def both(self):   # both devices on the folder, both with the save "1"
        self.run_('a', 'save=1', self.SET); self.run_('b', 'use'); self.run_('b'); self.assertEqual((self.has('b'), self.shared()), ('1', '1'))

    def test_two_devices_take_turns(self):
        self.assertEqual(self.run_('a', 'save=1', self.SET).splitlines()[-1], '1|0|Download/tmp')
        self.run_('b', 'save=old', 'use'); self.run_('b'); self.assertEqual((self.has('b'), self.kept('b', '-before-import')), ('1', ['old']))
        self.run_('b', 'save=2', 'leave'); self.assertEqual(self.shared(), '2')
        self.run_('a'); self.assertEqual((self.has('a'), self.kept('a', '-before-sync')), ('2', ['1']))
        self.run_('a', 'save=3', 'leave'); self.run_('b'); self.assertEqual(self.has('b'), '3')

    def test_the_save_follows_the_game(self):   # nobody left the game: the commit alone
        self.both(); self.run_('a', 'save=2', 'wait'); self.assertEqual(self.shared(), '2')

    def test_a_session_that_ended_before_its_copy(self):   # only this device's save is newer: it goes to the folder
        self.both(); self.run_('a', 'save=2'); self.assertEqual(self.shared(), '1'); self.run_('a'); self.assertEqual((self.shared(), self.has('a')), ('2', '2'))

    def test_both_played_nothing_is_lost(self):
        self.both(); self.run_('a', 'save=A'); self.run_('b', 'save=B', 'leave'); self.run_('a')
        self.assertEqual((self.has('a'), self.shared(), self.kept('a', '-before-sync')), ('B', 'B', ['A']))

    def test_another_device_saved_during_the_session(self):   # not written over; loaded at the next start
        self.both(); shutil.copy(self.folder / FILE, self.t / 'old.zip'); self.run_('b', 'save=B', 'leave'); new = (self.folder / FILE).read_bytes()
        shutil.copy(self.t / 'old.zip', self.folder / FILE); env = {'FAIL': '-1'}
        self.run_('a', 'save=A', 'leave', **env); (self.folder / FILE).write_bytes(new)
        self.run_('a'); self.assertEqual((self.shared(), self.has('a'), self.kept('a', '-before-sync')), ('B', 'B', ['A']))

    def test_keep_mine_keeps_the_folders(self):
        self.run_('a', 'save=1', self.SET); self.run_('b', 'save=mine', self.SET); self.assertEqual((self.shared(), self.kept('b', '-from-folder')), ('mine', ['1']))

    def test_an_import_goes_to_the_folder(self):
        self.both(); s = self.t / 'a/saves'
        with zipfile.ZipFile(s / 'x.zip', 'w') as z: z.writestr(f'{TID}/s', 'imported')
        (s / 'import.txt').write_text('x.zip\n'); self.run_('a'); self.assertEqual((self.has('a'), self.shared()), ('imported', 'imported'))

    def test_a_deleted_save_does_not_come_back(self):
        self.both(); (self.t / 'a/saves/delete.txt').write_text('delete\n'); self.run_('a'); self.assertEqual((self.has('a'), self.shared()), (None, '1'))
        self.run_('a', 'leave'); self.assertEqual((self.has('a'), self.shared()), (None, '1')); self.run_('a', 'save=new', 'leave'); self.assertEqual(self.shared(), 'new')

    def test_damaged_or_out_of_reach(self):
        self.both(); f = self.folder / FILE; good = f.read_bytes(); f.write_bytes(good[:60])   # half transferred by a sync app
        self.assertEqual(self.run_('a', 'save=2', 'leave').splitlines()[-1].split('|')[1], '3'); self.assertEqual((self.has('a'), f.read_bytes()), ('2', good[:60]))
        f.write_bytes(good); self.assertEqual(self.run_('a', 'leave', FAIL='-2').splitlines()[-1].split('|')[1], '2'); self.assertEqual(self.has('a'), '2')
        self.run_('a'); self.assertEqual(self.shared(), '2')

    def test_the_apps_own_unfinished_file(self):
        self.both(); self.run_('a', 'save=2', 'leave', CUT='1'); self.assertEqual((self.folder / FILE).stat().st_size, 60); self.run_('a'); self.assertEqual((self.shared(), self.has('a')), ('2', '2'))

    def test_a_failed_import_of_the_folders_save(self):   # it is tried again, not written over
        self.run_('a', 'save=1', self.SET); self.run_('b', 'save=old', 'use'); (self.t / 'b/saves/.picked.zip').unlink(); self.run_('b'); self.assertEqual((self.shared(), self.has('b'), self.kept('b', '-before-sync')), ('1', '1', ['old']))

    def test_off(self):
        self.both(); out = self.run_('a', 'off', 'save=2', 'leave'); self.assertIn('released content://x', out); self.assertEqual(out.splitlines()[-1], '0|0|'); self.assertEqual(self.shared(), '1'); self.run_('a'); self.assertEqual(self.has('a'), '2')


if __name__ == '__main__': unittest.main()
