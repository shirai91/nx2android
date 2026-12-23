# porter/install.py without a device: a RomFS read from a folder outside the app's files folder (--romfs-at). The device is made up: a dict of its files and the shell's
# answers (python -m unittest discover tests).
import hashlib, json, os, shlex, shutil, struct, subprocess, sys, tempfile, threading, unittest, zipfile
from pathlib import Path
from unittest import mock

REPO = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(REPO))
os.environ.setdefault('NX2A_HOME', tempfile.mkdtemp(prefix='nx2a_test_home_'))
from porter import cli, datapack, install   # noqa: E402
from porter import adb as adb_mod          # noqa: E402
from porter.adb import Adb, AdbError        # noqa: E402
from porter.upstream import BuildError, PROG   # noqa: E402

PKG = 'org.nx2a.test'
FILES = datapack.files_folder(PKG)
DUMP = '/sdcard/Games/Test/romfs'
ROM = {'Data/a.bin': 20, 'Data/sub/b.bin': 7, 'c.bin': 5}


class Device(Adb):
    """A made-up device: files {absolute path: size}, the text of the few files the installer reads, All files access as the appop says, and every step in ops.
    A file's content is the pack's (size times b'x') unless md5 {absolute path: MD5} says otherwise; md5=False: md5sum gives nothing. installed: the app is on the
    device already; requests: its manifest asks for the access"""
    def __init__(self, files=(), text=None, sdk=34, access='default', grants=True, free=1 << 40, md5=None, installed=False, requests=True):
        super().__init__('adb'); self.serial = 'dev'
        self.fs, self.text, self.sdk_, self.access, self.grants, self.free, self.ops = dict(files), dict(text or {}), sdk, access, grants, free, []
        self.md5, self.installed_, self.requests = md5 if md5 is not None else {}, installed, requests
    def pick(self): return 'dev'
    def sd_volume(self): return '/storage/ABCD-1234'
    gone = None   # a card taken out: its /storage/<id>, which Android removes while it is not mounted
    def is_dir(self, path): return not (self.gone and (path + '/').startswith(self.gone + '/'))
    def prop(self, name): return str(self.sdk_) if name == 'ro.build.version.sdk' else 'Test'
    def gpu(self): return 'Qualcomm, Adreno (TM) 830'
    def free_bytes(self, path='/sdcard'): return self.free
    def same_volume(self, a, b): return True
    def read_text(self, path): return self.text.get(path, '')
    def remote_sizes(self, rdir): p = rdir.rstrip('/') + '/'; return {k[len(p):]: v for k, v in self.fs.items() if k.startswith(p)}
    def install(self, apk, package, replace_signer=False): self.ops.append(('install', package)); self.installed_ = True
    def installed(self, package): return self.installed_
    def requests_permission(self, package, perm): return self.requests
    def remote_md5(self, rdir, rels):
        self.ops.append(('md5', rdir, len(rels)))
        if self.md5 is False: return {}
        return {r: self.md5.get(f'{rdir}/{r}') or hashlib.md5(b'x' * self.fs[f'{rdir}/{r}']).hexdigest() for r in rels if f'{rdir}/{r}' in self.fs}
    def prepare_app_files(self, package): return False
    def push_tree(self, local, remote, skip=(), exclude=(), have=None, place=None, **kw):   # what the real one pushes: every file but skip's and exclude's folders
        local, n = Path(local), 0
        for p in sorted(local.rglob('*')):
            rel = p.relative_to(local).as_posix()
            if p.is_file() and rel not in skip and rel.split('/')[0] not in exclude:
                rel = place(rel) if place else rel
                self.fs[f'{remote}/{rel}'] = p.stat().st_size; n += 1
                if self.md5: self.md5.pop(f'{remote}/{rel}', None)   # the pack's content now
                if rel.endswith('.txt'): self.text[f'{remote}/{rel}'] = p.read_text(encoding='utf-8')
        self.ops.append(('push_tree', remote, n))
    def push_file(self, local, dst, **kw):
        self.fs[dst] = Path(local).stat().st_size; self.ops.append(('push_file', dst))
        if dst.endswith('.txt'): self.text[dst] = Path(local).read_text(encoding='utf-8')
    def shell(self, script, **kw):
        self.ops.append(('shell', script))
        if script.startswith('appops get'): return 'No operations.\nDefault mode: default\n' if self.access == 'default' else f'Uid mode: MANAGE_EXTERNAL_STORAGE: {self.access}\n'
        if script.startswith('appops set') and self.grants: self.access = 'allow'
        if script.startswith('pm grant') and self.grants: self.access = 'granted'
        if script.startswith('dumpsys package'): return '      android.permission.READ_EXTERNAL_STORAGE: granted=true\n' if self.access == 'granted' else ''
        if script.startswith('find ') and script.endswith(' -maxdepth 1 -type f -delete'): d = shlex.split(script)[1]; self.fs = {k: v for k, v in self.fs.items() if k.rpartition('/')[0] != d}
        if script.startswith('rm -rf '): d = shlex.split(script)[2] + '/'; self.fs = {k: v for k, v in self.fs.items() if not k.startswith(d)}
        if script.startswith('cd ') and ' && rm -f ' in script: w = shlex.split(script); d = w[1]; [self.fs.pop(f'{d}/{r}', None) for r in w[5:]]
        return ''
    def step(self, kind, what=''):   # the index of the first op of that kind whose text holds what (-1: none)
        return next((i for i, o in enumerate(self.ops) if o[0] == kind and what in ' '.join(map(str, o[1:]))), -1)


