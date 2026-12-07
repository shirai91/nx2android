# The player's own mods, applied at port time (porter port --mod, once per mod; the GUI's Mods field). A mod is a folder or a .zip in the layouts Switch emulators
# and Atmosphère read, or one patch file:
#   <mod>/exefs/<build ID>.ips | .pchtxt                   code patches of one module of the game's ExeFS, by its build ID (Yuzu / Ryujinx layout)
#   atmosphere/exefs_patches/<name>/<build ID>.ips         the same, Atmosphère's layout
#   <mod>/romfs/...  (atmosphere/contents/<title ID>/romfs/...)  files that replace or add to the game's RomFS
# Code patches become the rewriter's cuts (patch_nso.py DM_PATCHES_EXTRA), applied to the module before it is rewritten, each checked against the module's own
# bytes: the port has no ExeFS of its own to patch at run time, so a code mod needs a port again to change. A patch for another game version (no module of its
# build ID) is left out with a note; a write that overlaps a profile's own cut, the 60 fps config's or another mod's stops the port. RomFS files go in the
# data pack's RomFSmods/<n>/, which the host reads before the game's own RomFS (env.txt DM_ROMFS_OVERLAY, dm/host/hle_fs.c); a file that two mods change comes
# from the first --mod given. Replaced code modules (exefs/main) and cheats are not supported.
#
# Taken from two pull requests by minhoag: #660 (ultrawide patch import): the .pchtxt reader, the full build ID match and the segment, bss and overlap checks
# of the writes; #591 (mod import): RomFS mods through DM_ROMFS_OVERLAY, one romfs folder per mod, and the ZIP guards (paths that escape the mod, file and
# directory conflicts, too many entries or bytes).
import importlib.util, os, re, shutil, struct, zipfile
from dataclasses import dataclass, field
from pathlib import Path, PurePosixPath

from porter.paths import DM
from porter.upstream import BuildError, say

PATCH_EXTS = ('.ips', '.pchtxt')
ZIP_ENTRIES = 200_000            # a mod ZIP with more entries is refused (#591: 100,000 on the device)
ZIP_BYTES = 32 << 30             # its files' total size, uncompressed
PATCH_BYTES = 4 << 20            # one patch file
SPLIT = '::'                     # --mod <path>::<folder in it>: one mod of a pack that holds several


@dataclass
class Mod:
    spec: str                    # as given
    name: str                    # for the log: the file's or folder's name, and the folder picked in it
    patches: list = field(default_factory=list)   # [(file name, bytes)]
    romfs: object = None         # the RomFS root: a Path (a folder mod) or the member prefix in the ZIP ('' when it is the ZIP's root)
    zip: Path = None
    notes: list = field(default_factory=list)


@dataclass
class Result:
    patches: Path = None         # the CUTS file for DM_PATCHES_EXTRA, None when no mod has a code patch for this game
    romfs: list = field(default_factory=list)     # RomFS roots, the first --mod's first
    summary: list = field(default_factory=list)   # one line a mod


# ---- reading a mod: its files, then its layout ----
def _members(z):
    """{posix path: ZipInfo} of a ZIP's files, refusing paths that leave the mod, file / folder conflicts and duplicates (#591's checks)"""
    infos = z.infolist()
    if len(infos) > ZIP_ENTRIES: raise BuildError(f'{z.filename}: more than {ZIP_ENTRIES:,} entries')
    files, dirs, total = {}, set(), 0
    for i in infos:
        name = i.filename.replace('\\', '/')   # (some Windows tools write backslashes)
        if name.startswith('/') or '\0' in name or re.match(r'[A-Za-z]:', name): raise BuildError(f'{z.filename}: an absolute path in the ZIP: {i.filename!r}')
        parts = [p for p in name.rstrip('/').split('/')]
        if any(p in ('', '.', '..') for p in parts): raise BuildError(f'{z.filename}: an invalid path in the ZIP: {i.filename!r}')
        for k in range(1, len(parts)): dirs.add('/'.join(parts[:k]))
        if i.is_dir(): dirs.add('/'.join(parts)); continue
        path = '/'.join(parts)
        if path in files: raise BuildError(f'{z.filename}: {path} twice in the ZIP')
        files[path] = i; total += i.file_size
    if total > ZIP_BYTES: raise BuildError(f'{z.filename}: {total / 2**30:.1f} GB of files, more than {ZIP_BYTES >> 30} GB')
    if clash := dirs & files.keys(): raise BuildError(f'{z.filename}: {sorted(clash)[0]} is both a file and a folder in the ZIP')
    return files


