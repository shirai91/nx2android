"""The shaders of the port's frame generation (porter port --lossless-dll): taken out of the player's own Lossless.dll, the library of Lossless Scaling (Steam), and
packed for the app (dm/android/gfx_vk_framegen.c). Neither the library nor its shaders are part of nx2android, and the library itself never goes in the APK.
Lossless.dll holds each compute shader of LSFG 3.1's "performance" set as an RCDATA resource (SHADERS' ids), with SPIR-V builds of it further up the ids: at
+49 one that computes in half precision, at +98 one in full precision. Each module is checked against what the app expects of it, so a Lossless Scaling version
with other shaders fails here, at the port, and not on the device"""
import struct
from pathlib import Path

HALF, FULL = 49, 98          # a shader's SPIR-V modules, by their distance from its own resource id
RCDATA = 10                  # the resource type
MAGIC, VERSION = b'NXFG', 1
# resource id: (uniform blocks, samplers, sampled images, storage images), in the bundle's order: gfx_vk_framegen_plan.h FG_SHADER
SHADERS = {255: (1, 1, 1, 7), 256: (1, 2, 5, 1), 280: (1, 2, 5, 3), 281: (1, 2, 6, 1), 282: (0, 1, 3, 2), 283: (0, 1, 2, 2), 284: (0, 1, 2, 2), 285: (1, 2, 4, 1),
           286: (0, 1, 3, 2), 287: (0, 1, 2, 2), 288: (0, 1, 2, 2), 289: (1, 2, 4, 1), 290: (0, 1, 1, 1), 291: (0, 1, 1, 1), 292: (0, 1, 1, 2), 293: (0, 1, 2, 2),
           294: (0, 1, 1, 1), 295: (0, 1, 1, 1), 296: (0, 1, 1, 1), 297: (1, 2, 2, 1), 298: (0, 1, 6, 2), 299: (0, 1, 2, 2), 300: (0, 1, 2, 2), 301: (0, 1, 2, 2),
           302: (1, 1, 2, 6)}


class FramegenError(Exception): pass


def rcdata(pe):
    """{id: bytes} of a Windows library's RCDATA resources (the first language of each)"""
    try:
        if pe[:2] != b'MZ': raise FramegenError('not a Windows library')
        nt = struct.unpack_from('<I', pe, 0x3c)[0]
        if pe[nt:nt + 4] != b'PE\0\0': raise FramegenError('not a Windows library')
        nsect, optsize = struct.unpack_from('<H', pe, nt + 6)[0], struct.unpack_from('<H', pe, nt + 20)[0]
        opt = nt + 24; dirs = opt + (112 if struct.unpack_from('<H', pe, opt)[0] == 0x20b else 96)   # PE32+ or PE32
        sections = [struct.unpack_from('<IIII', pe, opt + optsize + 40 * i + 8) for i in range(nsect)]   # (virtual size, address, size in the file, place in the file)
        def at(rva):
            for vsize, va, size, raw in sections:
                if va <= rva < va + max(vsize, size): return raw + rva - va
            raise FramegenError(f'nothing at address {rva:#x}')
        root = struct.unpack_from('<I', pe, dirs + 16)[0]   # data directory 2: the resources
        if not root: raise FramegenError('it holds no resources')
        root = at(root)
        def entries(off):   # a resource directory's (id or name, offset): the named ones first
            named, ids = struct.unpack_from('<HH', pe, root + off + 12)
            return [struct.unpack_from('<II', pe, root + off + 16 + 8 * i) for i in range(named + ids)]
        out = {}
        for kind, sub in entries(0):
            if kind != RCDATA: continue
            for rid, langs in entries(sub & 0x7fffffff):
                leaf = entries(langs & 0x7fffffff)[0][1]; rva, size = struct.unpack_from('<II', pe, root + leaf); start = at(rva)
                if start + size > len(pe): raise FramegenError(f'resource {rid} runs past the end of the file')
                out[rid] = pe[start:start + size]
        return out
    except (struct.error, IndexError) as e: raise FramegenError(f'its resource table cannot be read ({e})') from e


def bindings(spv):
    """(uniform blocks, samplers, sampled images, storage images) a SPIR-V compute module declares, by the binding numbers the set uses: 0, 16.., 32.., 48.. .
    None when it is not a compute module with the entry point main, or uses another number"""
    if len(spv) < 20 or len(spv) % 4: return None
    w = struct.unpack(f'<{len(spv) // 4}I', spv); n = [0, 0, 0, 0]; entry = False; i = 5
    if w[0] != 0x07230203: return None
    while i < len(w):
        op, size = w[i] & 0xffff, w[i] >> 16
        if not size or i + size > len(w): return None
        if op == 15: entry |= w[i + 1] == 5 and spv[4 * (i + 3):4 * (i + size)].split(b'\0')[0] == b'main'   # OpEntryPoint GLCompute
        if op == 71 and size == 4 and w[i + 2] == 33:                                                        # OpDecorate Binding
            group, k = divmod(w[i + 3], 16)
            if group > 3: return None
            n[group] = max(n[group], k + 1)
        i += size
    return tuple(n) if entry else None


def bundle(dll):
    """The app's shader bundle (assets/framegen/shaders.bin) from Lossless.dll's bytes; FramegenError names what is missing. Its layout: gfx_vk_framegen.c bundle_module"""
    res = rcdata(dll); head = [MAGIC, struct.pack('<II', VERSION, len(SHADERS))]; body = []; at = 12 + 20 * len(SHADERS)
    for rid, want in SHADERS.items():
        head.append(bytes(want))
        for add in (HALF, FULL):
            spv = res.get(rid + add)
            if spv is None: raise FramegenError(f'it has no shader {rid + add}')
            if (got := bindings(spv)) != want: raise FramegenError(f'its shader {rid + add} is another one ({got} for {want})')
            head.append(struct.pack('<II', at, len(spv))); body.append(spv); at += len(spv)
    return b''.join(head + body)


def write(dll, out):
    """The bundle of the library dll as the file out"""
    try: data = bundle(Path(dll).read_bytes())
    except OSError as e: raise FramegenError(f'cannot be read ({e.strerror})') from e
    Path(out).write_bytes(data); return out
