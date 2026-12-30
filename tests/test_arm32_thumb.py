"""The Thumb half of the mixed-mode program executed by t_arm32_xlate.c."""
from pathlib import Path
import os
import shutil
import struct
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT), str(ROOT / 'nxnative/dm/tools')]
import arm32_thumb as thumb
import nso_syms


needs_clang = unittest.skipUnless(shutil.which(os.environ.get('NX2A_CLANG') or 'clang'), 'needs clang (NX2A_CLANG)')   # thumb.records assembles with it


class Thumb(unittest.TestCase):
    @needs_clang
    def test_interworking(self):
        text = struct.pack('<9I', 0xe1a0400e, 0xfa000001, 0xe12fff14, 0,
                           0x3001b510, 0xe802f000, 0xbd103004, 0xe2800002, 0xe12fff1e)
        self.assertEqual(list(struct.iter_unpack('<4I', thumb.records(thumb.decode(text)))), [
            (16, 0, 0, 0xe92d4010), (18, 0, 0, 0xe2900001), (20, 2, 4, 28),
            (24, 0, 0, 0xe2900004), (26, 0, 0, 0xe8bd8010),
        ])

    @needs_clang
    def test_conditional_call_and_mov_pc(self):
        seen = {16: (2, 'it', 'eq'), 18: (2, 'blxeq', 'r5'), 20: (2, 'mov', 'pc, r6'), 22: (4, 'ldrd', 'r2, r3, [r1, #8]')}
        got = list(struct.iter_unpack('<4I', thumb.records(seen)))
        self.assertEqual(got, [(16, 0, 0, 0xe320f000), (18, 7, 0, 0), (18, 3, 2, 5), (20, 8, 0, 6), (22, 0, 0, 0xe1c120d8)])

    def test_other_writes_to_pc_are_refused(self):
        with self.assertRaisesRegex(ValueError, 'write to PC'): thumb.lower(2, 'add', 'pc, r1')

    def test_literal_is_not_a_thumb_entry(self):
        self.assertEqual(thumb.decode(struct.pack('<3I', 0xfa000000, 0, 0xe12fff1e)), {})


class Cuts(unittest.TestCase):
    """The profiles' CUTS (patches.py) on a 32-bit module: applied to the build they name, each only over the code it expects."""
    def module(self, nso, text, ro, data, bid):
        h = bytearray(0x100); h[:4] = b'NSO0'; h[0x40:0x50] = bytes.fromhex(bid); at, body = 0x100, b''
        for i, (seg, mem) in enumerate(((text, 0), (ro, 0x1000), (data, 0x2000))):
            packed = nso_syms.lz4.block.compress(seg, store_size=False)
            struct.pack_into('<III', h, 0x10 + i * 0x10, at, mem, len(seg)); struct.pack_into('<I', h, 0x60 + i * 4, len(packed)); at += len(packed); body += packed
        struct.pack_into('<I', h, 0xc, 7); struct.pack_into('<I', h, 0x3c, 0x40)
        nso.write_bytes(bytes(h) + body)

    def run_on(self, table, bid='ab' * 16):
        text, ro, data = struct.pack('<4I', 0xe3a00001, 0xe12fff1e, 0xe1a00000, 0xe12fff1e), b'ro!!', b'data'
        with tempfile.TemporaryDirectory() as t:
            nso = Path(t) / 'main'; self.module(nso, text, ro, data, bid); table_file = Path(t) / 'patches.py'; table_file.write_text(f'CUTS = {table!r}\n', encoding='utf-8')
            out = thumb.cut(str(nso), [str(table_file)], str(Path(t) / 'cut'))
            return nso_syms.load(out), nso_syms.load(nso), out == str(nso)

    def test_applied_to_its_build(self):
        cut, was, same = self.run_on({'ab' * 16: [(4, '1eff2fe1', '0000a0e1', 'return to nop')]})
        self.assertFalse(same); self.assertEqual(cut, was[:4] + bytes.fromhex('0000a0e1') + was[8:])

    @unittest.skipUnless(shutil.which('cc') or shutil.which('clang') or shutil.which('gcc'), 'needs a C compiler')
    def test_a_ports_extra_cuts(self):   # DM_PATCHES_EXTRA (a mod's code patch, a 60 fps config) reaches a 32-bit game's rewrite, and another one makes it run again
        from unittest.mock import patch
        from porter.upstream import game, nsp
        with tempfile.TemporaryDirectory() as t:
            t = Path(t); (t / 'exe').mkdir(); self.module(t / 'exe/main', struct.pack('<4I', 0xe3a00001, 0xe12fff1e, 0xe1a00000, 0xe12fff1e), b'ro!!', b'data', 'ab' * 16)
            profile = t / '0100000000AAA000'; profile.mkdir(); (profile / 'game.tsv').write_text('title_id\t0100000000AAA000\nmodules\tmain\narch\t32\n', encoding='utf-8')
            env = {k: v for k, v in os.environ.items() if k != 'DM_PATCHES_EXTRA'}; extra = t / 'mod.py'
            def rewrite():
                with patch.object(nsp.PROG, 'end') as end: nsp.rewrite(sys.executable, ROOT / 'nxnative', t / 'exe', t / 'patched', env, t / 'logs', game.Game(profile))
                return (t / 'patched/main.bin').read_bytes()[:16], 'reused' in str(end.call_args)
            plain = rewrite()[0]
            extra.write_text(f"CUTS = {{'{'ab' * 16}': [(8, '0000a0e1', '1eff2fe1', 'mod x')]}}\n", encoding='utf-8'); env['DM_PATCHES_EXTRA'] = str(extra)
            cut = plain[:8] + bytes.fromhex('1eff2fe1') + plain[12:]
            self.assertEqual([rewrite(), rewrite()], [(cut, False), (cut, True)])
            del env['DM_PATCHES_EXTRA']; self.assertEqual(rewrite(), (plain, False))

    def test_other_build_untouched(self):
        self.assertTrue(self.run_on({'cd' * 16: [(4, '1eff2fe1', '0000a0e1', 'return to nop')]})[2])

    def test_other_code_refused(self):
        with self.assertRaisesRegex(ValueError, '0x4'): self.run_on({'ab' * 16: [(4, '00000000', '0000a0e1', 'return to nop')]})


if __name__ == '__main__': unittest.main()
