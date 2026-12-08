#!/usr/bin/env python3
# Inline helper-function subgroup operations in a shaders.dmsv bundle (Qualcomm Adreno compiler workaround).
#
# Why: Qualcomm's proprietary Vulkan compiler (libllvm-qgl.so) SIGSEGVs (addr 0x48, CreateQGLCShader) while
# building a compute pipeline whose subgroup operations sit inside called helper functions. The same three
# SPIRV-Tools passes the D2R port uses - merge-return, inline-entry-points-exhaustive, eliminate-dead-functions -
# move those operations into the entry point and the shader compiles; verified on Adreno 735 (Xiaomi, driver
# V@0762.36.1) and Adreno 740 (Vivo, 512.676.1): 202/202 compute pipelines compile with the 55 transformed modules,
# against a SIGSEGV at 10 s without them (see the issue's evidence).
#
# This patcher rewrites only the affected modules: the other entries' compressed payloads and reflections are
# copied verbatim, so a 2.2 GB bundle is patched in seconds instead of being re-compressed whole. It is
# idempotent (a patched bundle reports 0 helper modules and is left unchanged) and atomic (a sibling temp file
# replaces the bundle only after the write and read-back check).
#
# Usage:
#   spv_inline.py <bundle> [--out FILE] --spirv-opt PATH [--spirv-val PATH] [--jobs N] [--validate/--no-validate]
#   --out omitted: patch in place. The two SPIRV-Tools binaries are required and are never looked up on PATH or
#   in the environment: porter passes the NDK's shader-tools ones (<ndk>/shader-tools/<host>/).
# Exit 0: patched or nothing to do; exit 2: a module could not be transformed/validated (bundle left intact).
import argparse, concurrent.futures as cf, mmap, os, struct, subprocess, sys, tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from dmsv import ENT, HDR, LEVEL, MAGIC, zstd_mod   # the bundle's format and its zstd access

# Detection adapted from jhaizhou-ops/d2r-mobile dm/gfx/vulkan/engine/xbg_game.cpp (MIT licence, Copyright (c)
# 2026 jhaizhou, commit a0f706e162ec6cf330b812268673bacf6f2db6cb): entry-point ids first, then a subgroup opcode
# inside a function that is not an entry point (SPIR-V opcodes 333..366 are the OpGroupNonUniform family). D2R
# inlines at load through the SPIRV-Tools library API; this applies the same passes at port time through the
# spirv-opt binary, so no D2R or SPIRV-Tools code is linked or copied here.
ENTRY_OP, FUNCTION_OP, FUNCTION_END_OP = 15, 54, 56
SUBGROUP_OPS = range(333, 367)


def helper_has_subgroup(words):
    """True when a subgroup operation sits inside a function that is not an entry point."""
    entry, cur, in_function = set(), 0, False
    i, n = 5, len(words)
    while i < n:
        word = words[i]
        op, wc = word & 0xffff, word >> 16
        if not wc or i + wc > n:
            return False
        if op == ENTRY_OP and wc > 2:
            entry.add(words[i + 2])
        elif op == FUNCTION_OP and wc > 2:
            cur, in_function = words[i + 2], True
        elif op == FUNCTION_END_OP:
            in_function = False
        elif op in SUBGROUP_OPS and in_function and cur not in entry:
            return True
        i += wc
    return False


