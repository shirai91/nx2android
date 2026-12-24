"""ZBIC, the Zstandard variant that code modules of system 22.0.0 on are packed with (porter/nso_zbic.py). A ZBIC frame differs from a Zstandard frame (RFC 8878) in two things: its
magic, and how it codes an FSE table's description (its normalized counts), before the Huffman weights and before the sequence codes. Everything else, the bit streams included, is the
same. So a frame is written again as a Zstandard frame with the same counts in Zstandard's own coding, and the zstd that porter needs anyway decompresses it.

The table's coding (counts()) follows zbic_ncount.c of Banana Native (MIT, SPDX header in the file; https://git.eden-emu.dev/moceure/BananaNative, read in the copy in
https://github.com/Link-248/asterwake, third_party/zstd-zbic/zbic/), whose authors wrote it from a description of the format. The rest is from RFC 8878. No GPL code is in here."""
import struct

MAGIC, ZSTD_MAGIC = b'ZBIC', 0xFD2FB528.to_bytes(4, 'little')
WINDOW_128K = 7 << 3   # a frame's window byte: 1 << (10 + 7)


class Error(ValueError):
    pass


def take(b, at, n):
    if at + n > len(b): raise Error('the data ends too early')
    return b[at:at + n]


def counts(b):
    """An FSE table's description at the start of b → (table log, the normalized counts, the bytes it takes). A count of -1 is Zstandard's "less than one".
    Byte 0: bit 7 = low, the counts are stored one higher (some are -1); bits 0-6 = n, the payload's length. The payload is one mixed-radix number, read from its last byte to its
    first through a state that is filled up below 1 << 40. Its digits: the last symbol - 1, the table log - 5, the sum of the stored counts, then their running sums by binary
    interpolative coding: the middle of each interval as its distance from the left end, the right half before the left one"""
    if len(b) < 2: raise Error('the data ends too early')
    low, pos = b[0] >> 7, b[0] & 0x7f; used = pos + 1; state = 0
    if used >= len(b): raise Error('a table runs past its section')

    def digit(radix):
        nonlocal state, pos
        while pos and state < 1 << 40: state = state << 8 | b[pos]; pos -= 1
        state, d = divmod(state, radix)
        return d
    last = digit(52) + 1; log = digit(8) + 5; total = digit(1 << log) + (last + 2 if low else 1)
    n = 1 << last.bit_length(); sums = [0] * n + [total]; todo = [(0, n)]
    while todo:
        lo, hi = todo.pop()
        if hi - lo < 2: continue
        a, z = sums[lo], sums[hi]
        if a == z: sums[lo + 1:hi] = [a] * (hi - lo - 1); continue
        mid = (lo + hi) // 2; sums[mid] = a + digit(z - a + 1); todo += (lo, mid), (mid, hi)
    if sums[1]: digit(sums[1] + 1)   # the interval before the first symbol is written too; its value says nothing
    while pos and state < 1 << 40: state = state << 8 | b[pos]; pos -= 1
    out = [sums[i + 1] - sums[i] - low for i in range(last + 1)]
    if pos or sum(map(abs, out)) != 1 << log: raise Error('a table is damaged')
    return log, out, used


