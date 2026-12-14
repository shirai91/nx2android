"""The player's mods at port time (porter/mods.py, porter port --mod): the layouts emulators and Atmosphère read, .pchtxt / IPS / IPS32 code patches as the
rewriter's cuts with the module's own bytes, the checks that stop a port, and RomFS files as data pack layers (DM_ROMFS_OVERLAY). The synthetic NSO and the
.pchtxt cases follow minhoag's tests in #660."""
import ast
import struct
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))

from porter import datapack, mods   # noqa: E402
from porter.pipeline import aspect_ratio   # noqa: E402
from porter.upstream import BuildError   # noqa: E402

TID = '0100ABCD12340000'


def nso(build, bss=16):
    """A synthetic NSO, not game content: three uncompressed 16-byte segments (text, ro, data at 0, 16, 32) and bss after them"""
    h = bytearray(0x100); h[:4] = b'NSO0'; h[0x40:0x40 + len(build)] = build
    for i in range(3): struct.pack_into('<III', h, 0x10 + i * 0x10, 0x100 + i * 16, i * 16, 16)
    struct.pack_into('<III', h, 0x60, 16, 16, 16); struct.pack_into('<I', h, 0x3c, bss)
    return bytes(h) + bytes(range(48))


def pchtxt(build, writes='00000004 AABBCCDD', shift=True, head='@enabled'):
    return f'@nsobid-{build}\n' + ('@flag offset_shift 0x100\n' if shift else '') + f'@flag print_values\n\n// a comment\n{head}\n{writes}\n@stop\n'


def ips(writes, wide=False):
    out = bytearray(b'IPS32' if wide else b'PATCH')
    for off, data in writes:
        out += (off + 0x100).to_bytes(4 if wide else 3, 'big')
        if isinstance(data, tuple): out += b'\0\0' + data[0].to_bytes(2, 'big') + bytes([data[1]])   # a run (count, byte)
        else: out += len(data).to_bytes(2, 'big') + data
    return bytes(out + (b'EEOF' if wide else b'EOF'))