def _root_of(parts, title_id):
    """The mod's root folder (a tuple of path parts) for a file at parts, and its kind: 'romfs', 'patch', 'code' (a replaced module) or None (a file of no mod)"""
    low = [p.casefold() for p in parts]
    if 'romfs' in low[:-1]:
        k = low.index('romfs'); root = parts[:k]
        if k >= 2 and low[k - 2] == 'contents':   # atmosphere/contents/<title ID>/romfs
            if low[k - 1] != title_id.casefold(): return None, 'other title'
            root = parts[:k - 2]
        if root and root[-1].casefold() == 'atmosphere': root = root[:-1]
        return tuple(root), 'romfs:' + '/'.join(parts[:k + 1])
    ext = PurePosixPath(parts[-1]).suffix.casefold()
    if len(parts) >= 3 and low[-3] == 'exefs_patches':   # atmosphere/exefs_patches/<name>/<build ID>.ips
        root = parts[:-3]
        if root and root[-1].casefold() == 'atmosphere': root = root[:-1]
        return tuple(root), 'patch' if ext in PATCH_EXTS else None
    if len(parts) >= 2 and low[-2] == 'exefs':   # <mod>/exefs/: patches, or a module that replaces the game's (main, main.npdm, subsdk9)
        return tuple(parts[:-2]), 'patch' if ext in PATCH_EXTS else 'code'
    if ext in PATCH_EXTS: return tuple(parts[:-1]), 'patch'   # a loose patch file (IPSwitch's .pchtxt next to nothing else)
    return None, None


def load(spec, title_id):
    """The Mod named by an --mod argument: a folder, a .zip, or one .ips / .pchtxt file; <path>::<folder> picks one mod in a pack of several"""
    path, sub = (spec.rsplit(SPLIT, 1) + [''])[:2] if SPLIT in spec else (spec, '')
    p = Path(path).expanduser().resolve(); sub = sub.strip('/\\').replace('\\', '/')
    if not p.exists(): raise BuildError(f'--mod: no such file or folder: {p}')
    mod = Mod(spec, p.name + (f' ({sub})' if sub else ''))
    if p.is_file() and p.suffix.casefold() in PATCH_EXTS:
        if sub: raise BuildError(f'--mod {spec}: a patch file has no folders to pick')
        if p.stat().st_size > PATCH_BYTES: raise BuildError(f'--mod: {p} is larger than {PATCH_BYTES >> 20} MB: not a patch')
        mod.patches.append((p.name, p.read_bytes())); return mod
    if p.is_file():
        try: z = zipfile.ZipFile(p)
        except (OSError, zipfile.BadZipFile) as e: raise BuildError(f'--mod: {p} is not a folder, a .zip, an .ips or a .pchtxt ({e})') from e
        with z: files = _members(z)
        mod.zip = p; names = list(files)
    elif p.is_dir():
        files = None; names = [Path(r, f).relative_to(p).as_posix() for r, _, fs in os.walk(p) for f in fs]
    else: raise BuildError(f'--mod: not a file or folder: {p}')
    real = {n: n for n in names}   # a path below the picked folder -> its path in the mod
    if sub:
        real = {n[len(sub) + 1:]: n for n in names if n.casefold().startswith(sub.casefold() + '/')}
        if not real: raise BuildError(f'--mod {spec}: no folder {sub!r} in {p.name}')
        names = list(real)
    roots, romfs, patches, code, other = {}, set(), [], [], 0
    for n in names:
        parts = n.split('/')
        root, kind = _root_of(parts, title_id)
        if kind == 'other title': other += 1; continue
        if kind is None: continue
        roots.setdefault(root, []).append(n)
        if kind.startswith('romfs:'): romfs.add(kind[6:])
        elif kind == 'patch': patches.append(n)
        elif kind == 'code' and parts[-1].casefold() not in ('readme.txt', 'readme.md'): code.append(n)
    if other: mod.notes.append(f'{other} file(s) for another title left out (atmosphere/contents/<another title ID>)')
    if len(roots) > 1:
        picks = ', '.join(repr('/'.join(r) or '.') for r in sorted(roots))
        raise BuildError(f'--mod {spec}: {p.name} holds several mods ({picks}): give one with --mod "{path}{SPLIT}<folder>"')
    if code: raise BuildError(f'--mod {spec}: {code[0]} replaces a code module of the game: only .ips and .pchtxt code patches are supported')
    if len(romfs) > 1: raise BuildError(f'--mod {spec}: more than one romfs folder ({", ".join(sorted(romfs))})')
    if not romfs and not patches: raise BuildError(f'--mod {spec}: no romfs folder and no .ips / .pchtxt patch in {p.name}' + (f' ({sub})' if sub else ''))
    if romfs:   # the romfs folder's path in the mod (with the picked folder's real spelling)
        rf = next(iter(romfs)); n0 = next(n for n in names if n.startswith(rf + '/')); rr = real[n0][:len(real[n0]) - (len(n0) - len(rf))]
        mod.romfs = p / rr if files is None else rr
    for n in patches:
        if files is None:
            f = p / real[n]
            if f.stat().st_size > PATCH_BYTES: raise BuildError(f'--mod {spec}: {n} is larger than {PATCH_BYTES >> 20} MB: not a patch')
            mod.patches.append((n, f.read_bytes()))
        else:
            i = files[real[n]]
            if i.file_size > PATCH_BYTES: raise BuildError(f'--mod {spec}: {n} is larger than {PATCH_BYTES >> 20} MB: not a patch')
            with zipfile.ZipFile(p) as z: mod.patches.append((n, z.read(i)))
    return mod


