# UE3 wide package framing, based on seedds/nxnative commit
# 56d340099b650be2fb9e00a504321cd4b217e728; MIT notice in shader_split.py.
import os
import struct
from pathlib import Path

TAG = b'\xc1\x83\x2a\x9e'

def shader_blocks(path):
    """Return (decoded size, prefix size, blocks) for a wide compressed package."""
    size = os.path.getsize(path)
    with open(path, 'rb') as f:
        head = f.read(0x6c)
        if len(head) < 0x6c or head[:4] != TAG or not 0 < struct.unpack_from('<H', head, 4)[0] < 0x8000: return None
        flags, count = struct.unpack_from('<II', head, 0x64)
        if flags != 0x10 or count > 10000: return None
        regions = []
        for _ in range(count):
            raw = f.read(4)
            if len(raw) != 4: raise ValueError(f'{path}: short region name length')
            n = struct.unpack('<I', raw)[0]
            if not 1 <= n <= 1024: raise ValueError(f'{path}: invalid region name length')
            name = f.read(n)
            h = f.read(36)
            if len(name) != n or name[-1:] != b'\0' or len(h) != 36: raise ValueError(f'{path}: short region header')
            ro, rn, so, sn, chunks = struct.unpack('<4QI', h)
            if chunks > 1000000 or so + sn > size: raise ValueError(f'{path}: invalid region bounds')
            table = f.read(chunks * 32)
            if len(table) != chunks * 32: raise ValueError(f'{path}: short chunk directory')
            regions.append((name[:-1], ro, rn, so, sn, list(struct.iter_unpack('<4Q', table))))
        if not regions: return None
        prefix = regions[0][3]
        if prefix < f.tell(): raise ValueError(f'{path}: region overlaps directory')
        blocks, previous_raw, previous_stored = [], regions[0][1], prefix
        for name, ro, rn, so, sn, chunks in regions:
            if ro != previous_raw or so != previous_stored: raise ValueError(f'{path}: non-contiguous regions')
            rawpos, storedpos = ro, so
            for cr, un, co, cn in chunks:
                if cr != rawpos or co != storedpos or co + cn > so + sn: raise ValueError(f'{path}: inconsistent chunk offsets')
                f.seek(co); header = f.read(32)
                if len(header) != 32: raise ValueError(f'{path}: short chunk header')
                tag, bs, cs, us = struct.unpack('<4Q', header)
                if tag != 0x9e2a83c1 or not bs or us != un: raise ValueError(f'{path}: invalid wide chunk header')
                num = (us + bs - 1) // bs
                if num > (cn - 32) // 16: raise ValueError(f'{path}: invalid block table')
                table = f.read(num * 16)
                if len(table) != num * 16: raise ValueError(f'{path}: short block table')
                pos, rawsum, storedsum = co + 32 + num * 16, 0, 0
                for c, u in struct.iter_unpack('<2Q', table):
                    if not c or u != min(bs, us - rawsum) or pos + c > co + cn: raise ValueError(f'{path}: invalid block size')
                    blocks.append((pos, c, u)); pos += c; storedsum += c; rawsum += u
                if storedsum != cs or rawsum != us or pos != co + cn: raise ValueError(f'{path}: chunk size mismatch')
                rawpos += un; storedpos += cn
            if rawpos != ro + rn or storedpos != so + sn: raise ValueError(f'{path}: region size mismatch')
            previous_raw, previous_stored = rawpos, storedpos
        if previous_stored != size: raise ValueError(f'{path}: trailing package bytes')
        return prefix + sum(r[2] for r in regions), prefix, blocks
    return None

def packages(romfs):
    for p in sorted(p for p in Path(romfs).rglob('*') if p.is_file()):
        region = shader_blocks(p)
        if region is not None: yield p, region
