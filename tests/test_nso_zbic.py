"""ZBIC modules stored again without compression (porter/nso_zbic.py) and the decoder (porter/zbic_dec.py). The ZBIC frames are made here: Zstandard's own frames with each table
description written in ZBIC's coding. No game assets."""
import hashlib
from pathlib import Path
import random
import struct
import tempfile
import unittest

from porter import nso_zbic, zbic_dec

zstd = zbic_dec.zstd_mod()


def read_table(b):
    """a Zstandard table description (RFC 8878, 4.1.1) → (table log, counts, bytes)"""
    v = int.from_bytes(b[:80], 'little'); log = (v & 15) + 5; at = 4; left = (1 << log) + 1; out = []
    while left > 1:
        width = left.bit_length(); short = (1 << width) - 1 - left; low = v >> at & (1 << width - 1) - 1
        if low < short: c = low; at += width - 1
        else:
            c = v >> at & (1 << width) - 1; at += width
            if c >= 1 << width - 1: c -= short
        out.append(c - 1); left -= abs(c - 1)
        if c == 1:
            while True:
                n = v >> at & 3; at += 2; out += [0] * n
                if n < 3: break
    return log, out, (at + 7) // 8


def bic(log, norm):
    """a ZBIC table description: the digits of zbic_dec.counts(), written last to first"""
    low = int(-1 in norm); last = len(norm) - 1; n = 1 << last.bit_length(); sums = [0]
    for i in range(n): sums.append(sums[-1] + (norm[i] + low if i <= last else 0))
    digits = [(last - 1, 52), (log - 5, 8), (sums[n] - (last + 2 if low else 1), 1 << log)]; todo = [(0, n)]
    while todo:
        lo, hi = todo.pop(); mid = (lo + hi) // 2
        if hi - lo < 2 or sums[lo] == sums[hi]: continue
        digits.append((sums[mid] - sums[lo], sums[hi] - sums[lo] + 1)); todo += (lo, mid), (mid, hi)
    if sums[1]: digits.append((0, sums[1] + 1))
    state = 0; out = bytearray()
    for d, radix in reversed(digits):
        while state * radix + d >= 1 << 48: out.append(state & 255); state >>= 8
        state = state * radix + d
    while state: out.append(state & 255); state >>= 8
    return bytes([low << 7 | len(out)]) + out


def pack(data, level=3):
    """data as a ZBIC frame, and how many table descriptions it has"""
    f = zstd.compress(data, options={zstd.CompressionParameter.compression_level: level, zstd.CompressionParameter.checksum_flag: 1}); tables = 0
    one = f[4] >> 5 & 1; at = 5 + (not one) + (one, 2, 4, 8)[f[4] >> 6]; out = [b'ZBIC', f[4:at]]; last = 0
    while not last:
        h = int.from_bytes(f[at:at + 3], 'little'); at += 3; last, kind, n = h & 1, h >> 1 & 3, h >> 3; b = f[at:at + (1 if kind == 1 else n)]; at += len(b)
        if kind == 2:
            form = b[0] >> 2 & 3
            if b[0] & 3 < 2: head = (1, 2, 1, 3)[form]; p = head + (1 if b[0] & 3 else int.from_bytes(b[:head], 'little') >> (4 if form & 1 else 3)); new = b[:p]
            else:
                head, width = ((3, 10), (3, 10), (4, 14), (5, 18))[form]; v = int.from_bytes(b[:head], 'little'); size = v >> 4 + width; p = head + size; lit = b[head:p]
                if b[0] & 3 == 2 and lit[0] < 128:
                    log, norm, used = read_table(lit[1:]); w = bic(log, norm) + lit[1 + used:1 + lit[0]]; lit = bytes([len(w)]) + w + lit[1 + lit[0]:]; tables += 1
                new = (v & (1 << 4 + width) - 1 | len(lit) << 4 + width).to_bytes(head, 'little') + lit
            if b[p]:
                k = 1 if b[p] < 128 else 2 if b[p] < 255 else 3; modes = b[p + k]; new += b[p:p + k + 1]; p += k + 1
                for s in (6, 4, 2):
                    if modes >> s & 3 == 1: new += b[p:p + 1]; p += 1
                    if modes >> s & 3 == 2: log, norm, used = read_table(b[p:]); new += bic(log, norm); p += used; tables += 1
            b = new + b[p:]; n = len(b)
        out += struct.pack('<I', last | kind << 1 | n << 3)[:3], b
    return b''.join(out) + f[at:], tables


def words(n, seed=1):
    r = random.Random(seed); w = [r.randbytes(r.randint(2, 9)) for _ in range(300)]; b = b''
    while len(b) < n: b += b''.join(w[min(299, int(r.expovariate(.02)))] + bytes([int(r.expovariate(.1)) & 255]) for _ in range(500))
    return b[:n]