def table(log, norm):
    """The same counts as Zstandard describes them (RFC 8878, 4.1.1)"""
    bits, at, left, limit, width, i, zero = log - 5, 4, (1 << log) + 1, 1 << log, log + 1, 0, False
    while left > 1:
        if zero:   # after a count of 0: how many more follow, 2 bits at a time, 3 = three and go on
            run = 0
            while norm[i + run] == 0: run += 1
            i += run
            while run >= 3: bits |= 3 << at; at += 2; run -= 3
            bits |= run << at; at += 2
        c = norm[i]; i += 1; short = 2 * limit - 1 - left; left -= abs(c); v = c + 1
        if v >= limit: v += short
        bits |= v << at; at += width - (v < short); zero = c == 0
        while left < limit: width -= 1; limit >>= 1
    return bits.to_bytes((at + 7) // 8, 'little')


def literals(b):
    """A compressed block's literals section at the start of b → (it as Zstandard has it, the bytes it takes)"""
    kind, form = take(b, 0, 1)[0] & 3, b[0] >> 2 & 3
    if kind < 2:   # stored, or one byte repeated
        head = (1, 2, 1, 3)[form]; size = int.from_bytes(take(b, 0, head), 'little') >> (4 if form & 1 else 3); n = head + (1 if kind else size)
        return bytes(take(b, 0, n)), n
    head, width = ((3, 10), (3, 10), (4, 14), (5, 18))[form]; h = int.from_bytes(take(b, 0, head), 'little'); mask = (1 << width) - 1
    size, packed = h >> 4 & mask, h >> 4 + width & mask; body = take(b, head, packed); n = head + packed
    if kind == 3 or not body or body[0] >= 128: return bytes(b[:n]), n   # the last tree again, or weights without a table
    log, norm, used = counts(take(body, 1, body[0])); weights = table(log, norm) + body[1 + used:1 + body[0]]
    if len(weights) >= 128: raise Error('a Huffman table has no room in a Zstandard frame')
    new = bytes([len(weights)]) + weights + body[1 + body[0]:]
    while len(new) > mask and form in (1, 2): form += 1; head, width = head + 1, width + 4; mask = (1 << width) - 1
    if len(new) > mask: raise Error('a literals section has no room in a Zstandard frame')
    return (kind | form << 2 | size << 4 | len(new) << 4 + width).to_bytes(head, 'little') + new, n


def block(b):
    """A compressed block as Zstandard has it"""
    out, at = literals(b); first = take(b, at, 1)[0]
    if not first: return out + b[at:]   # no sequences
    n = 1 if first < 128 else 2 if first < 255 else 3; modes = take(b, at, n + 1)[n]; out += b[at:at + n + 1]; at += n + 1
    for shift in (6, 4, 2):   # the literal lengths', the offsets' and the match lengths' codes
        mode = modes >> shift & 3
        if mode == 1: out += take(b, at, 1); at += 1       # one code repeated
        elif mode == 2: log, norm, used = counts(b[at:]); out += table(log, norm); at += used
    return out + b[at:]


def frame(b, at):
    """The ZBIC frame of b at at → (it as a Zstandard frame, where it ends)"""
    if take(b, at, 4) != MAGIC: raise Error('no ZBIC frame where one should start')
    desc = take(b, at + 4, 1)[0]; at += 5; one = desc >> 5 & 1; window = WINDOW_128K
    if not one: window = max(take(b, at, 1)[0], WINDOW_128K); at += 1
    # A block may be as long as the window, at most 128 KB. The tables can grow by some bytes, so a small frame gets a window of 128 KB: it only says how much memory to have ready.
    n = (0, 1, 2, 4)[desc & 3]; ident = bytes(take(b, at, n)); at += n
    n = (one, 2, 4, 8)[desc >> 6]; size = bytes(take(b, at, n)); at += n
    if one and int.from_bytes(size, 'little') + (256 if n == 2 else 0) < 1 << 17:
        size = struct.pack('<I', int.from_bytes(size, 'little') + (256 if n == 2 else 0)); desc = desc & 0x1f | 2 << 6; one = 0
    out = [ZSTD_MAGIC, bytes([desc]), b'' if one else bytes([window]), ident, size]; last = 0
    while not last:
        h = int.from_bytes(take(b, at, 3), 'little'); at += 3; last, kind, n = h & 1, h >> 1 & 3, h >> 3
        if kind == 3: raise Error('a block of an unknown kind')
        body = take(b, at, 1 if kind == 1 else n); at += len(body)
        if kind == 2: body = block(body); n = len(body)
        out += struct.pack('<I', last | kind << 1 | n << 3)[:3], body
    if desc >> 2 & 1: out.append(take(b, at, 4)); at += 4   # the checksum of the content
    return b''.join(out), at


def zstd_mod():   # as porter.dumps
    try: from compression import zstd
    except ImportError:
        try: from backports import zstd
        except ImportError: raise Error('needs zstd: Python 3.14, or pip install backports.zstd') from None
    return zstd


def decompress(data, size):
    """data, one or more ZBIC frames, decompressed; more than size bytes are refused"""
    zstd = zstd_mod(); b = memoryview(data); at, out = 0, bytearray()
    while at < len(b) or not at:
        f, at = frame(b, at); d = zstd.ZstdDecompressor(options={zstd.DecompressionParameter.window_log_max: 31})
        try: out += d.decompress(f, max_length=size - len(out) + 1)
        except zstd.ZstdError as e: raise Error(str(e)) from None
        if len(out) > size: raise Error(f'it holds more than {size:#x} bytes')
        if not d.eof: raise Error('the data ends too early')
    return bytes(out)