# ---- code patches: .pchtxt (IPSwitch's text) and .ips / IPS32, as writes at offsets of the module's memory image ----
def _hexnum(s): return int(s, 16) if s.lower().startswith('0x') else int(s)


def _string(s, where):   # a quoted .pchtxt value: its UTF-8 bytes, with C's escapes
    out, i = bytearray(), 0
    esc = {'n': b'\n', 't': b'\t', 'r': b'\r', '0': b'\0', '\\': b'\\', '"': b'"'}
    while i < len(s):
        c = s[i]
        if c == '\\':
            if i + 1 >= len(s) or s[i + 1] not in esc: raise BuildError(f'{where}: an unknown escape in a string')
            out += esc[s[i + 1]]; i += 2
        else: out += c.encode('utf-8'); i += 1
    return bytes(out)


def parse_pchtxt(text, where):
    """(build ID, [(image offset, bytes)]) of an IPSwitch .pchtxt. Offsets are written plus @flag offset_shift; the IPS it stands for puts the NSO's
    0x100-byte header before the image, so the image offset is the written one + the shift - 0x100. Lines under @disabled are left out; @stop ends it"""
    bid, shift, on, writes = None, 0, None, []
    for n, raw in enumerate(text.splitlines(), 1):
        line = raw.strip(); at = f'{where} line {n}'
        if '"' not in line: line = line.split('//', 1)[0].strip()
        if not line or line.startswith('#'): continue
        low = line.lower()
        if m := re.fullmatch(r'@nsobid-([0-9a-fA-F]{16,64})', line):
            if bid: raise BuildError(f'{at}: a second @nsobid (one .pchtxt patches one module)')
            bid = m[1].lower(); continue
        if low == '@stop': break
        if low == '@enabled': on = True; continue
        if low == '@disabled': on = False; continue
        if low.startswith('@flag'):
            f = low.split()
            if f[1:2] == ['offset_shift'] and len(f) == 3: shift = _hexnum(f[2]); continue
            if f[1:2] in (['print_values'], ['debug_info_start'], ['little_endian']): continue
            raise BuildError(f'{at}: unsupported {line!r}')
        if m := re.fullmatch(r'([0-9a-fA-F]{1,8})\s+(?:([0-9a-fA-F]+)|"((?:[^"\\]|\\.)*)")\s*(?://.*)?', line):
            if on is None: raise BuildError(f'{at}: a patch before @enabled or @disabled')
            if not on: continue
            if m[2] is not None and len(m[2]) % 2: raise BuildError(f'{at}: an odd number of hex digits')
            data = bytes.fromhex(m[2]) if m[2] is not None else _string(m[3], at)
            off = int(m[1], 16) + shift - 0x100
            if off < 0: raise BuildError(f'{at}: writes the NSO header, not the module')
            if data: writes.append((off, data))
            continue
        raise BuildError(f'{at}: not a .pchtxt line: {line!r}')
    if not bid: raise BuildError(f'{where}: no @nsobid- line naming the module it patches')
    return bid, writes