class Mods(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix='nx2a_mods_'); self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.dm = self.root / 'dm'; (self.dm / 'tools').mkdir(parents=True); (self.dm / 'games').mkdir()
        (self.dm / 'tools/sdk_patches.py').write_text('CUTS = {}\n')
        p = patch.object(mods, 'DM', self.dm); p.start(); self.addCleanup(p.stop)
        self.build = bytes(range(1, 21)); self.bid = self.build.hex()   # a 20-byte build ID, as every NSO's
        self.sdk_build = bytes(range(101, 121))
        self.exefs = self.root / 'ExeFS'; self.exefs.mkdir()
        (self.exefs / 'main').write_bytes(nso(self.build)); (self.exefs / 'sdk').write_bytes(nso(self.sdk_build))
        self.out = self.root / 'work'

    def run_mods(self, *specs, extras=''):
        return mods.prepare([str(s) for s in specs], self.exefs, ['main', 'sdk'], TID, self.out, extras)

    def cuts(self, res):
        return ast.literal_eval(res.patches.read_text().split('CUTS = ', 1)[1])

    def write(self, rel, data):
        p = self.root / rel; p.parent.mkdir(parents=True, exist_ok=True)
        p.write_bytes(data if isinstance(data, bytes) else data.encode()); return p

    def zip(self, name, files):
        p = self.root / name
        with zipfile.ZipFile(p, 'w') as z:
            for n, d in files.items(): z.writestr(n, d)
        return p

    # ---- code patches ----
    def test_pchtxt_becomes_a_cut_with_the_modules_own_bytes(self):
        res = self.run_mods(self.write('wide.pchtxt', pchtxt(self.bid)))
        self.assertEqual(self.cuts(res), {self.bid[:32]: [(4, '04050607', 'aabbccdd', 'mod wide.pchtxt: wide.pchtxt')]})
        self.assertEqual(res.romfs, [])

    def test_pchtxt_offsets_without_shift_strings_and_disabled_blocks(self):
        text = (f'@nsobid-{self.bid}\n@enabled\n00000108 "hi\\n"\n@disabled\n00000110 FFFF\n@enabled\n00000114 0102 // trailing comment\n@stop\n00000118 FFFF\n')
        cut = self.cuts(self.run_mods(self.write('x.pchtxt', text)))[self.bid[:32]]
        self.assertEqual([(o, a, b) for o, a, b, _ in cut], [(8, '08090a', '68690a'), (0x14, '1415', '0102')])

    def test_pchtxt_errors(self):
        for text in (pchtxt(self.bid, '00000004 ABC'), pchtxt(self.bid, head='// no header'), f'@enabled\n00000104 AABB\n',
                     f'@nsobid-{self.bid}\n' + pchtxt(self.bid), pchtxt(self.bid).replace('print_values', 'big_endian'), pchtxt(self.bid, '00000010 AABB', shift=False),
                     pchtxt(self.bid, 'garbage here')):
            with self.subTest(text=text):
                with self.assertRaises(BuildError): self.run_mods(self.write('bad.pchtxt', text))

    def test_ips_and_ips32_by_file_name_with_runs(self):
        self.write('m/exefs/' + self.bid.upper() + '.ips', ips([(0, b'\xde\xad'), (20, (3, 0x7f))]))
        self.write('m/exefs/' + self.sdk_build.hex() + '0' * 24 + '.ips', ips([(36, b'\x01')], wide=True))   # 64 hex digits, the zeros after the 20 bytes
        cuts = self.cuts(self.run_mods(self.root / 'm'))
        self.assertEqual([c[:3] for c in cuts[self.bid[:32]]], [(0, '0001', 'dead'), (20, '141516', '7f7f7f')])
        self.assertEqual([c[:3] for c in cuts[self.sdk_build.hex()[:32]]], [(36, '24', '01')])

    def test_ips_errors(self):
        for data in (b'NOTIPS', ips([(0, b'\x01')])[:-3], b'PATCH\x00\x00\x50\x00\x02\x01EOF', b'PATCH\x00\x01\x00\x00\x02'):
            with self.subTest(data=data):
                self.write('e/exefs/' + self.bid + '.ips', data)
                with self.assertRaises(BuildError): self.run_mods(self.root / 'e')

    def test_build_matching(self):
        full = self.build.hex() + '0' * 24
        for name, ok in ((self.bid, True), (self.bid[:32], True), (self.bid[:16], True), (self.bid.rstrip('0') if self.bid.endswith('0') else self.bid, True),
                         (self.bid[:30] + 'ff', False), (self.bid[:12], False), ('not hex', False)):
            with self.subTest(name=name): self.assertEqual(mods.build_matches(name, full), ok)

    def test_another_versions_patches_are_left_out(self):
        self.write('pack/exefs/' + 'ff' * 20 + '.pchtxt', pchtxt('ff' * 20))
        self.write('pack/exefs/' + self.bid + '.pchtxt', pchtxt(self.bid, '00000000 00'))
        res = self.run_mods(self.root / 'pack')
        self.assertEqual(len(self.cuts(res)[self.bid[:32]]), 1)
        with self.assertRaisesRegex(BuildError, 'none of its code patches is for this game version'):   # only other versions' and no RomFS: the port stops
            self.run_mods(self.write('only/exefs/' + 'ee' * 20 + '.ips', ips([(0, b'\x01')])).parent.parent)

    def test_writes_outside_overlapping_or_in_bss(self):
        with self.assertRaisesRegex(BuildError, 'outside'): self.run_mods(self.write('a.pchtxt', pchtxt(self.bid, '0000002F AABB')))
        self.assertEqual(self.cuts(self.run_mods(self.write('b.pchtxt', pchtxt(self.bid, '00000030 AABB'))))[self.bid[:32]][0][:3], (48, '0000', 'aabb'))   # bss: zeros
        with self.assertRaisesRegex(BuildError, 'outside'): self.run_mods(self.write('c.pchtxt', pchtxt(self.bid, '00000040 AA')))   # past the bss
        with self.assertRaisesRegex(BuildError, 'overlaps'): self.run_mods(self.write('d.pchtxt', pchtxt(self.bid, '00000004 AABBCCDD\n00000006 CCDD')))
        a, b = self.write('e1.pchtxt', pchtxt(self.bid)), self.write('e2/exefs/x.pchtxt', pchtxt(self.bid, '00000007 01'))
        with self.assertRaisesRegex(BuildError, 'overlaps a write of mod e1.pchtxt'): self.run_mods(a, b.parent.parent)   # two mods

    def test_overlap_with_a_profiles_cut_gate_or_the_60_fps_config(self):
        for table in (f"CUTS = {{{self.bid[:32]!r}: [(6, '0607', '0000', 'profile')]}}", f"OBS = {{{self.bid[:32]!r}: [(4, 0, 0, 'gate')]}}"):
            with self.subTest(table=table):
                (self.dm / 'tools/sdk_patches.py').write_text(table)
                with self.assertRaisesRegex(BuildError, 'overlaps'): self.run_mods(self.write('w.pchtxt', pchtxt(self.bid)))
        (self.dm / 'tools/sdk_patches.py').write_text('CUTS = {}\n')
        fps = self.write('fps/patches.py', f"CUTS = {{{self.bid[:32]!r}: [(0, '00010203', '00000000', 'fpslocker')]}}")
        self.run_mods(self.write('x.pchtxt', pchtxt(self.bid, '00000008 01')), extras=str(fps))
        with self.assertRaisesRegex(BuildError, 'fps'): self.run_mods(self.write('y.pchtxt', pchtxt(self.bid, '00000002 01')), extras=str(fps))

    def test_the_repositorys_own_patch_files_load(self):   # every profile's patches.py (they import nso_asm) is read for the overlap check
        p = patch.object(mods, 'DM', Path(__file__).resolve().parents[1] / 'nxnative/dm'); p.start(); self.addCleanup(p.stop)
        self.assertTrue(self.run_mods(self.write('ok.pchtxt', pchtxt(self.bid))).patches.is_file())

    # ---- layouts and RomFS ----
    def test_yuzu_folder_and_zip_with_romfs(self):
        self.write('Mod/romfs/Data/a.bin', b'new a'); self.write('Mod/exefs/' + self.bid + '.pchtxt', pchtxt(self.bid)); self.write('Mod/readme.txt', b'hi')
        res = self.run_mods(self.root / 'Mod')
        self.assertEqual(res.romfs, [(self.root / 'Mod/romfs').resolve()]); self.assertIn(self.bid[:32], self.cuts(res))
        z = self.zip('mod.zip', {'Cool Mod/romfs/Data/a.bin': b'zip a', 'Cool Mod/romfs/Data/sub/b.bin': b'zip b', 'Cool Mod/exefs/' + self.bid + '.ips': ips([(0, b'\x01')])})
        res = self.run_mods(z)
        self.assertEqual(len(res.romfs), 1); self.assertEqual((res.romfs[0] / 'Data/sub/b.bin').read_bytes(), b'zip b'); self.assertTrue(str(res.romfs[0]).startswith(str(self.out)))

    def test_atmosphere_layout(self):
        z = self.zip('atmo.zip', {f'atmosphere/contents/{TID}/romfs/x.bin': b'x', f'atmosphere/exefs_patches/My Mod/{self.bid}.ips': ips([(0, b'\x01')]),
                                  'atmosphere/contents/0100FFFF00000000/romfs/y.bin': b'y'})
        res = self.run_mods(z)
        self.assertEqual([p.relative_to(res.romfs[0]).as_posix() for p in res.romfs[0].rglob('*') if p.is_file()], ['x.bin'])
        self.assertIn(self.bid[:32], self.cuts(res))

    def test_a_pack_of_several_mods_needs_one_picked(self):
        z = self.zip('pack.zip', {'60 FPS/exefs/' + self.bid + '.pchtxt': pchtxt(self.bid, '00000000 01'),
                                  '21.9 Ultrawide/exefs/' + self.bid + '.pchtxt': pchtxt(self.bid, '00000010 02'), '21.9 Ultrawide/romfs/u.bin': b'u'})
        with self.assertRaisesRegex(BuildError, "several mods.*'21.9 Ultrawide'.*'60 FPS'"): self.run_mods(z)
        res = self.run_mods(f'{z}::21.9 ultrawide')   # (the folder's name in any case)
        self.assertEqual([c[0] for c in self.cuts(res)[self.bid[:32]]], [0x10]); self.assertTrue((res.romfs[0] / 'u.bin').is_file())
        with self.assertRaisesRegex(BuildError, 'no folder'): self.run_mods(f'{z}::nope')

    def test_refused_contents(self):
        for files, msg in (({'m/exefs/main': b'NSO0'}, 'replaces a code module'), ({'readme.txt': b'x'}, 'no romfs folder and no'),
                           ({'a/romfs/x': b'1', 'a/sub/romfs/y': b'2'}, 'several mods'), ({'../evil/romfs/x': b'1'}, 'invalid path'),
                           ({'/abs/romfs/x': b'1'}, 'absolute path'), ({'d/romfs/x': b'1', 'd/romfs/x/y': b'2'}, 'both a file and a folder')):
            with self.subTest(files=files):
                with self.assertRaisesRegex(BuildError, msg): self.run_mods(self.zip('bad.zip', files))
        with self.assertRaisesRegex(BuildError, 'no such file'): self.run_mods(self.root / 'missing.zip')
        with self.assertRaisesRegex(BuildError, 'not a folder, a .zip'): self.run_mods(self.write('not.zip', b'plain text'))

    def test_romfs_layers_in_the_data_pack(self):
        a, b = self.root / 'A', self.root / 'B'
        for d in (a, b): (d / 'Data').mkdir(parents=True); (d / 'Data/f.bin').write_bytes(d.name.encode())
        prof = SimpleNamespace(package='org.nx2a.test', name='Test', id=TID, env=[], settings={}, requires=[])
        man = datapack.build(self.root / 'pack', profile=prof, version='v0', display='1.0.0', patched=None, romfs=None, shaders=None, romfs_mods=[a, b])
        env = (self.root / 'pack/env.txt').read_text()
        self.assertIn('DM_ROMFS_OVERLAY=/sdcard/Android/data/org.nx2a.test/files/RomFSmods/0:/sdcard/Android/data/org.nx2a.test/files/RomFSmods/1\n', env)
        self.assertEqual((self.root / 'pack/RomFSmods/1/Data/f.bin').read_bytes(), b'B'); self.assertEqual(man['files'], 2)
        self.assertIn('RomFSmods', datapack.OWNED)   # a port without mods leaves none behind on the device
        datapack.build(self.root / 'pack2', profile=prof, version='v0', display='1.0.0', patched=None, romfs=None, shaders=None)
        self.assertNotIn('DM_ROMFS_OVERLAY', (self.root / 'pack2/env.txt').read_text())

    def test_aspect_option(self):
        for s, want in (('21:9', 21 / 9), (' 43 : 18 ', 43 / 18), ('1.5:1', 1.5), ('0:9', None), ('21x9', None), ('100:1', None), ('', None)):
            with self.subTest(s=s): self.assertEqual(aspect_ratio(s), want)


if __name__ == '__main__':
    unittest.main()