def apk_file(path, access=True):   # an APK whose manifest's string pool holds the permission (as mkapk.py writes it, UTF-16) or not
    with zipfile.ZipFile(path, 'w') as z: z.writestr('AndroidManifest.xml', b'\x03\x00\x08\x00' + (install.ACCESS.encode('utf-16-le') if access else b'android.permission.VIBRATE'))
    return path


def axml_elements(b):   # [(tag, {attribute: value})] of a binary AndroidManifest.xml, in document order (strings and ints; booleans as True / False)
    pos, strs, out = 8, [], []
    while pos < len(b):
        t, _, size = struct.unpack_from('<HHI', b, pos)
        if t == 0x0001:   # the string pool, UTF-16
            n, _, _, start, _ = struct.unpack_from('<IIIII', b, pos + 8)
            for o in struct.unpack_from(f'<{n}I', b, pos + 28):
                p = pos + start + o; ln = struct.unpack_from('<H', b, p)[0]; strs.append(b[p + 2:p + 2 + 2 * ln].decode('utf-16-le'))
        elif t == 0x0102:   # a start element: its attributes after the 20-byte extension
            name, cnt = struct.unpack_from('<I', b, pos + 20)[0], struct.unpack_from('<H', b, pos + 28)[0]; attrs = {}
            for k in range(cnt):
                _, an, _, _, _, dt, data = struct.unpack_from('<IIIHBBI', b, pos + 36 + 20 * k)
                attrs[strs[an]] = strs[data] if dt == 0x03 else bool(data) if dt == 0x12 else data
            out.append((strs[name], attrs))
        pos += size
    return out