def parse_ips(data, where):
    """[(image offset, bytes)] of an IPS ('PATCH', 24-bit offsets, ends 'EOF') or IPS32 ('IPS32', 32-bit, ends 'EEOF') patch: offsets count the NSO's 0x100-byte header"""
    if data[:5] == b'IPS32': wide, end = 4, b'EEOF'
    elif data[:5] == b'PATCH': wide, end = 3, b'EOF'
    else: raise BuildError(f'{where}: not an IPS patch')
    i, writes = 5, []
    while True:
        if data[i:i + len(end)] == end: break
        if i + wide + 2 > len(data): raise BuildError(f'{where}: the patch ends before its {end.decode()} mark')
        off = int.from_bytes(data[i:i + wide], 'big'); size = int.from_bytes(data[i + wide:i + wide + 2], 'big'); i += wide + 2
        if i + (size or 3) > len(data): raise BuildError(f'{where}: a record runs past the end')
        if size: chunk = data[i:i + size]; i += size
        else: chunk = bytes([data[i + 2]]) * int.from_bytes(data[i:i + 2], 'big'); i += 3   # a run of one byte
        if off < 0x100: raise BuildError(f'{where}: writes the NSO header, not the module')
        if chunk: writes.append((off - 0x100, chunk))
    return writes


def build_matches(name, full):
    """Whether a patch's build ID (a file name or @nsobid; tools write 32 to 64 hex digits, some with the trailing zeros cut) names the module of build ID full (64 hex digits)"""
    s = name.lower()
    return bool(re.fullmatch(r'[0-9a-f]{16,64}', s)) and (full.startswith(s) or full.rstrip('0') == s.rstrip('0'))


# ---- the module: its image, segments and the bytes others patch ----
def _module(path):
    from porter import fpslocker
    d = path.read_bytes()
    if d[:4] != b'NSO0': return None
    try: image, key = fpslocker.nso_image(path)
    except fpslocker.Refused: return None
    segs = [struct.unpack_from('<III', d, 0x10 + i * 0x10)[1:] for i in range(3)]   # (memory offset, size) of text, ro, data
    data_end = sum(segs[2]); bss_end = data_end + struct.unpack_from('<I', d, 0x3c)[0]
    near = ((((bss_end + 0x3fff) & ~0x3fff) + 0x4000 + 0xffff) & ~0xffff) <= 0x7000000   # patch_nso.py: only a module whose patch area follows its bss keeps bss bytes
    return dict(name=path.name, image=image, key=key, full=d[0x40:0x60].hex(), segs=segs, data_end=data_end, bss_end=bss_end, near=near)


def _taken(key, extras):
    """[(start, end, whose)] that the profiles' cuts and gates (and the DM_PATCHES_EXTRA files: the 60 fps config's) write in the module of build key"""
    out = []
    for n, f in enumerate([DM / 'tools/sdk_patches.py', *sorted((DM / 'games').glob('*/patches.py')), *map(Path, filter(None, extras.split(os.pathsep)))]):
        spec = importlib.util.spec_from_file_location(f'mods_taken_{n}', f); m = importlib.util.module_from_spec(spec); spec.loader.exec_module(m)
        out += [(o, o + len(bytes.fromhex(a)), str(f)) for o, a, _, _ in getattr(m, 'CUTS', {}).get(key, [])]
        out += [(o, o + 4, str(f)) for o, _, _, _ in getattr(m, 'OBS', {}).get(key, [])]
    return out


def _cuts(mod_name, file, writes, m, taken):
    """The rewriter's CUTS rows for writes in module m: each inside its text, ro or data (or its bss, which only a near module keeps), none over another's"""
    rows = []
    for off, new in writes:
        end = off + len(new)
        init = any(s <= off and end <= s + n for s, n in m['segs'])
        bss = m['data_end'] <= off and end <= m['bss_end']
        where = f'mod {mod_name}: {file}: {off:#x}'
        if not init and not bss: raise BuildError(f'{where} is outside {m["name"]}\'s segments: not a patch for this build')
        if bss and not m['near']: raise BuildError(f'{where} writes {m["name"]}\'s bss, which the rewriter does not keep for a module this large')
        if hit := next((w for a, b, w in taken if off < b and a < end), None): raise BuildError(f'{where} overlaps a write of {hit}')
        taken.append((off, end, f'mod {mod_name} ({file})'))
        rows.append((off, (bytes(len(new)) if bss else m['image'][off:end]).hex(), new.hex(), f'mod {mod_name}: {file}'))
    return rows