SEGS = (words(300000), words(20000, 2), words(900, 3))


def nso(segs=SEGS, flags=0xbf):
    d = bytearray(0x118); d[:4] = b'NSO0'; struct.pack_into('<I', d, 0xc, flags); mem = 0
    for i, s in enumerate(segs):
        c = pack(s)[0] if flags >> i & 1 else s
        struct.pack_into('<III', d, 0x10 + 0x10 * i, len(d), mem, len(s)); struct.pack_into('<I', d, 0x60 + 4 * i, len(c)); d[0xa0 + 0x20 * i:0xc0 + 0x20 * i] = hashlib.sha256(s).digest()
        d += c; mem += 0x1000
    return bytes(d)


class Decoder(unittest.TestCase):
    def test_a_table_keeps_its_counts_in_both_codings(self):
        r = random.Random(7)
        for _ in range(3000):
            log = r.randint(5, 9); left = 1 << log; norm = []
            while left and len(norm) < 51:
                c = r.choice((0, 0, -1, 1, r.randint(1, left), r.randint(1, max(1, left // 8)))); c = c if abs(c) <= left else left; norm.append(c); left -= abs(c)
            if left: norm.append(left)
            if len(norm) < 2: norm = [0] + norm
            b = bic(log, norm); self.assertEqual(zbic_dec.counts(b + b'\0'), (log, norm, len(b)))
            t = zbic_dec.table(log, norm); self.assertEqual(read_table(t + bytes(80)), (log, norm, len(t)))

    def test_frames(self):
        tables = 0
        for data in (b'', b'a', b'\0' * 300000, random.Random(1).randbytes(5000), *(words(n, n) for n in (100, 256, 700, 1100, 17000, 131072, 131073, 600000))):
            for level in (1, 3, 19): z, n = pack(data, level); tables += n; self.assertEqual(zbic_dec.decompress(z, len(data)), data)
        self.assertGreater(tables, 60)

    def test_frames_one_after_the_other(self): self.assertEqual(zbic_dec.decompress(pack(SEGS[1])[0] + pack(SEGS[2])[0], 20900), SEGS[1] + SEGS[2])

    def test_damage_is_an_error(self):
        z = pack(SEGS[1])[0]; r = random.Random(3)
        for b in (b'', z[:-1], z[:200], b'\x28\xb5\x2f\xfd' + z[4:], z + b'x'):
            with self.assertRaises(zbic_dec.Error): zbic_dec.decompress(b, 20000)
        with self.assertRaisesRegex(zbic_dec.Error, 'more than'): zbic_dec.decompress(z, 19999)
        for _ in range(500):
            b = bytearray(z); b[r.randrange(5, len(b))] ^= 1 << r.randrange(8)
            try: self.assertEqual(zbic_dec.decompress(b, 20000), SEGS[1])   # a bit that says nothing
            except zbic_dec.Error: pass


class Modules(unittest.TestCase):
    def test_a_packed_module_becomes_a_plain_one(self):
        with tempfile.TemporaryDirectory() as tmp:
            d = Path(tmp); (d / 'main').write_bytes(nso()); (d / 'sdk').write_bytes(nso(flags=0x3f)); (d / 'main.npdm').write_bytes(b'META')
            self.assertEqual(nso_zbic.unpack(d), ['main']); b = (d / 'main').read_bytes()
            self.assertEqual(struct.unpack_from('<I', b, 0xc)[0], 0x38)
            for i, s in enumerate(SEGS):
                off, mem, size = struct.unpack_from('<III', b, 0x10 + 0x10 * i); self.assertEqual((b[off:off + size], mem), (s, 0x1000 * i))
            self.assertEqual((d / 'sdk').read_bytes(), nso(flags=0x3f)); self.assertEqual(nso_zbic.unpack(d), [])

    def test_damage_is_named(self):
        d = bytearray(nso()); d[0xa0] ^= 1
        with self.assertRaisesRegex(nso_zbic.Error, 'text segment does not match its SHA-256'): nso_zbic.plain(bytes(d), 'main')
        d = bytearray(nso()); struct.pack_into('<I', d, 0x18, len(SEGS[0]) + 1)
        with self.assertRaisesRegex(nso_zbic.Error, 'not the'): nso_zbic.plain(bytes(d), 'main')
        d = bytearray(nso()); d[0x118] = 0
        with self.assertRaisesRegex(nso_zbic.Error, 'does not decompress'): nso_zbic.plain(bytes(d), 'main')
        with self.assertRaisesRegex(nso_zbic.Error, 'cut short'): nso_zbic.plain(nso()[:-1], 'main')


if __name__ == '__main__': unittest.main()