class RomfsAt(unittest.TestCase):
    def setUp(self):
        self.t = Path(tempfile.mkdtemp(prefix='nx2a_test_install_')); self.real, PROG.mode = install.Adb, 'off'
        d = self.data = self.t / 'Test-data'
        for rel, n in [*((f'RomFS/{r}', n) for r, n in ROM.items()), ('mods/main', 10), ('shaders.dmsv', 4)]: (d / rel).parent.mkdir(parents=True, exist_ok=True); (d / rel).write_bytes(b'x' * n)
        (d / 'env.txt').write_text('# porter\nDM_LANG=en-US\n', encoding='utf-8')
        self.bytes = sum(p.stat().st_size for p in d.rglob('*') if p.is_file())
        (d / datapack.MANIFEST).write_text(json.dumps(dict(title_id='0100000000AAA000', name='Test Game', package=PKG, version='v65536', display='1.1.0', requires=[], bytes=self.bytes)))
        self.apk = apk_file(self.t / 'Test.apk')

    def tearDown(self): install.Adb = self.real; shutil.rmtree(self.t, ignore_errors=True)

    def run_on(self, dev, **kw):
        install.Adb = lambda exe, serial=None, log=print: dev
        install.install(self.apk, self.data, 'adb', **kw)
        return dev

    def test_target(self):   # absolute folders in shared storage; app (or the files folder's own RomFS) for the files folder; folders the app cannot read refused at once
        self.assertEqual(install.romfs_target('/sdcard/Games/Pokopia/romfs/'), '/sdcard/Games/Pokopia/romfs')
        self.assertEqual(install.romfs_target('/storage/1234-ABCD/nx2a/x/../RomFS'), '/storage/1234-ABCD/nx2a/RomFS')
        for none in (None, 'app', f'{FILES}/RomFS', f'{FILES}/RomFS/'): self.assertIsNone(install.romfs_target(none, FILES))
        for bad in ('Games/romfs', '/data/local/tmp/romfs', ' /sdcard/x', '/sdcard/x\n', '/sdcard/Android/data/dev.eden.eden_emulator/files/romfs',
                    '/storage/emulated/0/android/OBB/x', '/sdcard/' + 'x' * 600):
            with self.assertRaises(BuildError, msg=bad): install.romfs_target(bad, FILES)
        with self.assertRaisesRegex(BuildError, 'installer\'s own'): install.romfs_target(f'{FILES}/romfs2', FILES)

    def test_push_cut_name(self):   # issue #74: a file that lands under a shortened name fails the install, and the pack gets no manifest
        class Cut(Device):
            def push_tree(self, local, remote, **kw):
                super().push_tree(local, remote, **kw); self.fs[f'{remote}/e'] = self.fs.pop(f'{remote}/env.txt')
        dev = Cut()
        with self.assertRaisesRegex(BuildError, r'not the whole pack: 1 files are not there \(env\.txt\)'): self.run_on(dev)
        self.assertNotIn(f'{FILES}/{datapack.MANIFEST}', dev.fs)

    def test_push_wrong_size(self):   # a file cut short is refused too
        class Short(Device):
            def push_tree(self, local, remote, **kw): super().push_tree(local, remote, **kw); self.fs[f'{remote}/mods/main'] = 3
        dev = Short()
        with self.assertRaisesRegex(BuildError, 'mods/main: 3 bytes, the pack has 10'): self.run_on(dev)
        self.assertNotIn(f'{FILES}/{datapack.MANIFEST}', dev.fs)

    def test_push_check_allows(self):   # the player's settings at any size, and a name adb's output decoded in another locale, are not failures
        (self.data / 'settings.txt').write_text('a=1\n', encoding='utf-8'); (self.data / 'RomFS' / 'データ.bin').write_bytes(b'x')
        class Kept(Device):
            def push_tree(self, local, remote, **kw):
                super().push_tree(local, remote, **kw); self.fs[f'{remote}/settings.txt'] = 99
                self.fs[f'{remote}/RomFS/ãƒ‡.bin'] = self.fs.pop(f'{remote}/RomFS/データ.bin')
        dev = self.run_on(Kept())
        self.assertIn(f'{FILES}/{datapack.MANIFEST}', dev.fs)

    def big(self, split=True, n=40):   # a pack with a folder that gets split (limits made small), its host reading split folders or not
        for i in range(n): p = self.data / f'RomFS/Big/f{i:03d}'; p.parent.mkdir(exist_ok=True); p.write_bytes(b'x' * (i + 1))
        man = json.loads((self.data / datapack.MANIFEST).read_text()); man['bytes'] += n * (n + 1) // 2
        if split: man['split'] = 1
        (self.data / datapack.MANIFEST).write_text(json.dumps(man))
        for o, k, v in ((datapack, 'SPLIT_FROM', 20), (datapack, 'SPLIT_FILES', 5), (install, 'KEEP_WHOLE', 3)): q = mock.patch.object(o, k, v); q.start(); self.addCleanup(q.stop)

    def in_big(self, dev): return {k[len(f'{FILES}/RomFS/Big/'):]: v for k, v in dev.fs.items() if k.startswith(f'{FILES}/RomFS/Big/')}

    def test_split(self):   # a big folder goes into subfolders, every file once; the small ones stay; a second install pushes nothing anew and removes nothing
        self.big(); dev = self.run_on(Device()); got = self.in_big(dev)
        self.assertEqual({datapack.unsplit('Big/' + k): v for k, v in got.items()}, {f'Big/f{i:03d}': i + 1 for i in range(40)})
        self.assertTrue(all(k.startswith(datapack.SPLIT_DIR) for k in got)); self.assertGreater(len({k.split('/')[0] for k in got}), 4)
        self.assertIn(f'{FILES}/RomFS/Data/a.bin', dev.fs)
        dev.ops.clear(); self.run_on(dev); self.assertEqual(self.in_big(dev), got); self.assertEqual(dev.step('shell', 'rm -f'), -1)

    def test_split_over_whole(self):   # a complete unsplit copy stays as it is; one that lacks many files is replaced by the split one
        self.big(); whole = {f'{FILES}/RomFS/Big/f{i:03d}': i + 1 for i in range(40)}
        self.assertEqual(set(self.in_big(self.run_on(Device(whole)))), {f'f{i:03d}' for i in range(40)})
        dev = self.run_on(Device(dict(list(whole.items())[:20])))
        self.assertEqual(len(self.in_big(dev)), 40); self.assertTrue(all(k.startswith(datapack.SPLIT_DIR) for k in self.in_big(dev)))

    def test_split_into_more_subfolders(self):   # an update takes the folder over a limit (39 files: 8 subfolders, 40: 16): the files with a new place are pushed again, and need room first
        self.big(n=39); dev = self.run_on(Device()); was = self.in_big(dev)
        (self.data / 'RomFS/Big/f039').write_bytes(b'x' * 40); man = json.loads((self.data / datapack.MANIFEST).read_text()); man['bytes'] += 40; (self.data / datapack.MANIFEST).write_text(json.dumps(man))
        now = {datapack.split_path(f'RomFS/Big/f{i:03d}', {'RomFS/Big': 16})[len('RomFS/Big/'):]: i + 1 for i in range(40)}
        moved = sum(v for k, v in now.items() if k not in was); self.assertGreater(moved, 200)
        dev.free = moved // 2   # counted as in place, the files that move left 40 bytes to push
        with self.assertRaisesRegex(install.BuildError, 'GB free; the game needs'): self.run_on(dev)
        self.assertEqual(self.in_big(dev), was); dev.free = 1 << 40
        self.assertEqual(self.in_big(self.run_on(dev)), now)   # each once: the old places are empty

    def test_split_not_known(self):   # a pack whose host does not read split folders: whole, and split files left by a newer build go
        self.big(split=False); dev = self.run_on(Device({f'{FILES}/RomFS/Big/{datapack.SPLIT_DIR}01/f001': 2}))
        self.assertEqual(set(self.in_big(dev)), {f'f{i:03d}' for i in range(40)})

    def test_env_row(self):   # the installer's row, last, read back from the device's env.txt; a hand-written DM_ROMFS is not the installer's
        env = install.env_with_romfs('# porter\nDM_LANG=en-US\n', DUMP)
        self.assertTrue(env.endswith(f'\nDM_ROMFS={DUMP}\n')); self.assertEqual(env.count('DM_ROMFS='), 1)
        self.assertEqual(install.device_romfs(env), DUMP)
        self.assertIsNone(install.device_romfs('DM_LANG=en-US\nDM_ROMFS=/sdcard/copy\n'))
        self.assertEqual(install.device_romfs(install.env_with_romfs(env, '/sdcard/b')), '/sdcard/b')   # the last one, as the app applies them

    def test_card_env(self):   # --romfs-at sd's card folder turns the read-only lookup switches on, after DM_ROMFS (still read back); a value the pack sets is kept
        card = '/storage/1234-ABCD/Android/data/org.nx2a.test/files/RomFS'
        env = install.env_with_romfs('DM_LANG=en-US\n', card, card=True)
        self.assertTrue(env.endswith('\nDM_FS_RO_DIRFD=1\nDM_FS_RO_DIRCOUNT_ONCE=1\n'))
        self.assertEqual(install.device_romfs(env), card)
        self.assertNotIn('DM_FS_RO_', install.env_with_romfs('DM_LANG=en-US\n', DUMP))   # another folder: as the pack has it
        env = install.env_with_romfs('DM_FS_RO_DIRFD=0\n# DM_FS_RO_DIRCOUNT_ONCE=0\n', card, card=True)   # the profile's 0 stays; a comment is no value
        self.assertEqual(env.count('DM_FS_RO_DIRFD='), 1); self.assertTrue(env.endswith('\nDM_FS_RO_DIRCOUNT_ONCE=1\n'))
        self.assertTrue(install.env_with_romfs('DM_FS_RO_DIRFD=1\nDM_FS_RO_DIRCOUNT_ONCE=1\n', card, card=True).endswith(f'DM_ROMFS={card}\n'))   # nothing to add
        lst = f'{FILES}/{datapack.ROMFS_LIST}'   # the RomFS list goes with them, and only with them
        self.assertTrue(install.env_with_romfs('DM_LANG=en-US\n', card, card=True, romfs_list=lst).endswith(f'\nDM_FS_RO_DIRCOUNT_ONCE=1\nDM_ROMFS_LIST={lst}\n'))
        self.assertNotIn('DM_ROMFS_LIST', install.env_with_romfs('DM_LANG=en-US\n', DUMP, romfs_list=lst))

    def test_mismatch(self):   # the first differences of each kind, with sizes; nothing for the same listing
        self.assertEqual(install.romfs_mismatch(DUMP, ROM, dict(ROM)), '')
        msg = install.romfs_mismatch(DUMP, ROM, {'Data/a.bin': 21, 'c.bin': 5, 'x.bin': 1, 'y.bin': 1}, n=1)
        self.assertIn('1 of the game\'s files are not there (Data/sub/b.bin)', msg); self.assertIn('Data/a.bin: 21 bytes, the pack has 20', msg)
        self.assertIn('2 are not the game\'s (x.bin, …)', msg)
        self.assertIn('holds no files', install.romfs_mismatch(DUMP, ROM, {}))

    def test_in_place(self):   # the folder matches: no RomFS pushed, access granted, env.txt with the row, the earlier copy in the files folder removed only after that
        dev = self.run_on(Device({**{f'{DUMP}/{r}': n for r, n in ROM.items()}, f'{FILES}/RomFS/Data/a.bin': 20, f'{FILES}/RomFS/old.bin': 3, f'{FILES}/log.txt': 9}), romfs_at=DUMP)
        self.assertFalse([k for k in dev.fs if k.startswith(f'{FILES}/RomFS/')]); self.assertTrue(dev.fs[f'{FILES}/mods/main'])
        self.assertEqual(install.device_romfs(dev.text[f'{FILES}/env.txt']), DUMP); self.assertIn('DM_LANG=en-US', dev.text[f'{FILES}/env.txt'])
        self.assertEqual(dev.access, 'allow')
        order = [dev.step('install'), dev.step('shell', 'appops set'), dev.step('push_tree', FILES), dev.step('push_file', 'env.txt'), dev.step('shell', 'rm -rf'), dev.step('push_file', datapack.MANIFEST)]
        self.assertEqual(order, sorted(order)); self.assertNotIn(-1, order)
        self.assertEqual(dev.ops[dev.step('push_tree', FILES)][2], 2)   # mods/main and shaders.dmsv: no RomFS; env.txt (with the row) and the manifest go on their own
        dev.ops.clear(); self.run_on(dev)   # a later install without --romfs-at keeps the folder
        self.assertEqual(install.device_romfs(dev.text[f'{FILES}/env.txt']), DUMP); self.assertFalse([k for k in dev.fs if k.startswith(f'{FILES}/RomFS/')])
        self.assertEqual(dev.step('shell', 'appops set'), -1)   # already granted: nothing to set

    def test_refused_before_anything(self):   # a folder that is not the pack's RomFS: refused before the APK goes in, with the first differences and what to do
        dev = Device({f'{DUMP}/Data/a.bin': 20, f'{DUMP}/c.bin': 6})
        with self.assertRaises(BuildError) as e: self.run_on(dev, romfs_at=DUMP)
        for s in ('Data/sub/b.bin', 'c.bin: 6 bytes, the pack has 5', 'Test Game 1.1.0', '--romfs-push', '--romfs-at app'): self.assertIn(s, str(e.exception))
        self.assertEqual([o for o in dev.ops if o[0] != 'shell'], [])
        dev = Device({**{f'{DUMP}/{r}': n for r, n in ROM.items()}, f'{DUMP}/other.bin': 1})   # files that are not the game's: refused with --romfs-push too, nothing deleted
        with self.assertRaisesRegex(BuildError, 'never deletes'): self.run_on(dev, romfs_at=DUMP, romfs_push=True)
        self.assertIn(f'{DUMP}/other.bin', dev.fs); self.assertEqual(dev.step('install'), -1)
        with self.assertRaisesRegex(BuildError, 'earlier nx2android'): apk_file(self.apk, access=False); self.run_on(Device({f'{DUMP}/{r}': n for r, n in ROM.items()}), romfs_at=DUMP)

    def test_access_refused(self):   # the device does not grant it: a clear error, and no data pushed
        dev = Device({f'{DUMP}/{r}': n for r, n in ROM.items()}, grants=False)
        with self.assertRaises(BuildError) as e: self.run_on(dev, romfs_at=DUMP)
        self.assertIn('MANAGE_EXTERNAL_STORAGE): default', str(e.exception)); self.assertIn('Settings > Apps > Test Game > All files access', str(e.exception))
        self.assertEqual((dev.step('push_tree'), dev.step('push_file')), (-1, -1))

    def test_android_10(self):   # no All files access: READ_EXTERNAL_STORAGE through pm grant
        dev = self.run_on(Device({f'{DUMP}/{r}': n for r, n in ROM.items()}, sdk=29), romfs_at=DUMP)
        self.assertNotEqual(dev.step('shell', 'pm grant org.nx2a.test android.permission.READ_EXTERNAL_STORAGE'), -1); self.assertEqual(dev.step('shell', 'appops'), -1)

    def test_carried_over_and_back(self):   # a later install checks the kept folder again; app moves the RomFS back into the files folder and drops the row
        env = {f'{FILES}/env.txt': install.env_with_romfs('DM_LANG=en-US\n', DUMP)}
        with self.assertRaisesRegex(BuildError, 'earlier install\'s --romfs-at'): self.run_on(Device({f'{DUMP}/c.bin': 5}, text=env, access='allow'))
        dev = self.run_on(Device({f'{DUMP}/c.bin': 5}, text=env, access='allow'), romfs_at='app')
        self.assertEqual({k[len(FILES) + 7:] for k in dev.fs if k.startswith(f'{FILES}/RomFS/')}, set(ROM)); self.assertIsNone(install.device_romfs(dev.text[f'{FILES}/env.txt']))
        self.assertEqual(dev.step('push_file', 'env.txt'), -1); self.assertIn(f'{DUMP}/c.bin', dev.fs)   # the folder is left as it is

    def test_sd(self):   # sd: the RomFS pushed into <the SD card>/Android/data/<package>/files/RomFS; no-sd later moves it back and removes it from the card, else changes nothing
        sd = '/storage/ABCD-1234/Android/data/org.nx2a.test/files/RomFS'
        dev = self.run_on(Device(access='allow'), romfs_at='sd')
        self.assertEqual(dev.remote_sizes(sd), ROM); self.assertEqual(install.device_romfs(dev.text[f'{FILES}/env.txt']), sd)
        again = self.run_on(Device(dict(dev.fs), text=dict(dev.text), access='allow'))   # a plain reinstall keeps the folder on the card
        self.assertEqual(again.remote_sizes(sd), ROM); self.assertEqual(install.device_romfs(again.text[f'{FILES}/env.txt']), sd)
        for d in (dev, again): self.assertIn('\nDM_FS_RO_DIRFD=1\nDM_FS_RO_DIRCOUNT_ONCE=1\n', d.text[f'{FILES}/env.txt'])   # the card folder's lookup switches, kept by a plain reinstall
        back = self.run_on(Device(dict(dev.fs), text=dict(dev.text), access='allow'), romfs_at='no-sd')
        self.assertEqual({k[len(FILES) + 7:] for k in back.fs if k.startswith(f'{FILES}/RomFS/')}, set(ROM)); self.assertFalse(back.remote_sizes(sd)); self.assertIsNone(install.device_romfs(back.text[f'{FILES}/env.txt']))
        self.assertNotIn('DM_FS_RO_', back.text[f'{FILES}/env.txt'])   # back in internal storage: the pack's env.txt, without them
        env = {f'{FILES}/env.txt': install.env_with_romfs('DM_LANG=en-US\n', DUMP)}
        with self.assertRaisesRegex(BuildError, 'earlier install'): self.run_on(Device({f'{DUMP}/c.bin': 5}, text=env, access='allow'), romfs_at='no-sd')   # another folder: kept, checked as without --romfs-at

    def test_romfs_list_only_on_the_card(self):   # the pack's romfs.lst and its env.txt row are on the device only with the RomFS in the card folder
        (self.data / datapack.ROMFS_LIST).write_text('NXRL 1\nD\t\nE\t1\n', encoding='utf-8', newline='\n')
        lst = f'{FILES}/{datapack.ROMFS_LIST}'; row = f'\nDM_ROMFS_LIST={lst}\n'; has = lambda d: (lst in d.fs, row in d.text[f'{FILES}/env.txt'])
        self.assertEqual(has(self.run_on(Device(access='allow'))), (False, False))   # internal storage
        self.assertEqual(has(self.run_on(Device({f'{DUMP}/{r}': n for r, n in ROM.items()}, access='allow'), romfs_at=DUMP)), (False, False))   # a folder the user chose
        dev = self.run_on(Device(access='allow'), romfs_at='sd'); self.assertEqual(has(dev), (True, True))
        self.assertEqual(has(self.run_on(Device(dict(dev.fs), text=dict(dev.text), access='allow'))), (True, True))   # a plain reinstall keeps it
        back = self.run_on(Device(dict(dev.fs), text=dict(dev.text), access='allow'), romfs_at='no-sd')
        self.assertFalse(has(back)[1]); self.assertNotEqual(back.step('shell', f'cd {FILES} && rm -f {datapack.ROMFS_LIST}'), -1)   # back in internal storage: removed
        (self.data / datapack.ROMFS_LIST).unlink()   # a pack without a list (android.tsv romfs_list no)
        self.assertNotIn('DM_ROMFS_LIST', self.run_on(Device(access='allow'), romfs_at='sd').text[f'{FILES}/env.txt'])

    def test_card_folder(self):   # only the app's own folder on a portable volume, normalised; not internal storage's, another app's, or a folder a user chose
        sd = '/storage/ABCD-1234/Android/data/org.nx2a.test/files/RomFS'
        for yes in (sd, sd + '/', '/storage/ABCD-1234/Android/data/org.nx2a.test/files/x/../RomFS'): self.assertTrue(install.card_folder(yes, PKG), yes)
        for no in (None, '', f'/storage/ABCD-1234/nx2android/{PKG}/RomFS', f'/storage/emulated/0/Android/data/{PKG}/files/RomFS', f'/storage/self/Android/data/{PKG}/files/RomFS',
                   f'{FILES}/RomFS', '/storage/ABCD-1234/Android/data/org.nx2a.other/files/RomFS', sd + '/Data'):
            self.assertFalse(install.card_folder(no, PKG), no)
        self.assertEqual(install.romfs_target(sd, FILES), sd)

    def test_sd_old_form_kept(self):   # a user's folder of the form an early build of --romfs-at sd used is not the installer's: no-sd keeps it and does not remove it
        old = f'/storage/ABCD-1234/nx2android/{PKG}/RomFS'
        env = {f'{FILES}/env.txt': install.env_with_romfs('DM_LANG=en-US\n', old)}
        dev = self.run_on(Device({f'{old}/{r}': n for r, n in ROM.items()}, text=env, access='allow'), romfs_at='no-sd')
        self.assertEqual(dev.remote_sizes(old), ROM); self.assertEqual(install.device_romfs(dev.text[f'{FILES}/env.txt']), old); self.assertEqual(dev.step('shell', 'rm -rf'), -1)

    def test_sd_replace_signer(self):   # --replace-signer uninstalls first, and Android deletes the card folder with the app: it is listed again and pushed
        sd = '/storage/ABCD-1234/Android/data/org.nx2a.test/files/RomFS'
        class Uninstalls(Device):
            def install(self, apk, package, replace_signer=False):
                if replace_signer: self.fs = {k: v for k, v in self.fs.items() if not k.startswith(('/storage/ABCD-1234/Android/data/org.nx2a.test/', FILES + '/'))}
                super().install(apk, package, replace_signer)
        first = self.run_on(Device(access='allow'), romfs_at='sd')
        for kw in (dict(romfs_at='sd'), {}):   # the card already holds the RomFS: nothing to push before the install
            dev = self.run_on(Uninstalls(dict(first.fs), text=dict(first.text), access='allow'), replace_signer=True, **kw)
            self.assertEqual(dev.remote_sizes(sd), ROM, kw); self.assertEqual(install.device_romfs(dev.text[f'{FILES}/env.txt']), sd)

    def test_sd_update(self):   # a new game version: the card folder is the installer's, so files of another size are pushed and those not in the pack removed
        sd = '/storage/ABCD-1234/Android/data/org.nx2a.test/files/RomFS'
        first = self.run_on(Device(access='allow'), romfs_at='sd')
        fs = dict(first.fs); fs[f'{sd}/c.bin'] = 4; fs[f'{sd}/old.bin'] = 3
        for kw in ({}, dict(romfs_at='sd')):
            dev = self.run_on(Device(dict(fs), text=dict(first.text), access='allow'), **kw)
            self.assertEqual(dev.remote_sizes(sd), ROM, kw); self.assertEqual(install.device_romfs(dev.text[f'{FILES}/env.txt']), sd)
        with self.assertRaisesRegex(BuildError, 'not the game'):   # a folder the user chose is still never emptied
            self.run_on(Device({**{f'{DUMP}/{r}': n for r, n in ROM.items()}, f'{DUMP}/old.bin': 3}, access='allow'), romfs_at=DUMP, romfs_push=True)

    def test_sd_card_out(self):   # env.txt names the card folder, but that card is not in the device: refused before anything changes; --romfs-at app still moves the RomFS back
        sd = '/storage/ABCD-1234/Android/data/org.nx2a.test/files/RomFS'
        first = self.run_on(Device(access='allow'), romfs_at='sd')
        out = {k: v for k, v in first.fs.items() if not k.startswith('/storage/ABCD-1234/')}
        dev = Device(dict(out), text=dict(first.text), access='allow', installed=True); dev.gone = '/storage/ABCD-1234'
        with self.assertRaisesRegex(BuildError, 'SD card ABCD-1234 that holds the RomFS .* is not in the device: insert it, or install with --romfs-at app'): self.run_on(dev)
        self.assertEqual(dev.step('install'), -1); self.assertEqual(dev.step('push_tree'), -1); self.assertEqual(dev.step('push_file'), -1)
        back = Device(dict(out), text=dict(first.text), access='allow', installed=True); back.gone = '/storage/ABCD-1234'
        back = self.run_on(back, romfs_at='app')
        self.assertEqual({k[len(FILES) + 7:] for k in back.fs if k.startswith(f'{FILES}/RomFS/')}, set(ROM)); self.assertIsNone(install.device_romfs(back.text[f'{FILES}/env.txt']))
        self.assertFalse(back.remote_sizes(sd))

    def test_sd_volume(self):   # sm list-volumes: the SD card (block major 179) before a USB drive, whichever is listed first; None without a mounted portable volume
        class Sm(Adb):
            def __init__(self, out): super().__init__('adb'); self.out = out
            def shell(self, script, **kw): return self.out
        usb, card = 'public:8,1 mounted 1234-5678', 'public:179,1 mounted 0AEF-0B2F'
        self.assertEqual(Sm(f'private mounted null\nemulated;0 mounted null\n{usb}\n{card}\n').sd_volume(), '/storage/0AEF-0B2F')
        self.assertEqual(Sm(f'private mounted null\n{usb}\n').sd_volume(), '/storage/1234-5678')
        self.assertIsNone(Sm('private mounted null\npublic:179,1 unmounted null\n').sd_volume())

    def test_romfs_push(self):   # --romfs-push: the missing files and those of another size go into the folder, then it is checked again
        dev = self.run_on(Device({f'{DUMP}/c.bin': 4}), romfs_at=DUMP, romfs_push=True)
        self.assertEqual(dev.remote_sizes(DUMP), ROM); self.assertNotEqual(dev.step('push_tree', DUMP), -1)
        with self.assertRaisesRegex(BuildError, '--romfs-push needs --romfs-at'): self.run_on(Device(), romfs_push=True)

    def test_content(self):   # a folder of the right names and sizes but other bytes (another game version): refused, or pushed again with --romfs-push
        rom = {f'{DUMP}/{r}': n for r, n in ROM.items()}
        dev = Device(rom, md5={f'{DUMP}/c.bin': '0' * 32})
        with self.assertRaisesRegex(BuildError, r'1 have the right size but other content \(MD5: c.bin\)'): self.run_on(dev, romfs_at=DUMP)
        self.assertEqual(dev.step('install'), -1); self.assertNotEqual(dev.step('md5', DUMP), -1)
        dev = self.run_on(Device(rom, md5={f'{DUMP}/c.bin': '0' * 32}), romfs_at=DUMP, romfs_push=True)
        self.assertNotEqual(dev.step('push_tree', DUMP), -1); self.assertFalse(dev.md5)
        dev = self.run_on(Device(rom, md5=False), romfs_at=DUMP)   # no MD5 from the device: names and sizes only, as before
        self.assertNotEqual(dev.step('push_file', 'env.txt'), -1)
        dev = Device({f'{DUMP}/c.bin': 6})   # a listing that is refused anyway: no MD5 asked for
        with self.assertRaises(BuildError): self.run_on(dev, romfs_at=DUMP)
        self.assertEqual(dev.step('md5'), -1)

    def test_sample(self):   # files of at most SAMPLE_MAX bytes, at most SAMPLE_FILES of them, spread over the sorted paths
        rom = {f'f{i:04d}': 10 for i in range(1000)} | {'big': install.SAMPLE_MAX + 1}
        s = install.romfs_sample(rom)
        self.assertEqual(len(s), install.SAMPLE_FILES); self.assertNotIn('big', s); self.assertEqual((s[0], s[-1] > 'f0990'), ('f0000', True)); self.assertEqual(s, sorted(set(s)))
        self.assertEqual(install.romfs_sample(ROM), sorted(ROM))

    def test_update_grant_first(self):   # an update whose app asks for the access: a refused grant stops the install before the APK goes in
        rom = {f'{DUMP}/{r}': n for r, n in ROM.items()}
        dev = Device(rom, grants=False, installed=True)
        with self.assertRaisesRegex(BuildError, 'did not grant it'): self.run_on(dev, romfs_at=DUMP)
        self.assertEqual(dev.step('install'), -1)
        dev = Device(rom, grants=False, installed=True, requests=False)   # an older APK that did not ask: refused after the APK, before any data
        with self.assertRaisesRegex(BuildError, 'did not grant it'): self.run_on(dev, romfs_at=DUMP)
        self.assertNotEqual(dev.step('install'), -1); self.assertEqual((dev.step('push_tree'), dev.step('push_file')), (-1, -1))
        dev = self.run_on(Device(rom, installed=True), romfs_at=DUMP)   # granted before the APK
        self.assertLess(dev.step('shell', 'appops set'), dev.step('install'))

    def test_free_space(self):   # the RomFS in another folder needs no room in the files folder
        rom = sum(ROM.values())
        self.run_on(Device({f'{DUMP}/{r}': n for r, n in ROM.items()}, free=self.bytes - rom), romfs_at=DUMP)
        with self.assertRaisesRegex(BuildError, 'GB more'): self.run_on(Device(free=self.bytes - rom))

    def test_options(self):   # install and port --install take --romfs-at / --romfs-push; port without --install, or a folder the app cannot read, fails before any stage
        a = cli._parser().parse_args(['install', 'x-data', '--romfs-at', DUMP, '--romfs-push'])
        self.assertEqual((a.romfs_at, a.romfs_push), (DUMP, True)); self.assertIsNone(cli._parser().parse_args(['install', 'x-data']).romfs_at)
        self.assertEqual(cli._parser().parse_args(['port', 'x', '--install', '--romfs-at', 'app']).romfs_at, 'app')
        self.assertEqual(cli.main(['port', str(self.t), '--romfs-at', DUMP]), 2); self.assertEqual(cli.main(['port', str(self.t), '--install', '--romfs-at', 'romfs']), 2)

    def test_apk_asks_for_access(self):   # mkapk.py's manifest: All files access, READ_EXTERNAL_STORAGE up to Android 10, the legacy storage view there; VIBRATE as before
        so = self.t / 'libdmhost.so'; so.write_bytes(b'\x7fELF' + b'\0' * 60)
        subprocess.run([sys.executable, str(REPO / 'nxnative/dm/android/apk/mkapk.py'), str(so), str(self.t / 'a.apk'), str(self.t / 'k.json'), '--lib', 'dmhost', '--release'],
                       check=True, capture_output=True)
        self.assertTrue(install.apk_asks_access(self.t / 'a.apk')); self.assertFalse(install.apk_asks_access(apk_file(self.t / 'old.apk', access=False)))
        with zipfile.ZipFile(self.t / 'a.apk') as z: els = axml_elements(z.read('AndroidManifest.xml'))
        perms = {a['name']: a.get('maxSdkVersion') for tag, a in els if tag == 'uses-permission'}
        self.assertEqual(perms, {'android.permission.VIBRATE': None, install.ACCESS: None, 'android.permission.READ_EXTERNAL_STORAGE': 29,
                                 # local play over the LAN (DM_LAN): sockets, the Wi-Fi address, the multicast lock, the Wi-Fi lock
                                 'android.permission.INTERNET': None, 'android.permission.ACCESS_NETWORK_STATE': None,
                                 'android.permission.ACCESS_WIFI_STATE': None, 'android.permission.CHANGE_WIFI_MULTICAST_STATE': None})
        app = next(a for tag, a in els if tag == 'application')
        self.assertIs(app['requestLegacyExternalStorage'], True); self.assertIs(app['debuggable'], False)

    def test_apk_wake_lock_only_with_local_play(self):   # WAKE_LOCK (the Wi-Fi lock, lan_android.c) only with --wake-lock, which porter passes for a port with DM_LAN on
        so = self.t / 'libdmhost.so'; so.write_bytes(b'\x7fELF' + b'\0' * 60)
        def perms(*extra):
            apk = self.t / f'w{len(extra)}.apk'
            subprocess.run([sys.executable, str(REPO / 'nxnative/dm/android/apk/mkapk.py'), str(so), str(apk), str(self.t / 'k.json'), '--lib', 'dmhost', '--release', *extra],
                           check=True, capture_output=True)
            with zipfile.ZipFile(apk) as z: return {a['name'] for tag, a in axml_elements(z.read('AndroidManifest.xml')) if tag == 'uses-permission'}
        self.assertNotIn('android.permission.WAKE_LOCK', perms())
        self.assertIn('android.permission.WAKE_LOCK', perms('--wake-lock'))


