"""Synthetic embedded and archived Media.Vision shaders."""
import importlib.util
import os
from pathlib import Path
import struct
import sys
import tempfile
import unittest

import lz4.block

TOOLS = Path(__file__).resolve().parents[1] / 'nxnative/dm/gfx/tools'
sys.path.insert(0, str(TOOLS))


class InlineShaders(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        os.environ.setdefault('DM_GAME', '0100000000010000')
        spec = importlib.util.spec_from_file_location('split_inline_under_test', TOOLS / 'shader_split.py')
        cls.split = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(cls.split)

    def sections(self, stage):
        code = bytearray(0x100)
        code[:4] = self.split.CS_MAGIC if stage == 'cs' else self.split.GFX_MAGIC
        struct.pack_into('<I', code, 0x30, (1 if stage == 'vs' else 5) << 10)
        control = bytearray(0x880)
        control[:4] = self.split.CTL_MAGIC
        struct.pack_into('<I', control, 0x20, len(control))
        struct.pack_into('<I', control, 0x704, len(code))
        return bytes(control), bytes(code)

    def test_nx_shaders_embedded_in_main(self):
        blob = bytearray(b'NXFS' + bytes(0x40))
        expected = []
        for stage, magic in (('vs', b'NXVS'), ('ps', b'NXFS'), ('cs', b'NXCS')):
            control, code = self.sections(stage)
            padding = bytes(0x28)
            code_at = 0x40 + len(control) + len(padding)
            header = struct.pack('<4s6I', magic, code_at + len(code), 0, 0x40,
                                 len(control) + len(padding), code_at, len(code))
            expected.append((f'main#NX@{len(blob):#x}', stage, control, code))
            record = header.ljust(0x40, b'\0') + control + padding + code
            blob.extend(record)
        blob.extend(record[:-1])
        self.assertEqual(self.split.embedded_nx_shaders(bytes(blob), 'main'), expected)

    def test_wide_mvgl_pair_and_bounded_entry(self):
        nodes = bytes(16)
        labels = bytes(128)
        records = bytearray()
        payload = bytearray()
        keys = []
        for idx, (stage, magic, name) in enumerate((('vs', b'NXVS', b'material_vp'), ('ps', b'NXFS', b'material_fp'))):
            control, code = self.sections(stage)
            code_at = 0x40 + len(control) + 16
            header = struct.pack('<4s6I', magic, code_at + len(code), 0, 0x40, len(control) + 16, code_at, len(code))
            shader = header.ljust(0x40, b'\0') + control + bytes(16) + code
            body = lz4.block.compress(shader, store_size=False) if idx == 0 else shader
            nodes += struct.pack('<4I', 0, idx, 0, 0)
            labels += (b'shad' + name).ljust(128, b'\0')
            records.extend(struct.pack('<QII', len(payload), len(shader), len(body)))
            payload.extend(body)
            keys.append(self.split.skey(control, code))
        start = 32 + len(nodes) + len(labels) + len(records)
        header = struct.pack('<4sIIIQQ', b'MDB1', 3, 3, 2, start, start + len(payload))
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'archive.nx64.mvgl'
            path.write_bytes(header + nodes + labels + records + payload)
            _, found, pairs, _ = self.split.scan_file((str(path), path.name))
            self.assertEqual(set(found), set(keys))
            self.assertEqual(pairs, {tuple(keys)})

            struct.pack_into('<Q', records, 0, len(payload))
            path.write_bytes(header + nodes + labels + records + payload)
            with self.assertRaisesRegex(SystemExit, 'material_vp: invalid shader member range'):
                self.split.scan_file((str(path), path.name))



class UnrealInlineLz4(unittest.TestCase):
    """ASTRONEER's inline version 11 pak (uepak.inline_set): each shader in a .uexp or the global shader cache is an LZ4 block, its i32 length in front of the token"""
    @classmethod
    def setUpClass(cls):
        os.environ.setdefault('DM_GAME', '0100000000010000')
        spec = importlib.util.spec_from_file_location('split_ue_lz4_under_test', TOOLS / 'shader_split.py')
        cls.split = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(cls.split)

    def record(self, tag, stage, name):
        control, code = InlineShaders.sections(self, stage)
        head = b'LSLG' + tag + b'\0\0\0\0\x01\0' + name + b'\0'
        return head + struct.pack('<I', len(code)) + code + struct.pack('<I', len(control)) + control + bytes(24), control, code

    def test_lz4_records_short_and_long_first_literals(self):
        self.split.red = lambda m: self.fail(m)
        blob, want = bytearray(b'\x11' * 37), []
        for tag, stage, name in ((b'SV', 'vs', b''), (b'SP', 'ps', b'in_texcoord0'), (b'SC', 'cs', b'')):
            rec, control, code = self.record(tag, stage, name)
            block = lz4.block.compress(rec, store_size=False)   # literal runs under and over 15 bytes: token 0x?? or 0xf? with extra length bytes before LSLG
            at = len(blob) + 4
            blob += struct.pack('<i', len(block)) + block + b'\x22' * 9
            want.append((f'x#UE{at:x}', stage, control, code))
        out = []
        self.split.ue_inline_shaders(bytes(blob), 'x', out)
        self.assertEqual(out, want)

    def test_truncated_block_is_skipped(self):
        rec, _, _ = self.record(b'SV', 'vs', b'')
        block = lz4.block.compress(rec, store_size=False)
        out = []
        self.split.ue_inline_shaders(struct.pack('<i', len(block)) + block[:-40], 'x', out)
        self.assertEqual(out, [])


class UnrealInlineRomfs(unittest.TestCase):
    """uepak.inline_set: inline version 11 paks are decided for the whole RomFS. A game whose shader code archive is in one pak keeps the decode step for a second
    Zlib pak or a _P.pak with an open index and no .ushaderbytecode of its own"""
    def setUp(self):
        import uepak
        self.uepak = uepak; uepak._INLINE.clear()
        self.d = tempfile.TemporaryDirectory(); self.addCleanup(self.d.cleanup)
        self.orig = uepak._inline_candidate; self.addCleanup(setattr, uepak, '_inline_candidate', self.orig)

    def pak(self, name):
        ft = bytearray(0xDD); struct.pack_into('<II', ft, 21, self.uepak.PAK_MAGIC, 11)   # a version 11 footer (pak_version reads only that)
        p = Path(self.d.name) / name; p.write_bytes(bytes(16) + bytes(ft)); return str(p)

    def test_one_archive_keeps_every_pak_on_the_decode_step(self):
        chunk, patch, archive = self.pak('pakchunk1-Switch.pak'), self.pak('pakchunk0-Switch_0_P.pak'), self.pak('pakchunk0-Switch.pak')
        self.uepak._inline_candidate = lambda p: p != archive   # only the first chunk holds a .ushaderbytecode
        self.assertEqual(self.uepak.inline_set([chunk, patch, archive]), frozenset())
        self.assertEqual(self.uepak.inline_paks(self.d.name), frozenset())
        self.assertEqual(self.uepak.unreal_paks(self.d.name, legacy=True), [])

    def test_all_inline(self):
        a, b = self.pak('pakchunk0-Switch.pak'), self.pak('pakchunk1-Switch.pak')
        seen = []
        self.uepak._inline_candidate = lambda p: seen.append(p) or True
        self.assertEqual(self.uepak.inline_set([a, b]), frozenset({a, b}))
        self.assertEqual(self.uepak.inline_set([b, a]), frozenset({a, b}))
        self.assertEqual(len(seen), 2)   # cached: each index parsed once
        self.assertEqual(self.uepak.unreal_paks(self.d.name, legacy=True), [a, b])


if __name__ == '__main__':
    unittest.main()
