"""svc QueryMemory of host memory outside the guest reports the whole free gap (hle_svc.c free_gap)"""
import shutil, subprocess, tempfile, unittest
from pathlib import Path
ROOT = Path(__file__).resolve().parents[1]


class QueryGap(unittest.TestCase):
    @unittest.skipUnless(shutil.which('cc'), 'a host C compiler is required')
    def test_whole_gaps(self):
        src = (ROOT / 'nxnative/dm/host/hle_svc.c').read_text(encoding='utf-8')
        a = src.index('static uint64_t free_gap('); fn = src[a:src.index('\n}', a) + 2]
        with tempfile.TemporaryDirectory() as tmp:
            c = Path(tmp, 'gap.c'); c.write_text((ROOT / 'tests/query_gap_harness.c').read_text(encoding='utf-8').replace('/* FREE_GAP */', fn), encoding='utf-8')
            subprocess.run(['cc', '-std=gnu11', '-Wall', '-Werror', str(c), '-o', str(Path(tmp, 'gap'))], check=True)
            subprocess.run([str(Path(tmp, 'gap'))], check=True, stdout=subprocess.DEVNULL)


if __name__ == '__main__':
    unittest.main()
