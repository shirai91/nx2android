"""The sync folder on the PC: save_sync_android.c over the real save manager and zip code; Android's folder is a plain one, with the save's loose files. Two devices share it."""
import os, shutil, subprocess, sys, tempfile, time, unittest, zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
A = ROOT / 'nxnative/dm/android'
TID = '0123456789ABCDEF'
MAIN = r'''
#include "dm.h"
#include "save_sync_android.h"
#include "saves_android.h"
#include "save_picker_android.h"
#include "zip_android.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
static unsigned long long commits; unsigned long long dm_fs_commit_count(void) { return commits; }
static const char *file(void) { static char p[900]; snprintf(p, sizeof p, "%s/%016llX/s", getenv("FOLDER"), DM_GAME_PROGRAM_ID); return p; }
static int pack(const char *to) {   // SavePicker.java pull: <title ID>/ as a .zip
    char tmp[900]; snprintf(tmp, sizeof tmp, "%s.partial", file()); if (!access(tmp, F_OK)) return -3;
    if (access(file(), F_OK)) return 0;
    dm_zipw w; char n[40]; int r = dm_zipw_open(&w, to); snprintf(n, sizeof n, "%016llX/", DM_GAME_PROGRAM_ID);
    if (!r) r = dm_zipw_add(&w, n, NULL);
    strcat(n, "s"); if (!r) r = dm_zipw_add(&w, n, file());
    return dm_zipw_close(&w, !r) || r ? -1 : 1;
}
static int unpack(const char *from) {   // push: the .zip as <title ID>/
    char d[900]; snprintf(d, sizeof d, "%s/%016llX", getenv("FOLDER"), DM_GAME_PROGRAM_ID); mkdir(d, 0770);
    dm_zip z; if (dm_zip_open(&z, from)) return -1;
    int r = 0; for (int i = 0; i < z.n && !r; i++) if (z.e[i].name[strlen(z.e[i].name) - 1] == 's') { unlink(file()); r = dm_zip_extract(&z, i, file()); }
    dm_zip_close(&z); if (getenv("CUT")) { truncate(file(), 1); _exit(0); }   // the app ended while it wrote
    return r;
}
static int fail(void) { const char *e = getenv("FAIL"); return e ? atoi(e) : 0; }
static void hang(const char *e) { const char *h = getenv(e); if (h) { usleep(1000 * atoi(h)); unsetenv(e); } }   // one answer that takes so many milliseconds
int dm_save_tree_pull(ANativeActivity *a, const char *t, const char *p) { hang("SLOW_READ"); if (fail()) return fail(); return pack(p); }
int dm_save_tree_push(ANativeActivity *a, const char *t, const char *p) { hang("SLOW_WRITE"); return fail() ? fail() : unpack(p); }
void dm_save_tree_release(ANativeActivity *a, const char *t) { printf("released %s\n", t); }
int main(int c, char **v) {   // <files root> <actions>...: a session of the app; "save=x" the game saves x; "leave"; "set", "use", "off" in the menu
    dm_saves_game_name("Game"); dm_saves_start(v[1]); dm_sync_start(NULL);
    for (int i = 2; i < c; i++) {
        if (!strncmp(v[i], "save=", 5)) { char p[900]; snprintf(p, sizeof p, "%s/s", getenv("DM_SAVE")); FILE *f = fopen(p, "w"); fputs(v[i] + 5, f); fclose(f); commits++; }
        else if (!strcmp(v[i], "leave")) dm_sync_now(1);
        else if (!strcmp(v[i], "wait")) sleep(6);
        else if (!strncmp(v[i], "set=", 4)) { dm_sync_set(v[i] + 4); dm_sync_now(1); }
        else if (!strcmp(v[i], "use")) { pack(dm_saves_picked()); if (dm_sync_use("content://x/tree/primary%3ADownload%2Ftmp")) return 1; }
        else if (!strcmp(v[i], "off")) dm_sync_off();
        else if (!strncmp(v[i], "ms=", 3)) usleep(1000 * atoi(v[i] + 3));
        else if (!strcmp(v[i], "state")) printf("%d\n", dm_sync_state());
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
        r = subprocess.run([cc, '-D_GNU_SOURCE', '-DREACH_S=1', '-D_DARWIN_C_SOURCE', '-w', '-fsanitize=address,undefined', '-g', f'-I{b}', f'-I{A}', str(b / 'main.c'),
                            *(str(A / n) for n in ('saves_android.c', 'save_sync_android.c', 'zip_android.c')), '-lz', '-lpthread', '-o', str(b / 't')], capture_output=True, text=True)
        if r.returncode and 'zlib.h' in r.stderr: raise unittest.SkipTest('zlib is needed')
        assert not r.returncode, r.stderr

    @classmethod
    def tearDownClass(cls): shutil.rmtree(cls.build, ignore_errors=True)

    def setUp(self):
        self.t = Path(tempfile.mkdtemp(prefix='nx2a_test_sync_')); self.addCleanup(shutil.rmtree, self.t, True)
        self.folder = self.t / 'shared'; self.folder.mkdir(); self.file = self.folder / TID / 's'
        for d in 'ab': (self.t / d / 'save').mkdir(parents=True)

    def run_(self, dev, *a, **env):
        r = subprocess.run([str(self.build / 't'), str(self.t / dev), *a], capture_output=True, text=True, env={**os.environ, 'DM_SAVE': str(self.t / dev / 'save'), 'FOLDER': str(self.folder), **env})
        self.assertEqual(r.returncode, 0, r.stderr); self.log = r.stderr; return r.stdout

    def has(self, dev): p = self.t / dev / 'save/s'; return p.read_text() if p.exists() else None

    def shared(self):   # nothing but the title ID's folder, and no .zip
        self.assertEqual([p.name for p in self.folder.iterdir()], [TID]); return self.file.read_text()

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
        self.both(); self.run_('b', 'save=B', 'leave'); self.file.write_text('1'); self.run_('a', 'save=A', 'leave', FAIL='-1'); self.file.write_text('B')
        self.run_('a'); self.assertEqual((self.shared(), self.has('a'), self.kept('a', '-before-sync')), ('B', 'B', ['A']))

    def test_an_emulators_folder(self):   # its save is loaded, and what it plays on comes back; the title ID's folder is all it needs
        self.file.parent.mkdir(); self.file.write_text('pc'); self.run_('a', 'save=old', 'use'); self.run_('a'); self.assertEqual((self.has('a'), self.kept('a', '-before-import')), ('pc', ['old']))
        self.run_('a', 'save=phone', 'leave'); self.assertEqual(self.shared(), 'phone'); self.file.write_text('pc 2'); self.run_('a'); self.assertEqual((self.has('a'), self.kept('a', '-before-sync')), ('pc 2', ['phone']))

    def test_keep_mine_keeps_the_folders(self):
        self.run_('a', 'save=1', self.SET); self.run_('b', 'save=mine', self.SET); self.assertEqual((self.shared(), self.kept('b', '-from-folder')), ('mine', ['1']))

    def test_an_import_goes_to_the_folder(self):
        self.both(); s = self.t / 'a/saves'
        with zipfile.ZipFile(s / 'x.zip', 'w') as z: z.writestr(f'{TID}/s', 'imported')
        (s / 'import.txt').write_text('x.zip\n'); self.run_('a'); self.assertEqual((self.has('a'), self.shared()), ('imported', 'imported'))

    def test_a_deleted_save_does_not_come_back(self):
        self.both(); (self.t / 'a/saves/delete.txt').write_text('delete\n'); self.run_('a'); self.assertEqual((self.has('a'), self.shared()), (None, '1'))
        self.run_('a', 'leave'); self.assertEqual((self.has('a'), self.shared()), (None, '1')); self.run_('a', 'save=new', 'leave'); self.assertEqual(self.shared(), 'new')

    def newer_then_deleted(self):   # b wrote "2", which a has not loaded; a's save is deleted in the menu
        self.both(); self.run_('b', 'save=2', 'leave'); (self.t / 'a/saves/delete.txt').write_text('delete\n')

    def test_a_deletion_keeps_the_folders_newer_save(self):
        self.newer_then_deleted(); self.run_('a'); self.assertEqual((self.has('a'), self.shared(), self.kept('a', '-from-folder')), (None, '2', ['2']))
        self.run_('a', 'save=new', 'leave'); self.assertEqual((self.shared(), self.kept('a', '-from-folder'), self.kept('a', '-before-delete')), ('new', ['2'], ['1']))

    def no_copies(self, dev):   # the .zips cannot be renamed into saves/ (a folder of the backup's name is in the way, whatever second it is)
        import datetime
        now = datetime.datetime.now()
        for i in range(30): (self.t / dev / 'saves' / f'Game_{now + datetime.timedelta(seconds=i):%Y_%m_%d_%H_%M_%S}-from-folder.zip/x').mkdir(parents=True)

    def test_a_deletion_without_room_for_the_copy(self):   # the newer save is not counted as known, so the new game does not go over it
        self.newer_then_deleted(); self.no_copies('a'); self.assertEqual(self.run_('a', 'state', 'save=new', 'leave').splitlines(), ['1', '1|4|Download/tmp']); self.assertEqual(self.shared(), '2')

    def test_keep_mine_without_room_for_the_copy(self):
        self.run_('a', 'save=1', self.SET); (self.t / 'b/saves').mkdir(); self.no_copies('b')
        self.assertEqual(self.run_('b', 'save=mine', self.SET).splitlines()[-1].split('|')[1], '1'); self.assertEqual(self.shared(), '1')

    def test_a_folder_that_does_not_answer(self):   # the game starts with its own save; the late copy is not used, and the menu is not held
        self.both(); self.run_('b', 'save=2', 'leave'); t = time.monotonic()
        out = self.run_('a', 'state', 'off', SLOW_READ='20000'); self.assertLess(time.monotonic() - t, 6); self.assertEqual((out.splitlines()[0], self.has('a')), ('1', '1')); self.assertIn('no answer in 1 s', self.log)
        self.assertEqual(self.run_('a', self.SET.replace('set=', 'x='), 'state').splitlines()[0], '0')   # off

    def test_a_late_copy_is_not_used(self):   # and while it is on its way nothing else asks the folder
        self.both(); self.run_('b', 'save=2', 'leave')
        out = self.run_('a', 'save=A', 'leave', 'state', 'ms=1500', 'leave', 'state', SLOW_READ='2000').splitlines()
        self.assertEqual((out[:2], self.has('a'), self.shared()), (['1', '4'], 'A', '2')); self.assertIn('answered after', self.log); self.assertEqual(list((self.t / 'a/saves').glob('.sync-*')), [])
        self.run_('a'); self.assertEqual((self.has('a'), self.kept('a', '-before-sync')), ('2', ['A']))

    def test_a_late_write_is_the_apps_own(self):   # it did arrive: not another device's save at the next one
        self.both(); self.run_('a', 'save=2', 'leave', 'ms=1500', 'save=3', SLOW_WRITE='2000'); self.assertEqual(self.shared(), '2')
        self.run_('a'); self.assertEqual((self.shared(), self.has('a'), self.kept('a', '-before-sync')), ('3', '3', []))

    def test_half_transferred_or_out_of_reach(self):
        self.both(); self.file.write_text('2 of an'); part = self.file.with_name('s.partial'); part.write_text('')   # a sync app is still writing there
        self.assertEqual(self.run_('a', 'save=2', 'leave').splitlines()[-1].split('|')[1], '3'); self.assertEqual((self.has('a'), self.file.read_text()), ('2', '2 of an'))
        self.assertEqual(self.run_('a', self.SET).splitlines()[-1].split('|')[1], '3'); self.assertEqual(self.file.read_text(), '2 of an')   # nor with this device's save chosen: no copy could be made
        part.unlink(); self.file.write_text('1'); self.assertEqual(self.run_('a', 'leave', FAIL='-2').splitlines()[-1].split('|')[1], '2'); self.assertEqual(self.has('a'), '2')
        self.run_('a'); self.assertEqual(self.shared(), '2')

    def test_the_apps_own_unfinished_save(self):   # written again, not loaded; kept, because it could be another device's
        self.both(); self.run_('a', 'save=22', 'leave', CUT='1'); self.assertEqual(self.shared(), '2'); self.run_('a')
        self.assertEqual((self.shared(), self.has('a'), self.kept('a', '-from-folder'), self.kept('a', '-before-sync')), ('22', '22', ['2'], []))
        self.file.write_text('b'); self.run_('a'); self.assertEqual(self.has('a'), 'b')   # and that is over: another device's save is loaded again

    def test_a_failed_import_of_the_folders_save(self):   # it is tried again, not written over
        self.run_('a', 'save=1', self.SET); self.run_('b', 'save=old', 'use'); (self.t / 'b/saves/.picked.zip').unlink(); self.run_('b'); self.assertEqual((self.shared(), self.has('b'), self.kept('b', '-before-sync')), ('1', '1', ['old']))

    def test_off(self):
        self.both(); out = self.run_('a', 'off', 'save=2', 'leave'); self.assertIn('released content://x', out); self.assertEqual(out.splitlines()[-1], '0|0|'); self.assertEqual(self.shared(), '1'); self.run_('a'); self.assertEqual(self.has('a'), '2')


if __name__ == '__main__': unittest.main()
