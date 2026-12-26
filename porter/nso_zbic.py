"""Code modules packed with ZBIC, Nintendo's zstd variant (NSO flag bit 7, system 22.0.0 on: EA SPORTS FC 27's main): stored again without compression right after the extraction, so
every tool that reads a module (the rewriter, the shader split, the host's checks) keeps reading what it knows. The header's SHA-256s are of the decompressed segments: they check the
result. The decoder is the zbic package (pip), needed for such a module only: stock zstd cannot read its entropy tables."""
import hashlib, os, struct
from pathlib import Path

ZBIC = 1 << 7
NAMES = ('text', 'ro', 'data')


class Error(ValueError):
    pass


def packed(head): return head[:4] == b'NSO0' and len(head) >= 0x10 and bool(struct.unpack_from('<I', head, 0xc)[0] & ZBIC)


def plain(d, name, decompress):
    """The module's bytes d with its segments stored as they are loaded"""
    flags = struct.unpack_from('<I', d, 0xc)[0]; out = bytearray(d[:0x100]); at = struct.unpack_from('<I', d, 0x10)[0]
    if at < 0x100: raise Error(f'{name}: the text segment is stored at {at:#x}, inside the header')
    out += d[0x100:at]
    for i, what in enumerate(NAMES):
        off, _, size = struct.unpack_from('<III', d, 0x10 + 0x10 * i); stored = struct.unpack_from('<I', d, 0x60 + 4 * i)[0] if flags >> i & 1 else size
        raw = bytes(d[off:off + stored])
        if len(raw) != stored: raise Error(f'{name}: the {what} segment runs past the end of the file: it is cut short or damaged')
        if flags >> i & 1:
            try: raw = decompress(raw)
            except Exception as e: raise Error(f'{name}: the {what} segment does not decompress ({e})') from e
        if len(raw) != size: raise Error(f'{name}: the {what} segment is {len(raw):#x} bytes, not the {size:#x} of the header')
        if flags >> (3 + i) & 1 and hashlib.sha256(raw).digest() != d[0xa0 + 0x20 * i:0xc0 + 0x20 * i]: raise Error(f'{name}: the {what} segment does not match its SHA-256 in the header')
        struct.pack_into('<I', out, 0x10 + 0x10 * i, len(out)); struct.pack_into('<I', out, 0x60 + 4 * i, size); out += raw
    struct.pack_into('<I', out, 0xc, flags & ~(ZBIC | 7))
    return bytes(out)


def unpack(exefs):
    """Every ZBIC module of an ExeFS folder, rewritten in place. → their names"""
    done = []
    for p in sorted(Path(exefs).iterdir()):
        if not p.is_file(): continue
        with p.open('rb') as f: head = f.read(0x10)
        if not packed(head): continue
        try: import zbic
        except ImportError: raise Error(f'{p.name} is packed with ZBIC (system 22.0.0 on), which needs the zbic package: python -m pip install zbic') from None
        b = plain(p.read_bytes(), p.name, zbic.decompress); tmp = p.with_name(p.name + '.plain'); tmp.write_bytes(b); os.replace(tmp, p); done.append(p.name)
    return done