def words_of(spv):
    if len(spv) % 4 or len(spv) < 20:
        raise ValueError(f'not SPIR-V words ({len(spv)} bytes)')
    return list(struct.unpack('<%dI' % (len(spv) // 4), spv))


def _run(tool, args):
    r = subprocess.run([tool] + args, capture_output=True)
    if r.returncode:
        raise RuntimeError((r.stderr or r.stdout).decode(errors='replace').strip()[:300])
    return r


def inline_module(spv, spirv_opt, validate_tool=None):
    """The module with every helper inlined into its entry point, or None when it needs no change.
    Raises on a tool failure; the caller treats that as fatal for the bundle (never ships a half-patched module)."""
    words = words_of(spv)
    if not helper_has_subgroup(words):
        return None
    with tempfile.TemporaryDirectory(prefix='.spv-inline-') as d:
        src, dst = os.path.join(d, 'in.spv'), os.path.join(d, 'out.spv')
        open(src, 'wb').write(spv)
        _run(spirv_opt, ['--target-env=vulkan1.1', '--merge-return', '--inline-entry-points-exhaustive',
                         '--eliminate-dead-functions', src, '-o', dst])
        out = open(dst, 'rb').read()
    if helper_has_subgroup(words_of(out)):
        raise RuntimeError('subgroup operation still sits in a helper after inlining')
    if validate_tool:
        with tempfile.NamedTemporaryFile(suffix='.spv', delete=False) as f:
            f.write(out); path = f.name
        try: _run(validate_tool, ['--target-env', 'vulkan1.1', path])
        finally: os.unlink(path)
    return out


def _pack(spv, z, level):
    """(payload, decompressed size) as dmsv.write stores one module: zstd when it is smaller, else raw."""
    if z:
        c = z.compress(spv, options={z.CompressionParameter.compression_level: level,
                                     z.CompressionParameter.checksum_flag: 1})
        if len(c) < len(spv):
            return c, len(spv)
    return spv, 0


def inline_bundle(path, out=None, spirv_opt=None, spirv_val=None, jobs=None, validate=True, log=print):
    """Patch the compute modules of a shaders.dmsv bundle whose subgroup ops sit in helpers.
    Returns (transformed, considered, version). Writes `out` (default: path) atomically; an unchanged
    bundle is not rewritten (and `out` is not created when it differs from path)."""
    z = zstd_mod()
    if not z:
        raise RuntimeError('zstd is required to read a shaders.dmsv (compression.zstd or backports.zstd)')
    if not spirv_opt:
        raise RuntimeError('spirv-opt is required for shader helper inlining (porter passes the NDK shader-tools binary)')
    if validate and not spirv_val:
        raise RuntimeError('spirv-val is required to validate transformed modules (porter passes the NDK shader-tools binary)')
    validate_tool = spirv_val if validate else None
    src_path = os.path.abspath(path)
    out_path = os.path.abspath(out or path)
    f = open(src_path, 'rb'); m = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
    magic, version, count = HDR.unpack_from(m, 0)
    if magic != MAGIC:
        raise RuntimeError(f'{src_path}: not a shaders.dmsv bundle')
    entries = [ENT.unpack_from(m, HDR.size + ENT.size * i) for i in range(count)]
    compute = [e for e in entries if e[1] == 5]
    candidates = []
    for e in compute:
        blob = m[e[2]:e[2] + e[3]]
        spv = z.decompress(blob) if e[6] else blob
        if helper_has_subgroup(words_of(spv)):
            candidates.append(e[0])
    if not candidates:
        log(f'[inline] 0 of {len(compute)} compute modules need helper inlining; {src_path} left unchanged')
        m.close(); f.close()
        return 0, len(compute), version
    log(f'[inline] {len(candidates)} of {len(compute)} compute modules carry subgroup ops in helpers; patching {src_path}')
    workers = max(1, jobs or os.cpu_count() or 4)

    def transform(key):
        e = next(x for x in entries if x[0] == key)
        blob = m[e[2]:e[2] + e[3]]
        spv = z.decompress(blob) if e[6] else blob
        return key, inline_module(spv, spirv_opt, validate_tool)

    done = {}
    with cf.ThreadPoolExecutor(workers) as ex:
        for key, new in ex.map(transform, candidates):
            done[key] = new
            if len(done) % 16 == 0 or len(done) == len(candidates):
                log(f'[inline] {len(done)}/{len(candidates)} modules inlined')
    changed = {k: v for k, v in done.items() if v is not None}

    # Rewrite: header and table first as a placeholder, then every entry's payload in the original order
    # (SPIR-V then reflection), unchanged entries copied byte for byte. The table is patched at the end.
    dst_dir = os.path.dirname(out_path) or '.'
    os.makedirs(dst_dir, exist_ok=True)
    tmp = os.path.join(dst_dir, f'.{os.path.basename(out_path)}.inline-{os.getpid()}')
    table = []
    replaced = False
    try:
        with open(tmp, 'wb') as w:
            w.write(HDR.pack(MAGIC, version, count) + bytes(ENT.size * count))
            off = HDR.size + ENT.size * count
            for (key, stage, spv_off, spv_len, refl_off, refl_len, spv_size) in entries:
                if key in changed:
                    payload, size = _pack(changed[key], z, LEVEL)
                else:
                    payload, size = m[spv_off:spv_off + spv_len], spv_size
                refl = m[refl_off:refl_off + refl_len]
                table.append(ENT.pack(key, stage, off, len(payload), off + len(payload), len(refl), size))
                w.write(payload); w.write(refl)
                off += len(payload) + len(refl)
            w.seek(HDR.size); w.write(b''.join(table))
            w.flush(); os.fsync(w.fileno())
        # Read back what was written, re-reading both files with read() rather than a second mmap: every
        # transformed module decompresses to the new words and has no helper subgroup op left; every other
        # entry's payload and reflection are byte-identical to the input, positionally (the rewrite keeps the
        # entry order). A full pass, not a sample: a bundle that fails here is never published.
        with open(tmp, 'rb') as v:
            head = v.read(HDR.size + ENT.size * count)
            if len(head) != HDR.size + ENT.size * count:
                raise RuntimeError('read-back: bundle truncated')
            vmagic, vver, vcount = HDR.unpack_from(head, 0)
            if (vmagic, vver, vcount) != (MAGIC, version, count):
                raise RuntimeError('read-back: header mismatch')
            ventries = [ENT.unpack_from(head, HDR.size + ENT.size * i) for i in range(count)]
            for e, ve in zip(entries, ventries):
                v.seek(ve[2]); blob = v.read(ve[3])
                if e[0] in changed:
                    spv = z.decompress(blob) if ve[6] else blob
                    if spv != changed[e[0]] or helper_has_subgroup(words_of(spv)):
                        raise RuntimeError(f'read-back: module {e[0]:016x} does not match its transformed form')
                else:
                    f.seek(e[2])
                    if blob != f.read(e[3]):
                        raise RuntimeError(f'read-back: untouched entry {e[0]:016x} payload changed')
                v.seek(ve[4]); refl = v.read(ve[5])
                f.seek(e[4])
                if refl != f.read(e[5]):
                    raise RuntimeError(f'read-back: entry {e[0]:016x} reflection changed')
        # Windows keeps a handle on every open file and mmap: close all of them before the replace, or the
        # replace fails with the file still in use.
        m.close(); f.close()
        os.replace(tmp, out_path)
        replaced = True
    finally:
        if not replaced:
            if os.path.exists(tmp):
                os.unlink(tmp)
            m.close(); f.close()
    log(f'[inline] patched {len(changed)} modules into {out_path}')
    return len(changed), len(compute), version


def main(argv=None):
    ap = argparse.ArgumentParser(description='Inline helper-function subgroup ops in a shaders.dmsv bundle')
    ap.add_argument('bundle')
    ap.add_argument('--out', help='output bundle (default: patch the input in place)')
    ap.add_argument('--spirv-opt', help='spirv-opt binary (required; porter passes the NDK shader-tools one)')
    ap.add_argument('--spirv-val', help='spirv-val binary (required unless --no-validate)')
    ap.add_argument('--jobs', type=int, default=os.cpu_count() or 4)
    ap.add_argument('--no-validate', action='store_true', help='skip spirv-val on each transformed module')
    a = ap.parse_args(argv)
    try:
        inline_bundle(a.bundle, a.out, a.spirv_opt, a.spirv_val, a.jobs, not a.no_validate)
    except (OSError, RuntimeError, ValueError) as e:
        print(f'[RED] shader helper inlining failed: {e}', file=sys.stderr)
        return 2
    return 0


if __name__ == '__main__':
    sys.exit(main())