class Hold(unittest.TestCase):
    """Adb.hold, the lock that keeps two porter installs off one device: two Adb objects for one serial (two installs), a lock file in a temporary folder"""
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory(prefix='nx2a_hold_'); self.addCleanup(self.dir.cleanup)
        self.msgs = []
        self.a, self.b = (Adb('adb', 'dev:5555', log=self.msgs.append) for _ in range(2))
        lock = self.a.hold(self.dir.name)
        if lock is None: self.skipTest('no flock or msvcrt.locking here')
        lock.close()
        self.poll, adb_mod.HOLD_POLL = adb_mod.HOLD_POLL, 0.02
        self.addCleanup(setattr, adb_mod, 'HOLD_POLL', self.poll)

    def test_second_refused_then_free(self):
        first = self.a.hold(self.dir.name)
        with self.assertRaises(AdbError): self.b.hold(self.dir.name, wait=False)
        first.close()
        second = self.b.hold(self.dir.name, wait=False); self.assertIsNotNone(second); second.close()
        self.assertEqual([p.name for p in Path(self.dir.name).iterdir()], ['install-dev_5555.lock'])

    def test_other_device_not_held(self):
        first = self.a.hold(self.dir.name)
        other = Adb('adb', 'other', log=self.msgs.append).hold(self.dir.name, wait=False)
        other.close(); first.close()

    def test_second_waits_for_first(self):
        first = self.a.hold(self.dir.name); got = []
        t = threading.Thread(target=lambda: got.append(self.b.hold(self.dir.name))); t.start()
        t.join(0.3); self.assertTrue(t.is_alive()); self.assertEqual(got, [])   # waiting
        self.assertEqual(self.msgs, ['another porter install is using dev:5555: waiting for it to end'])
        first.close(); t.join(10); self.assertFalse(t.is_alive())
        self.assertIsNotNone(got[0]); got[0].close()


if __name__ == '__main__':
    unittest.main()
