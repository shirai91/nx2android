"""NXRF producer, native consumer and resumable transport, with synthetic data only."""
import hashlib
import os
from pathlib import Path
import shutil
import struct
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
HOST = ROOT / 'nxnative/dm/host'
sys.path.insert(0, str(ROOT))
from porter import cli, datapack, pipeline, romfs_image
from porter.adb import Adb, AdbError
from porter.upstream import BuildError


class Image(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.work = Path(tmp.name)
        self.src, self.mod, self.pack = (self.work / s for s in ('source', 'mod', 'pack'))
        (self.src / 'D/child').mkdir(parents=True)
        (self.src / 'D/a').write_bytes(b'base')
        (self.src / 'D/b').write_bytes(b'other')
        (self.src / 'empty').touch()
        (self.mod / 'D').mkdir(parents=True)
        (self.mod / 'D/b').write_bytes(b'mod')
        (self.mod / 'D/c').write_bytes(b'extra')
        (self.work / 'aoc/1').mkdir(parents=True)
        (self.work / 'aoc/1/file').write_bytes(b'dlc')

    def build(self, **kw):
        profile = SimpleNamespace(name='Demo', id='1', package='org.example.demo', env=[], settings={}, requires=[])
        return datapack.build(self.pack, profile=profile, version='v1', display='1', patched=None,
                              romfs=self.src, shaders=None, romfs_mods=[self.mod], aoc=self.work / 'aoc', **kw)

    def image(self, **kw):
        man = self.build(container=True, **kw)
        name = man['image']['name']
        path = self.pack / 'RomFS' / name
        self.assertEqual(datapack.romfs_sizes(self.pack), {name: path.stat().st_size})
        self.assertEqual(name, f'romfs-{hashlib.sha256(path.read_bytes()).hexdigest()}.nxrf')
        self.assertIn('DM_ROMFS_IMAGE=' + name, (self.pack / 'env.txt').read_text())
        self.assertEqual(man['bytes'], path.stat().st_size + 11)
        self.assertEqual(man['parts']['RomFS']['files'], 1)
        return path

    def test_opt_in_and_reuse(self):
        self.build()  # switching from hard-linked loose files must not invalidate the new cache
        events = []
        first = self.image(image_progress=lambda *args: events.append(args))
        self.assertEqual(events[-1], (first.stat().st_size,) * 2)
        self.assertEqual((self.pack / 'RomFSmods/0/D/b').read_bytes(), b'mod')
        self.assertEqual((self.pack / 'aoc/1/file').read_bytes(), b'dlc')
        with patch.object(datapack, 'link_or_copy', wraps=datapack.link_or_copy) as link:
            self.assertEqual(self.image(), first)
            self.assertIn(first, [call.args[0] for call in link.call_args_list])
        changed = self.src / 'D/a'
        changed.write_bytes(b'edit')
        os.utime(changed, (1000, 1000))
        self.assertNotEqual(self.image(), first)
        self.assertFalse(first.exists())
        self.assertNotIn('image', self.build())
        self.assertNotIn('DM_ROMFS_IMAGE', (self.pack / 'env.txt').read_text())
        self.assertEqual(datapack.romfs_sizes(self.pack), {'D/a': 4, 'D/b': 5, 'empty': 0})

    def test_failed_pack_preserves_previous(self):
        old = self.image()
        (self.src / 'D/new').write_bytes(b'new')
        with patch.object(shutil, 'disk_usage', return_value=SimpleNamespace(free=0)):
            with self.assertRaises(BuildError): self.image()
        self.assertTrue(old.exists())

    def test_cli(self):
        for extra in ([], ['--romfs-container']):
            args = cli._parser().parse_args(['port', 'demo', *extra])
            self.assertEqual(pipeline.Options.from_args(args).romfs_container, bool(extra))

    @unittest.skipUnless(sys.platform == 'darwin' and shutil.which('cc'), 'Darwin host HLE')
    def test_hle(self):
        (self.work / 'game_profile.h').write_text('#define DM_GAME_PROGRAM_ID 1ull\n')
        exe = self.work / 'hle'
        subprocess.run(['cc', '-O1', '-I', HOST, '-I', self.work, '-o', exe, ROOT / 'tests/romfs_image_hle.c',
                        HOST / 'tests/t_fs_stub.c', HOST / 'hle_bigstack.c'], check=True)
        p = self.image()
        for mode in ('0', '1'):
            env = dict(os.environ, DM_FS_RO_DIRFD=mode, DM_FS_RO_DIRCOUNT_ONCE=mode)
            trace = self.work / 'reads.tsv'
            if mode == '1':
                env.update(DM_FSLOG=str(trace), DM_FSLOG_HASH='1')
            r = subprocess.run([exe, p.parent, p.name, self.mod], capture_output=True, timeout=30, env=env)
            self.assertEqual(r.returncode, 0, r.stderr.decode())
            if mode == '1':
                paths = {line.split('\t')[1] for line in trace.read_text().splitlines()}
                self.assertEqual(paths, {'plain:/D//a', 'plain:/D/a', 'plain:/D/b', 'alias:/D//./a', 'rom:/D/b'})

    @unittest.skipUnless(os.name == 'posix' and shutil.which('cc'), 'POSIX pread')
    def test_reader_validates_index_and_64_bit_offsets(self):
        exe = self.work / 'read'
        subprocess.run(['cc', '-I', HOST, '-o', exe, '-x', 'c', '-'], input=b"""
#include "romfs_image.h"
int main(int argc, char **argv) {
    nxrf_image im;
    if (!nxrf_load(&im, argv[1])) return 1;
    if (argc == 2) return 0;
    const nxrf_entry *e = nxrf_find(&im, argv[2]);
    char b;
    return !e || !nxrf_file(e) || !nxrf_read(im.fd, &b, 1, e->start) || b != 'z';
}
""", check=True)
        p = self.image()
        raw = p.read_bytes()
        subprocess.run([exe, p], check=True)
        for broken in (raw[:-1], raw[:8], raw + b'x', raw.replace(b'NXRF', b'XXXX'), raw.replace(b'a\0b\0', b'b\0a\0'),
                       raw.replace(b'child\0', b'ch/ld\0'), raw[:40] + bytes(8) + raw[48:],
                       raw[:112] + b'\xff'*8 + raw[120:]):
            p.write_bytes(broken)
            self.assertEqual(subprocess.run([exe, p]).returncode, 1)
        # Reject a directory cycle even with a matching index checksum.
        from xxhash import xxh3_64_intdigest
        header, entry = romfs_image.HEADER, romfs_image.ENTRY
        _, _, count, _, data, _ = header.unpack_from(raw)
        broken = bytearray(raw)
        struct.pack_into('<I', broken, header.size + entry.size + 4, 2)  # node 1 claims itself as its parent
        struct.pack_into('<Q', broken, data - 8, xxh3_64_intdigest(broken[header.size:data-8]))
        p.write_bytes(broken)
        self.assertEqual(subprocess.run([exe, p]).returncode, 1)
        broken = bytearray(raw)
        broken[header.size + entry.size * count] ^= 1  # corrupt the table alone
        p.write_bytes(broken)
        self.assertEqual(subprocess.run([exe, p]).returncode, 1)

        # A sparse image keeps this test small even with a file beyond the 4 GiB boundary.
        names = b'\0file\0z\0'
        length = (1 << 32) + 9
        rows = bytearray(entry.pack(0, 0, 1, 2) + entry.pack(1, 1, 0, length) + entry.pack(6, 1, length, 1))
        blocks, total = romfs_image.index_blocks(rows, names, length + 1)
        with p.open('wb') as f:
            f.writelines(blocks)
            f.seek(total - 1)
            f.write(b'z')
        subprocess.run([exe, p, 'z'], check=True)

    @unittest.skipUnless(os.name == 'posix' and shutil.which('cc'), 'POSIX pread')
    def test_hash_collisions_and_exact_paths(self):
        # Same basename in different parents. Force matching fingerprints and a wrapped
        # probe chain to exercise the comparison even without a natural XXH3 collision.
        exe = self.work / 'collisions'
        subprocess.run(['cc', '-I', HOST, '-o', exe, '-x', 'c', '-'], input=b"""
#include <assert.h>
#include "romfs_image.h"
int main(int argc, char **argv) {
    nxrf_image im;
    assert(nxrf_load(&im, argv[1]));
    assert(nxrf_find(&im, "/") == im.entries);
    const nxrf_entry *right = nxrf_find(&im, "/D/a"), *other = nxrf_find(&im, "E/a");
    assert(right && other && right != other);
    assert(nxrf_find(&im, argv[2]) == nxrf_find_tree(&im, argv[2]) && nxrf_find(&im, argv[2]));
    assert(!nxrf_find(&im, "d/a") && !nxrf_find(&im, "D/A") && !nxrf_find(&im, "D/a/missing"));
    nxrf_slot slots[2];
    im.slots = slots;
    im.mask = 1;
    uint64_t hash = XXH3_64bits("D/a", 3);
    unsigned first = hash & 1;
    slots[first] = (nxrf_slot){other - im.entries, hash >> 32};
    slots[first ^ 1] = (nxrf_slot){right - im.entries, hash >> 32};
    assert(nxrf_find(&im, "D/a") == right);
    slots[first ^ 1] = (nxrf_slot){0};
    assert(!nxrf_find(&im, "D/a"));
    slots[first ^ 1] = slots[first]; // no empty slot: bounded probe, then tree search
    assert(nxrf_find(&im, "D/a") == right && !nxrf_find(&im, "no such path"));
    slots[first].node = UINT32_MAX;
    assert(nxrf_find(&im, "D/a") == right);
    free(im.entries); close(im.fd);
}
""", check=True)
        (self.src / 'E').mkdir()
        (self.src / 'E/a').write_bytes(b'other')
        name = 'E/测试' + 'x' * 230
        (self.src / name).touch()
        subprocess.run([exe, self.image(), name], check=True)

    @unittest.skipUnless(sys.platform == 'darwin' or (sys.platform.startswith('linux') and shutil.which('sha256sum')), 'POSIX shell, stat and SHA-256')
    def test_stream_resume(self):
        class Shell(Adb):
            def cmd(self, *args):
                script = args[-1]
                if sys.platform == 'darwin':
                    script = script.replace('stat -c %s', 'stat -f %z').replace('sha256sum ', 'shasum -a 256 ')
                return ['sh', '-c', script]
        a = Shell('adb', log=lambda s: None)
        p, dst = self.image(), self.work / 'on device'
        raw = p.read_bytes()
        def stop(done): raise AdbError('interrupted')
        with self.assertRaisesRegex(AdbError, 'interrupted'): a.push_image(p, str(dst), 50, 0, stop)
        self.assertEqual(dst.read_bytes(), raw[:50])
        for prefix, start in ((raw[:50], 100), (b'!' * 50, 50)):
            dst.write_bytes(prefix)
            events = []
            a.push_image(p, str(dst), 50, 50, events.append)
            self.assertEqual(events[0], start)
            self.assertEqual(dst.read_bytes(), raw)
