#!/usr/bin/env python3
"""pipeline_seed.py: devices' pipeline records (vk_pipelines.bin) merged into one starter list for a port (porter port --pipelines FILE, packed as
vk_pipelines.seed.bin). The prewarm builds its pipelines at start before the game meets them, so a first play, a new install or another device draws places
other runs have seen without a pipeline compile in the frame (20-35 ms each on Adreno).

  python devtools/pipeline_seed.py OUT.bin RECORD.bin [RECORD.bin ...]

Records of earlier hosts are converted as the host converts them (gfx_vk_exec_pipelines.inc pipe_upgrade): PPE3 (1000-byte keys, no alpha test), PPE2
(992-byte keys, no gs_split) and PPE1 (no debug_mode either). Every key is kept once, and a key that does not decode sanely (more colour targets or vertex attributes than a pipeline has) is left out:
that would mean the offsets below no longer match the host's pkey.
"""
import struct, sys
from pathlib import Path

MAGIC = {b'PPE1': 1, b'PPE2': 2, b'PPE3': 3, b'PPE4': 4}
KEY4 = 1008   # sizeof(pkey) of a PPE4 host (the host's _Static_assert pins it, with debug_mode at 56, gs_split at 944, um at 952, atest at 1000)
KEY3 = 1000   # a PPE3 key: a PPE4 key without atest / aref
SIZE = {1: 992, 2: 992, 3: KEY3, 4: KEY4}


def upgrade(ver, rec):
    """one record of a PPE<ver> file as a PPE4 key (bytes; the alpha test off in older records)"""
    if ver == 4: return rec
    n = bytearray(KEY4)
    if ver == 3: n[0:KEY3] = rec
    elif ver == 2: n[0:944] = rec[0:944]; n[952:1000] = rec[944:992]
    else: n[0:56] = rec[0:56]; n[60:944] = rec[56:940]; n[952:1000] = rec[944:992]
    return bytes(n)


# offsets of a few PPE4 fields (the same in PPE3), for the sanity check: 24 bytes of shader keys, then uint32 fields (pkey in gfx_vk_exec_pipelines.inc)
U = lambda i: 24 + 4 * i
NATTR, NBIND, NCOL, SAMPLES = U(9 + 12), U(9 + 12 + 65), U(9 + 12 + 65 + 69), U(9 + 12 + 65 + 69 + 10)


def sane(k):
    g = lambda off: struct.unpack_from('<I', k, off)[0]
    return g(NATTR) <= 16 and g(NBIND) <= 17 and g(NCOL) <= 8 and g(SAMPLES) in (0, 1, 2, 4, 8, 16) and any(k[0:8])


def read(path):
    b = Path(path).read_bytes()
    if len(b) < 8 or b[:4] not in MAGIC: raise SystemExit(f'{path}: not a pipeline record (no PPE1/PPE2/PPE3/PPE4 header)')
    ver, ks = MAGIC[b[:4]], struct.unpack_from('<I', b, 4)[0]
    if ks != SIZE[ver]: raise SystemExit(f'{path}: PPE{ver} with {ks}-byte keys, expected {SIZE[ver]}')
    n = (len(b) - 8) // ks
    return ver, [upgrade(ver, b[8 + i * ks: 8 + (i + 1) * ks]) for i in range(n)]


def main(argv):
    if len(argv) < 3: raise SystemExit(__doc__)
    out, seen, keys = Path(argv[1]), set(), []
    for p in argv[2:]:
        ver, recs = read(p); new = bad = 0
        for k in recs:
            if not sane(k): bad += 1; continue
            if k in seen: continue
            seen.add(k); keys.append(k); new += 1
        print(f'{p}: PPE{ver}, {len(recs):,} records, {new:,} new keys' + (f', {bad:,} that do not decode (left out)' if bad else ''))
    out.write_bytes(b'PPE4' + struct.pack('<I', KEY4) + b''.join(keys))
    print(f'{out}: {len(keys):,} pipelines ({out.stat().st_size:,} bytes)')


if __name__ == '__main__':
    main(sys.argv)
