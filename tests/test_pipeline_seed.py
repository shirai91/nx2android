"""devtools/pipeline_seed.py: devices' pipeline records merged into a starter list (porter port --pipelines), and the host's PPE1 / PPE2 / PPE3 conversion it
mirrors (gfx_vk_exec_pipelines.inc pipe_upgrade): each field lands where a PPE4 host's pkey has it, and every key is kept once."""
import re
import struct
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'devtools'))
import pipeline_seed as ps  # noqa: E402


def key(ver, shader, ncol, nattr, samples):
    """a record of a PPE<ver> host with a few fields set (the rest 0, as the host memsets its keys)"""
    u32 = 231 if ver >= 3 else 230 if ver == 2 else 229   # uint32 fields before um: debug_mode (PPE2) and gs_split (PPE3) were added
    f = [0] * u32
    first = 9 if ver >= 2 else 8   # topo .. bias_en (+ debug_mode)
    f[first + 12] = nattr; f[first + 12 + 65 + 69] = ncol; f[first + 12 + 65 + 69 + 10] = samples
    body = struct.pack('<3Q', shader, 0, 0) + struct.pack(f'<{u32}I', *f)
    body += b'\0' * (-len(body) % 8)   # the padding before the uint64 um / im
    body += struct.pack('<6Q', 0x11, 0, 0, 0x22, 0, 0)
    return body + (b'\0' * 8 if ver >= 4 else b'')   # PPE4: atest, aref (alpha test off)


class PipelineSeed(unittest.TestCase):
    def test_sizes_match_the_host(self):   # the host's _Static_assert and PIPE_MAGIC say the same as this tool
        src = (ROOT / 'nxnative/dm/android/gfx_vk_exec_pipelines.inc').read_text(encoding='utf-8')
        self.assertIn('sizeof(pkey) == 1008', src); self.assertIn('0x34455050u', src)
        self.assertEqual(len(key(1, 1, 1, 1, 1)), 992); self.assertEqual(len(key(2, 1, 1, 1, 1)), 992); self.assertEqual(len(key(3, 1, 1, 1, 1)), ps.KEY3)
        self.assertEqual(len(key(4, 1, 1, 1, 1)), ps.KEY4)
        self.assertTrue(re.search(r'debug_mode\) == 56 .*gs_split\) == 944 .*um\) == 952 .*\n.*atest\) == 1000', src))

    def test_the_host_checks_keys_as_sane_does(self):   # pipe_load leaves out what sane() refuses: build_pipeline loops into fixed stack arrays
        src = (ROOT / 'nxnative/dm/android/gfx_vk_exec_pipelines.inc').read_text(encoding='utf-8')
        self.assertIn('if (!k.key[0] || k.nattr > 16 || k.nbind > 17 || k.ncol > 8 || k.samples > 16 || (k.samples & (k.samples - 1))) { (*bad)++; continue; }', src)
        self.assertTrue(re.search(r'attr\[16\];.*\n.*bind\[17\];.*\n.*cfmt\[8\]', src))
        for s, ok in ((0, True), (1, True), (3, False), (16, True), (32, False)):
            self.assertEqual(ps.sane(key(4, 1, 1, 1, s)), ok, s)

    def test_old_records_land_where_ppe4_keeps_them(self):
        for ver in (1, 2, 3):
            k = ps.upgrade(ver, key(ver, 0xabc, ncol=3, nattr=5, samples=4))
            self.assertEqual(k, key(4, 0xabc, ncol=3, nattr=5, samples=4), f'PPE{ver}')
            self.assertTrue(ps.sane(k))

    def test_merge_keeps_each_key_once_and_drops_what_does_not_decode(self):
        with tempfile.TemporaryDirectory() as t:
            a, b, out = Path(t) / 'a.bin', Path(t) / 'b.bin', Path(t) / 'seed.bin'
            a.write_bytes(b'PPE1' + struct.pack('<I', 992) + key(1, 1, 1, 2, 1) * 3 + key(1, 2, 1, 2, 1))
            bad = bytearray(key(2, 9, 1, 2, 1)); struct.pack_into('<I', bad, ps.NCOL, 77)   # 77 colour targets: not a key
            b.write_bytes(b'PPE2' + struct.pack('<I', 992) + key(2, 2, 1, 2, 1) + key(2, 3, 1, 2, 1) + bytes(bad))
            ps.main(['x', str(out), str(a), str(b)])
            d = out.read_bytes()
            self.assertEqual(d[:8], b'PPE4' + struct.pack('<I', ps.KEY4))
            got = [d[8 + i * ps.KEY4: 8 + (i + 1) * ps.KEY4] for i in range((len(d) - 8) // ps.KEY4)]
            self.assertEqual([struct.unpack_from('<Q', k)[0] for k in got], [1, 2, 3])

    def test_porter_refuses_a_file_that_is_not_a_record(self):
        sys.path.insert(0, str(ROOT))
        from porter import pipeline
        src = (ROOT / 'porter/pipeline.py').read_text(encoding='utf-8')
        self.assertIn("'vk_pipelines.seed.bin': self.o.pipelines", src)
        self.assertIn('pipelines', {f.name for f in __import__('dataclasses').fields(pipeline.Options)})


if __name__ == '__main__':
    unittest.main()
