"""NXRF v1: a contiguous, breadth-first directory index followed by uncompressed payloads.
The runtime reader is nxnative/dm/host/romfs_image.h. Names are byte-sorted within a directory.
"""
import hashlib
import os
import re
import shutil
import stat
import struct

from porter.upstream import BuildError

HEADER = struct.Struct('<4sIIIQQ')
ENTRY = struct.Struct('<IIQQ')
VERSION = 1
MAX_INDEX = 256 << 20


SLOT = struct.Struct('<II')  # node ID (0 = empty), high 32 bits of the full path hash
CHECKSUM = struct.Struct('<Q')


def index_blocks(rows, names, size):
    """Finish a BFS index with byte offsets relative to the payload. In each node's
    second word the low bit is the kind, leaving 31 bits for the direct parent ID."""
    try:
        from xxhash import xxh3_64, xxh3_64_intdigest
    except ImportError as exc:
        raise BuildError('RomFS containers need xxhash. Install the updated requirements.txt.') from exc
    count = len(rows) // ENTRY.size
    capacity = 1
    while 2 * capacity < 3 * (count - 1):  # load factor at most 2/3
        capacity *= 2
    start = HEADER.size + len(rows) + SLOT.size * capacity + len(names) + CHECKSUM.size
    if start > MAX_INDEX:
        raise BuildError('RomFS index exceeds 256 MiB')
    table = bytearray(capacity * SLOT.size)
    directories = [(0, b'')]
    for parent, prefix in directories:
        _, _, first, children = ENTRY.unpack_from(rows, parent * ENTRY.size)
        for node in range(first, first + children):
            pos, file, offset, length = ENTRY.unpack_from(rows, node * ENTRY.size)
            full = prefix + names[pos:names.index(0, pos)]
            if file:
                offset += start
            else:
                directories.append((node, full + b'/'))
            ENTRY.pack_into(rows, node * ENTRY.size, pos, parent << 1 | file, offset, length)
            digest = xxh3_64_intdigest(full)
            slot = digest & (capacity - 1)
            while SLOT.unpack_from(table, slot * SLOT.size)[0]:
                slot = (slot + 1) & (capacity - 1)
            SLOT.pack_into(table, slot * SLOT.size, node, digest >> 32)
    checksum = xxh3_64(rows)
    checksum.update(table)
    checksum.update(names)
    header = HEADER.pack(b'NXRF', VERSION, count, len(names), start, start + size)
    return (header, rows, table, names, CHECKSUM.pack(checksum.intdigest())), start + size


def layout(root):
    # For directories start/count refer to direct children, for files to bytes.
    nodes = [(root, None)]
    names, rows, sources = bytearray(), bytearray(), []
    key = hashlib.sha256(f'NXRF{VERSION}'.encode())
    size = 0
    for i, (path, st) in enumerate(nodes):
        name = path.name.encode('utf-8') if i else b''
        if len(name) > 0x300:
            raise BuildError(f'RomFS name too long: {path}')
        pos = len(names)
        names.extend(name + b'\0')
        if st is None:
            first = len(nodes)
            for child in sorted(path.iterdir(), key=lambda p: p.name.encode('utf-8')):
                info = child.lstat()
                if not (stat.S_ISDIR(info.st_mode) or stat.S_ISREG(info.st_mode)):
                    raise BuildError(f'Unsupported RomFS entry: {child}')
                nodes.append((child, None if stat.S_ISDIR(info.st_mode) else info))
            rows.extend(ENTRY.pack(pos, 0, first, len(nodes) - first))
        else:
            sources.append((path, st))
            rows.extend(ENTRY.pack(pos, 1, size, st.st_size))
            # Removing a previous loose pack drops hard links and changes ctime on the source.
            key.update(f'{st.st_mtime_ns}:{st.st_ino}\n'.encode())
            size += st.st_size
    blocks, total = index_blocks(rows, names, size)
    for block in blocks:
        key.update(block)
    return blocks, sources, total, key.hexdigest()


def build(root, dest, previous, cached, link, progress=None):
    """Build inside the data pack's staging folder. Reuse the prior immutable file on unchanged inputs."""
    index, sources, total, key = layout(root)
    dest.mkdir(parents=True)
    name = cached.get('name') if isinstance(cached, dict) else None
    if isinstance(name, str) and re.fullmatch(r'romfs-[0-9a-f]{64}\.nxrf', name) and cached.get('source') == key:
        old = previous / name
        if old.is_file() and not old.is_symlink() and old.stat().st_size == total and cached.get('mtime_ns') == old.stat().st_mtime_ns:
            link(old, dest / name)
            return name, total, key
    if shutil.disk_usage(dest).free < total:
        raise BuildError(f'Packing the RomFS needs {total / 2**30:.2f} GiB free on the volume of {dest}')
    out = dest / 'image.partial'
    digest = hashlib.sha256()
    with out.open('xb') as f:
        for block in index:
            f.write(block); digest.update(block)
        step = 0
        for path, st in sources:
            with path.open('rb') as src:
                start = f.tell()
                while chunk := src.read(1 << 20):
                    f.write(chunk); digest.update(chunk)
                    if progress and f.tell() >= step:
                        progress(f.tell(), total)
                        step = f.tell() + (16 << 20)
                now = os.fstat(src.fileno())
                if f.tell() - start != st.st_size or now.st_mtime_ns != st.st_mtime_ns:
                    raise BuildError(f'RomFS changed during packing: {path}')
    if progress:
        progress(total, total)
    name = 'romfs-' + digest.hexdigest() + '.nxrf'
    out.rename(dest / name)
    return name, total, key