def prepare(specs, exefs, modules, title_id, out, extras=''):
    """Read the --mod arguments for the game whose ExeFS folder is exefs (modules: the profile's, the ones the rewriter rewrites); out: a work folder of the
    port's. extras: DM_PATCHES_EXTRA as it is (the 60 fps config's cuts). Returns a Result"""
    res = Result(); shutil.rmtree(out, ignore_errors=True); out.mkdir(parents=True)
    mods = {n: m for n in modules if (exefs / n).is_file() and (m := _module(exefs / n))}
    cuts, taken = {}, {m['key']: _taken(m['key'], extras) for m in mods.values()}
    for i, spec in enumerate(specs):
        mod = load(spec, title_id); used, other = [], set()
        for file, data in mod.patches:
            where = f'mod {mod.name}: {file}'
            if PurePosixPath(file).suffix.casefold() == '.pchtxt':
                try: text = data.decode('utf-8-sig')
                except UnicodeError as e: raise BuildError(f'{where}: not UTF-8 text ({e})') from e
                bid, writes = parse_pchtxt(text, where)
            else: bid, writes = PurePosixPath(file).stem, parse_ips(data, where)
            m = next((m for m in mods.values() if build_matches(bid, m['full'])), None)
            if not m:
                if not re.fullmatch(r'[0-9a-fA-F]{16,64}', bid): raise BuildError(f'{where}: the file name is not a build ID')
                other.add(bid.upper()[:16]); continue
            cuts.setdefault(m['key'], []).extend(_cuts(mod.name, file, writes, m, taken[m['key']]))
            used.append(f'{m["name"]} ({len(writes)} write{"s" * (len(writes) != 1)})')
        if other: mod.notes.append(f'patches for build(s) {", ".join(sorted(other))} left out: no module of this game version has them ('
                                    + ', '.join(f'{m["name"]} {m["full"][:16].upper()}' for m in mods.values()) + ')')
        if mod.patches and not used and mod.romfs is None:
            raise BuildError(f'mod {mod.name}: none of its code patches is for this game version: ' + mod.notes[-1])
        root, nfiles = None, 0
        if mod.romfs is not None:
            if mod.zip is None: root = mod.romfs
            else:   # a ZIP's romfs folder, unpacked into the work folder (its checks done in load)
                root = out / f'{i:02d}'; pre = mod.romfs + '/'
                with zipfile.ZipFile(mod.zip) as z:
                    for info in z.infolist():
                        n = info.filename.replace('\\', '/')
                        if info.is_dir() or not n.startswith(pre): continue
                        dst = root / n[len(pre):]; dst.parent.mkdir(parents=True, exist_ok=True)
                        with z.open(info) as src, open(dst, 'wb') as f: shutil.copyfileobj(src, f, 1 << 20)
            nfiles = sum(1 for _ in Path(root).rglob('*') if _.is_file()) if Path(root).is_dir() else 0
            if nfiles: res.romfs.append(Path(root))
            else: mod.notes.append('its romfs folder is empty')
        line = f'mod {mod.name}: ' + ', '.join(filter(None, [f'code patches to {", ".join(used)}' if used else '', f'{nfiles:,} RomFS file(s)' if nfiles else ''])) 
        res.summary.append(line.rstrip(': ') if used or nfiles else f'mod {mod.name}: nothing for this game version')
        say(res.summary[-1])
        for x in mod.notes: say(f'[RED] mod {mod.name}: {x}')
    if cuts:
        res.patches = out / 'patches.py'
        body = ''.join(f'    {k!r}: [\n' + ''.join(f'        ({o:#x}, {a!r}, {b!r}, {w!r}),\n' for o, a, b, w in rows) + '    ],\n' for k, rows in cuts.items())
        res.patches.write_text(f'# Written by nx2android\'s porter from the player\'s --mod code patches (porter/mods.py)\nCUTS = {{\n{body}}}\n', encoding='utf-8', newline='\n')
    return res
