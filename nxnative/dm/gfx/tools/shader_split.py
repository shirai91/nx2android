#!/usr/bin/env python3
# All of Mario's shaders → the "package directory" dmsh_build.py understands + the shader map + the translation query answer table (thread group / shared memory of compute shaders).
# Sources (a full scan, not relying on file names): every file under RomFS (a zstd file is decompressed first, whatever its name: Mario's .zs, Paper Mario: The Thousand-Year Door's .zst; Yaz0 is decompressed, SARC is expanded member by member) and ExeFS main (NSO, lz4-decompressed), looking for
#   · BNSH ('BNSH\0\0\0\0', carried by bfsha / particle effect esetb / UI layout blarc / embedded in main):
#       +0x60 grsc block; +0x7c variation count u32; +0x80 variation table pointer (pointers are relative to the BNSH start). A variation is 0x40 bytes; the binary program is at +0x10;
#       the binary program has 6 stage pointers from +0x08: vertex, hull, domain, geometry, pixel, compute; the stage code descriptor has +0x08 control pointer, +0x10 code area pointer, +0x18 code area length, +0x1c control length.
#   · BAHS (agl's sharcb: the agl / gsys resource packs, GameAglShader in the Secred pack): file header +0x1c code region start, +0x18 code region length;
#       each binary entry in the table area is 16 bytes {code offset (relative to the code region, 0x100-aligned), 0, control length 0x880 / 0x88c (3D World 0x848), signed offset of the control relative to this entry's address}.
#       Control sections are shared between programs, so pairing goes by entry, never by finding code from a control; entries are recognized by a triple check of "control magic + code magic + consistent lengths".
#   · Unity (UnityFS bundles and the serialized files under Data, read by unityfs.py): the Switch subprograms of each Shader object; the program code = a 0x60 header + one block per stage.
#       The header is 4 i32 ×6 arrays indexed by NVN stage (0 vertex 1 pixel 2 geometry 3 hull 4 domain 5 compute): [0] unused (0 or a scratch size), [1] block offset (from +0x60, -1 = no such stage), [2] control length, [3] code length;
#       block = control section + code area. A program's vertex / pixel stages form a pair. The game's own serialized files (data.unity3d, unity default resources) carry no type trees and borrow the bundles' Shader type tree of the same hash (second pass),
#       or take the layout unityfs.py has for that hash (KNOWN_TREES) when no bundle has one (Brain Memory Training Academy, Unity 2022.3: no bundles at all)
#       Before 2019.3 (Cuphead, Unity 2017.4; found by armyja, GitHub pull request #2) a subprogram holds one stage: program code = a 0x10 header {?, ?, control length, code length} + control section
#       + code area, and the stage is not in the code but in the Shader's m_ParsedForm (unity_stages)
#       Unity 2022 (Ace Attorney Investigations Collection, 2022.3) keeps the 0x60 header in the program code, but the blob also holds parameter entries, which unity_code_blobs leaves out
#   · MSHD (MercurySteam, Metroid Dread system/shd/*.bshdat): each stage = a control section (+0x20 = control length; sometimes a small compiler option table follows) + the code area starting at the next code header;
#       NV assembly text follows the first 0x880 bytes of the control section, and SASS disassembly text follows the code area. All 478 files hold "vertex, pixel" in pairs (1, 2 or 4 pairs), paired two by two in order
#   · G2S (Koei Tecmo's KTGL, Hyrule Warriors: Age of Calamity): GLSLC compiler outputs inside the IDRK entries of the RDB data files (zlib in chunks), see idrk_shaders;
#       ROMANCE OF THE THREE KINGDOMS 8 REMAKE's newer RDB keeps them in .fdata files (a PDRK header, then IDRK entries of zlib or LZ4 chunks)
#   · SPKG (the older KTGL of Fire Emblem: Three Houses): shader packages of G2S containers, loose and inside the LINKDATA archive DATA0.bin / DATA1.bin, see kt_shaders and linkdata_jobs
#   · SDF (Capcom's RE Engine, Monster Hunter Rise): shader definitions inside the PAK archives (KPKA, entries zstd / deflate compressed), only the newest copy of each path, see kpka_jobs and sdf_shaders
#   · LSPK (Larian's packages, Divinity: Original Sin 2 - Definitive Edition): GLSLC outputs in the zlib stream of each .bshd member (stored or LZ4 in the package), see lspk_entries and lspk_shaders
#   · Trinity packs (Game Freak, Pokémon Legends: Z-A): BNSH inside the files of arc/data.trpfs (Oodle Mermaid, decoded by the game's own decoder in the Mac host), see trpfs_jobs and trinity_shaders
#   · SPK (Capcom's MT Framework, The Great Ace Attorney Chronicles): the shader package inside an ARC archive (zlib entries), code area + control section per shader, see mtarc_members and mtspk_shaders
#   · BEA (NintendoWare Bezel Engine archives, Big Brain Academy: Brain vs. Brain): BNSH in the .bfsha entries of the archives (zstd entries), see bea_members
#   · GFPAK (Game Freak, Pokémon Legends: Arceus): BNSH entries of the archives under bin/archive (Oodle Kraken, decoded by the game's own decoder when DM_OODLE_HOST is set), see gfpak_members
#   · MGFX (MonoGame effects, Celeste): the effects in its XNB files and SpriteBatch's in main, each shader a control section and a code area, see mgfx_effect
#   · dvdbnd (FromSoftware, Dark Souls Remastered): GLSLC outputs in the BND3 archives (DCX zlib entries) of the .bdt files, indexed by the .bhd5 beside each, see bhd5_entries and bdt_shaders
#   · Frostbite (EA SPORTS FC 27): the CompiledBytecode resources of the bundles its superbundle tables (.toc) list, in its cas files (Oodle Leviathan, decoded by the game's own decoder in the
#       Mac host), each a VNVN record with one code area and control section (frostbite.py), see frostbite_jobs and frostbite_shaders
#   · Diablo III's packages (Diablo III: Eternal Collection's .cpk files, not CRI's): control sections each followed by its code area in the zlib streams of the game's SNO assets, see d3cpk.py and d3cpk_shaders
#   · data.arc (Super Smash Bros. Ultimate, smash_arc.py): GLSLC outputs in its SSBH shader databases and BNSH in its effects and UI layouts, each of its current files (zstd) scanned, see smash_arc_jobs
#   · PKZ (PlatinumGames, Bayonetta 3): shader objects (VSO / PSO / CSO / HSO / DSO, a control section and a code area each) in the DAT archives of the PKZ entries (Oodle Kraken, decoded by the
#       game's own decoder in the Mac host), see pkz_entries, pgdat_members and pg_shader
#   · Monolith archives (Xenoblade Chronicles 3: bf3.arh index + bf3.ard data): HCPS shader archives (a control section and a code area per stage, vertex / pixel per program) in the files and in
#       their xbc1 streams (zstd / zlib), see arh_entries, ard_shaders and spch_shaders
#   · LCD1 files (Lancarse's engine, Cardfight!! Vanguard Dear Days 2): 'LCD1', u32 length, one zlib stream; its materials (*.lcmtl.lgx) and shader packages (*.shader.lgx) hold whole
#       GLSLC outputs (output version 0x1c.2, unlike the 0x1d.3 ones of its pack.*.obj files), which the game draws with; read in every game, but only a file whose zlib stream
#       inflates to the length in its header (lcd1_inflate), so a file that merely starts with 'LCD1' goes on to the other readers
#   · control sections loose in main, in no GLSLC output or BNSH file (Advance Wars 1+2: Re-Boot Camp's Bink 2 shaders): paired with their code areas by data records or adjacency, see raw_shaders
#   · Octane zips (Digital Eclipse's Octane engine, Toy Story 3 Complete Edition): deflate members behind a leading end-of-central-directory record; the .tfx effects hold, after the D3D9
#       bytecode of the PC build, each NVN stage as its code area immediately followed by its control section, see octane_members and octane_shaders; read only for a profile
#       with shader_octane on (game.tsv), so no other game's split changes
#   · Alchemy IGA archives (Crash Team Racing Nitro-Fueled: archives/*.pak, IGA version 13): members stored or in LZMA1 chunks of 0x8000 bytes; the GLSLC outputs in its members
#       (shaders_nx.pak) are read, see iga_members; migrated from seedds nxnative (dm/gfx/tools/iga.py) and read for every game as there
#   · one stage per file (GRANDIA HD Collection: *.ncso, shaders/*.bin): u32 control length, control section, u32 code length, code area, see sized_sections
#   · NMPL shader archives (Village in the Shade: data/shader_1_00.dat, an 'FAFULLFSF' pack, stored): one entry per stage, 'NMPL_NVN' + 0xc11c + 'SHADER' then u32 ×8 {0x30, control offset,
#       code offset, ?, control length, code length, ?, ?} (offsets from the entry); an 'NMPL_DXC' entry of the PC build sits before each. Vertex / pixel alternate, paired in order, see nmpl_shaders
#   · Falcom packs (Ys VIII: data.dat, 14.6 GB, 'FAFULLFS', stored): whole GLSLC outputs as members (nxshader/*.nvn), read through the pack's own table, see falcom_members
#   · REDengine 3 (The Witcher 3): GLSLC outputs in RDHS material caches and FZLC static caches, see rdhs_shaders and fzlc_shaders
# Code area: 0x30 header + (graphics) 0x50 SPH + instructions; header magic 0x12345678 for graphics, 0x12345679 for compute. The control section starts with 0x98761234, +0x704 = code area length,
#   +0x700 = start of the c1 constant segment within the code area; for compute +0x748 thread group xyz (u32 ×3), +0x754 shared memory bytes (checked one by one against PC reflection on D2R's 22 compute shaders).
# Stage: BNSH uses the stage slot; BAHS uses bits 10..13 of SPH word 0 (1 vertex 2 hull 3 domain 4 geometry 5 pixel), and a compute header means compute.
# Key = sha256(first 0x880 bytes of the control section (its own length when control +0x20 says it is shorter, see ctl_len) + code area)[:16], the same as the host's prog_get: in this game many shaders share a control section but differ in code
#   (SecredUber's 16600 stage shaders have only 3079 distinct control sections, with 6367 cases of same control, different code), so hashing the control alone picks the wrong library.
# Output: <package dir>/<stage>_<source group>.bin, each record = 'BTCDBTCD' + header (+0x28 control length, +0x2c code length) padded to 0x38 + code area + control section, one copy per key;
#   map rows have the same columns as D2R's shader_map.tsv (column 5 records where the key first appeared); the answer table has one row per compute shader {"local", "shared"} (shared memory rounded up to 16 bytes, as D2R did).
# Usage: shader_split.py <RomFS dir> <ExeFS main> <output package dir> <output map> <output answer table> [<output pair table>]   (decompressing main needs lz4: run with dm's venv python)   Environment J=concurrency (default 8)
#   With an update: give RomFS and main as comma-separated lists (base game first, e.g. data/v0/RomFS,data/v327680/RomFS); the output is the union of both versions (see main())
#   Unity type trees need Unity's common string table, which is taken from the first main
# Pair table: (vertex key, pixel key) of every BNSH variation (every Unity program); dmsh_build uses it to give vertex shaders the outputs their pixel shaders read but they do not write (see dmsh_build.py vs_pad)
import base64, collections, concurrent.futures as cf, hashlib, json, os, posixpath, re, struct, subprocess, sys, zlib
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../games')); import game as _game
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__))); import uepak, eabig
GAME = _game.load()   # the current game profile (DM_GAME, required): source group rules and the table header note
GROUPS, NOTE = GAME.pairs('shader_groups'), GAME.get('shader_note')
LOOSE_MONO = tuple(GAME.words('shader_loose_monolith', ''))   # extensions of loose Monolith files that carry HCPS shader archives (Xenoblade Chronicles: Definitive Edition: .wishp .wismt .wismda .wiefb .wimdo); empty: none are scanned
INLINE = GAME.get('shader_inline', 'off') == 'on'   # main holds control sections each followed at once (control +0x20 bytes on, no alignment) by its code area (raw_shaders; Sakuna: Of Rice and Ruin); off: only the code-built addresses
OCTANE = GAME.get('shader_octane', 'off') == 'on'   # Octane zips are read (octane_members / octane_shaders; Toy Story 3 Complete Edition); off: such files go the way they always did
STAGE5 = GAME.get('shader_stage5_compute', 'off')   # stage 5 of an SLCT program with no code-area header is read as compute (Xenoblade Chronicles X: Definitive Edition's sts.ard; Xenoblade Chronicles: Definitive Edition gets the same from shader_loose_monolith): on / off
if STAGE5 not in ('on', 'off'): sys.exit(f'{GAME.id}: shader_stage5_compute must be on or off: {STAGE5}')
STAGE5_CS = bool(LOOSE_MONO) or STAGE5 == 'on'
# The sources are what the game files hold, with no profile switch: GLSLC outputs in main (glslc_shaders), the outputs the game compiles at run time when a capture is there (DM_GLSLC_CAPTURE,
# hle_glslc.c), the shader code archives of Unreal paks once decoded on the Mac (uepak.py, DM_OODLE_JOB, hle_oodle.c); the NSP script decides from the files which of the last two to make

CTL_MAGIC, GFX_MAGIC, CS_MAGIC = bytes.fromhex('34127698'), bytes.fromhex('78563412'), bytes.fromhex('79563412')
STAGES = ['vs', 'hs', 'ds', 'gs', 'ps', 'cs']
SPH_STAGE = {1: 'vs', 2: 'hs', 3: 'ds', 4: 'gs', 5: 'ps'}
def sph_stage(code):
    """A graphics code area's stage from its SPH word 0: shader type in bits 10..13. Catherine: Full Body's GLSLC (SDK 8.2.1, GPU code version 1.15) writes 0 there in every vertex shader
    (word 0 = 0x0061: SPH type 1 VTG, version 3), in its shaders_binary files and in what it compiles at run time, where every other game's vertex shaders have 1 (0x0461); Ryujinx's ShaderHeader
    reads a graphics header's 0 as a vertex shader as well, so it is one here"""
    w = struct.unpack_from('<I', code, 0x30)[0]
    return 'vs' if (w >> 10) & 0xf == 0 and w & 0x1f == 1 else SPH_STAGE.get((w >> 10) & 0xf)
STAGE_NAME = {'vs': 'vertex', 'hs': 'hull', 'ds': 'domain', 'gs': 'geometry', 'ps': 'pixel', 'cs': 'compute'}   # shader_map.tsv column 3

def red(msg): sys.exit('[RED] ' + msg)

def zstd_mod():
    """The zstd module: compression.zstd from Python 3.14, its backport before (pip install backports.zstd), the same API"""
    try: from compression import zstd
    except ImportError:
        try: from backports import zstd
        except ImportError: red(f'Python {sys.version_info[0]}.{sys.version_info[1]} has no compression.zstd (3.14+): pip install backports.zstd')
    return zstd

def ctl_len(ctl):
    """Number of control bytes in the key: control +0x20 holds the section's own length. Every control section of Mario, Fire Emblem Engage, Metroid Dread and 13 Sentinels is at least 0x880 bytes, so the first 0x880 are used;
    SDK 10's Super Mario 3D World + Bowser's Fury has 2,888 that are only 0x850 bytes (the bfsha in ShaderData, 6 layouts), with other data right after them, so only their own length is used (the same as the host's keys_hash)"""
    n = struct.unpack_from('<I', ctl, 0x20)[0]
    return n if 0x760 <= n < 0x880 else 0x880

KEY_SKIP = tuple(int(x, 0) for x in GAME.get('shader_key_skip', '0+0').split('+'))   # control bytes the keys hash as zeros (key_ctl); dm/games/game.py checks the form
def key_ctl(ctl):
    """The control bytes in the key: ctl_len of them, with the profile's shader_key_skip range as zeros (the host's keys_hash does the same). EA SPORTS FC 27's renderer keeps one copy of the
    control sections that differ only in GLSLC's compile information (+0x7d0..+0x7e7), so at run time those bytes name another shader"""
    n, (o, k) = ctl_len(ctl), KEY_SKIP; c = ctl[:n]
    return c[:o] + bytes(k) + c[o + k:] if k and o + k <= n else c

def skey(ctl, code):
    return hashlib.sha256(key_ctl(ctl) + code).hexdigest()[:16]

def same_shader(a, b):
    """Two copies of one key hold the same shader: the code areas are equal, and so are the control sections up to their own length (control +0x20). Pokémon Legends: Z-A's UI layout archives
    (__ArchiveShader.bnsh inside the .truiv packs) give 104 KB control sections whose stage descriptor length runs 456 bytes past their own length, and those trailing bytes differ between copies"""
    (ca, ka), (cb, kb) = a, b
    n = struct.unpack_from('<I', ca, 0x20)[0] if len(ca) >= 0x24 else len(ca)
    n = n if 0x760 <= n <= min(len(ca), len(cb)) else max(len(ca), len(cb))
    (o, k) = KEY_SKIP   # the bytes the key leaves out may differ
    if k and o + k <= n: ca, cb, n = ca[:o] + ca[o + k:n], cb[:o] + cb[o + k:n], n - k
    return ka == kb and ca[:n] == cb[:n]

def check(where, st, ctl, code):
    """control section and code area consistent; returns the reason if not"""
    # an inflated bundle resource may hold a section of just the magic: ctl_len reads the length field at +0x20, so it needs 0x24 bytes
    if len(ctl) < 0x24 or ctl[:4] != CTL_MAGIC or len(ctl) < ctl_len(ctl): return 'bad control section'
    # a compute code area may have no header (SDK 10's Super Mario 3D World + Bowser's Fury and D2R: instructions start at +0; dmsh_build strips only a 0x12345679 header)
    if st == 'cs' and code[:4] in (CS_MAGIC, GFX_MAGIC) and code[:4] != CS_MAGIC or st != 'cs' and code[:4] != GFX_MAGIC: return 'code area header magic does not match the stage'
    if struct.unpack_from('<I', ctl, 0x704)[0] != len(code): return 'control +0x704 does not match the code area length'
    return None

def bnsh_shaders(d, base, label):
    if d[base + 0x60:base + 0x64] != b'grsc': red(f'{label} BNSH @{base:#x} has no grsc block')
    nvar, pvar = struct.unpack_from('<IQ', d, base + 0x7c)
    out = []
    for v in range(nvar):
        prog = struct.unpack_from('<Q', d, base + pvar + 0x40 * v + 0x10)[0]
        if not prog: continue
        for si, st in enumerate(STAGES):
            sc = struct.unpack_from('<Q', d, base + prog + 8 + 8 * si)[0]
            if not sc: continue
            pctl, pcode, ncode, nctl = struct.unpack_from('<QQII', d, base + sc + 8)
            ctl, code = d[base + pctl:base + pctl + nctl], d[base + pcode:base + pcode + ncode]
            why = check(label, st, ctl, code)
            if why: red(f'{label} BNSH @{base:#x} variation {v} {st}: {why}')
            out.append((f'{label}#BNSH@{base:#x}#var{v}', st, ctl, code))
    return out

def bahs_shaders(d, label):
    region, rsz = struct.unpack_from('<I', d, 0x1c)[0], struct.unpack_from('<I', d, 0x18)[0]
    if region + rsz > len(d): red(f'{label} BAHS code region out of bounds')
    out = []
    for a in range(0, region - 16, 4):
        off, z, csz, rel = struct.unpack_from('<IIIi', d, a)
        if z or not (csz in (0x880, 0x88c) or 0x760 <= csz < 0x880) or off % 0x100: continue   # control length: Mario 0x880 / 0x88c, 3D World's BAHS version 9 0x848
        c = a + rel
        if c < 0 or c + csz > region or d[c:c + 4] != CTL_MAGIC: continue
        n = struct.unpack_from('<I', d, c + 0x704)[0]
        if off + n > rsz: continue
        code, ctl = d[region + off:region + off + n], d[c:c + csz]
        st = 'cs' if code[:4] == CS_MAGIC else sph_stage(code) if code[:4] == GFX_MAGIC else None
        if not st or check(label, st, ctl, code): continue
        out.append((f'{label}#BAHS@{a:#x}', st, ctl, code))
    return out

def mshd_shaders(d, label):
    out, c = [], d.find(CTL_MAGIC)
    while c >= 0:
        nctl = struct.unpack_from('<I', d, c + 0x20)[0]
        g = d.find(GFX_MAGIC, c + nctl)
        if nctl < 0x880 or g < 0 or g - c - nctl > 0x400: red(f'{label} MSHD control section @{c:#x}: length {nctl:#x}, no code area header after it')
        ncode = struct.unpack_from('<I', d, c + 0x704)[0]
        ctl, code = d[c:c + nctl], d[g:g + ncode]
        st = sph_stage(code)
        if st != ('vs', 'ps')[len(out) % 2]: red(f'{label} MSHD @{c:#x}: stage {len(out)} is {st}, not alternating vertex / pixel')
        why = check(label, st, ctl, code)
        if why: red(f'{label} MSHD @{c:#x} {st}: {why}')
        out.append((f'{label}#MSHD#var{len(out) // 2}', st, ctl, code))
        c = d.find(CTL_MAGIC, g + ncode)
    if len(out) % 2: red(f'{label} MSHD: {len(out)} stages, not in pairs')
    return out

NMPL, FAFULL = b'NMPL_NVN', b'FAFULLFS'
def nmpl_shaders(d, label):
    out, e = [], d.find(NMPL)
    while e >= 0:
        if d[e + 10:e + 16] != b'SHADER': red(f'{label} NMPL_NVN @{e:#x}: no SHADER tag')
        _, pctl, pcode, _, nctl, ncode = struct.unpack_from('<6I', d, e + 16)
        ctl, code = d[e + pctl:e + pctl + nctl], d[e + pcode:e + pcode + ncode]
        st = 'cs' if code[:4] == CS_MAGIC else sph_stage(code) if code[:4] == GFX_MAGIC else None
        why = 'no code area header' if not st else check(label, st, ctl, code)
        if why: red(f'{label} NMPL_NVN @{e:#x}: {why}')
        out.append((f'{label}#NMPL@{e:#x}', st, ctl, code))
        e = d.find(NMPL, e + pcode + ncode)
    # a program = a vertex entry and the pixel entry after it: name both by the vertex entry so var_pairs pairs them
    for i in range(len(out) - 1):
        if out[i][1] == 'vs' and out[i + 1][1] == 'ps': w = out[i][0] + '#var'; out[i], out[i + 1] = (w,) + out[i][1:], (w,) + out[i + 1][1:]
    return out

def falcom_members(path):
    """Nihon Falcom's pack (Ys VIII: data.dat, 28,635 members in 14.6 GB, all stored): 'FAFULLFS', u64 member count, u64 name block offset, u64 its length, u64 table offset; the table has a
    0x30-byte entry per member {u64 hash, u64 name offset in the block, u64 0, u64 length, u64 offset, u64 time}. → [(name, offset, length)] of the members that start with a GLSLC output, so
    the pack is never read whole (on an 8 GB PC that filled the swap). None when the table does not fit the file or no member is one: the whole-file readers take it as before (Village in the
    Shade's NMPL pack)"""
    size = os.path.getsize(path)
    with open(path, 'rb') as f:
        h = f.read(0x28)
        if len(h) < 0x28 or h[:8] != FAFULL: return None
        n, names_at, names_len, table = struct.unpack_from('<4Q', h, 8)
        if not n or table + 0x30 * n > size or names_at + names_len > size: return None
        f.seek(names_at); names = f.read(names_len); f.seek(table); t = f.read(0x30 * n); out = []
        for _, nm, _, ln, off, _ in struct.iter_unpack('<6Q', t):
            if nm >= names_len or off + ln > size: return None
            f.seek(off)
            if ln >= 0x48 and f.read(4) == b'\x91\x68\x86\x19': out.append((names[nm:names.find(b'\0', nm)].decode('utf-8', 'replace'), off, ln))
    return out or None

def lcd1_inflate(path):
    """A Lancarse LCD1 file ('LCD1', u32 inflated length, one zlib stream; Cardfight!! Vanguard Dear Days 2's *.lgx) → its inflated bytes; None when the stream does not inflate to that length
    (another engine's file that starts with the same 4 bytes)"""
    d = open(path, 'rb').read()
    try: z = zlib.decompress(d[8:])
    except zlib.error: return None
    return z if len(d) >= 8 and len(z) == struct.unpack_from('<I', d, 4)[0] else None

def gsc_shaders(d, label, strict=True):
    """Atlus GFD shader records (Persona 5 Royal): each record is 'HNSHV002' and a big-endian header (+8 u32 record length), then one or more whole GLSLC control sections (a little-endian
    CTL_MAGIC section), each with its code area right behind it, not aligned. The .GSC files ('GFS0', BASE/GFDNXHHPRESET*.GSC in ALL_USEU.CPK) hold one stage per record; main holds records
    of up to 121 stages (its built-in shaders, read in every game's main). Every control section inside the record's length is read. strict off (main): a marker whose length does not fit is not a record
    and is passed over without a [RED] line"""
    out, pos = [], 0
    while (m := d.find(b'HNSHV002', pos)) >= 0:
        size = struct.unpack_from('>I', d, m + 8)[0] if m + 12 <= len(d) else 0
        if not 0x10 < size <= len(d) - m:
            if strict: red(f'{label} GSC record @{m:#x}: length {size:#x} does not fit the file')
            pos = m + 8; continue
        end, n0 = m + size, len(out)
        c = d.find(CTL_MAGIC, m, end)
        while c >= 0:
            nctl, ncode = struct.unpack_from('<I', d, c + 0x20)[0], struct.unpack_from('<I', d, c + 0x704)[0] if c + 0x708 <= end else 0
            ctl, code = d[c:c + nctl], d[c + nctl:c + nctl + ncode]
            st = glslc_stage(ctl, code) if ncode and c + nctl + ncode <= end else None
            why = check(label, st, ctl, code) if st else 'past the record end'
            if why: print(f'[RED] {label} GSC @{c:#x} {st}: {why}', flush=True); c = d.find(CTL_MAGIC, c + 4, end); continue
            out.append((f'{label}#GSC@{c:#x}', st, ctl, code)); c = d.find(CTL_MAGIC, c + nctl + ncode, end)
        if len(out) == n0 and strict: red(f'{label} GSC record @{m:#x}: no control section')
        pos = end
    return out

# DrinkBox container reader adapted from seedds/nxnative df20cc2.
DBX = b'SHADERS\0'
DBX_UNIFORM = 127   # fixed-size uniform descriptor: char name[124] + 3 binding bytes (Guacamelee! 2 main +0x62e1c / +0x67518)
DBX_ENTRY = 29      # <6IBI: name_off, entry_off, u_start, u_cnt, data_off, data_len, kind (0 vs / 1 ps), shader_id (+0x62fe4)
DBX_BLOB_HEAD = 20  # <5I: code_len, ctl_len, n_uniforms, cbuf_size, flags (+0x67448 / +0x67500)

def dbx_shaders(d, label):
    """DrinkBox's SHADERS container (Guacamelee! STCE and Guacamelee! 2 shaders.dat.nx; verified against Guacamelee! 2 main +0x62ba0 and +0x673f0):
      'SHADERS\\0' + u8 endian (1 = little-endian)
      + u32 strtab_len + strtab (NUL-terminated UTF-8 shader source names and entry names)
      + u32 uniform_count + uniform_count * 127-byte uniform descriptors
      + u32 data_len + data (16-byte-aligned shader blobs)
      + u32 shader_count + shader_count * 29-byte entries ending at EOF.
    Each blob in data is a 20-byte header {u32 code_len, u32 ctl_len, u32 n_uniforms, u32 cbuf_size, u32 flags}, n_uniforms * 127-byte uniform descriptors,
    the GPU code area (code_len bytes), and the NVN control section (ctl_len bytes, 0x838 here).
    The engine caches pipelines in a vs_count * ps_count table (main +0x63300), so its shaders are single-stage programs paired through separable_pairs."""
    where = f'{label} SHADERS'
    if len(d) < 13 or d[:8] != DBX: red(f'{where}: truncated header')
    endian, strtab_len = struct.unpack_from('<BI', d, 8)
    if endian != 1: red(f'{where}: unsupported endian flag {endian}')
    strtab = span(d, 13, strtab_len, f'{where} string table')
    pos = 13 + strtab_len
    uniform_cnt, = field(d, '<I', pos, f'{where} uniform count'); pos += 4
    uniform_bytes = uniform_cnt * DBX_UNIFORM
    if uniform_bytes > len(d) - pos:
        red(f'{where}: {uniform_cnt} uniform records ({uniform_bytes:#x} bytes at {pos:#x}) lie outside the {len(d):#x} bytes there are')
    pos += uniform_bytes
    data_len, = field(d, '<I', pos, f'{where} data length'); pos += 4
    if data_len > len(d) - pos:
        red(f'{where}: {data_len:#x} bytes of shader data at {pos:#x} lie outside the {len(d):#x} bytes there are')
    data_start = pos; pos += data_len
    shader_cnt, = field(d, '<I', pos, f'{where} entry count'); pos += 4
    table_bytes = shader_cnt * DBX_ENTRY
    if pos + table_bytes != len(d):
        red(f'{where}: {shader_cnt} entries ({table_bytes:#x} bytes at {pos:#x}) do not end at file size {len(d):#x}')

    def cstr(off, what):
        if off >= len(strtab): red(f'{what}: string offset {off:#x} lies outside the {len(strtab):#x}-byte string table')
        end = strtab.find(0, off)
        if end < 0: red(f'{what}: unterminated string at {off:#x}')
        try: text = strtab[off:end].decode('utf-8')
        except UnicodeDecodeError: red(f'{what}: string at {off:#x} is not UTF-8')
        if any(ch in text for ch in '\t\r\n'): red(f'{what}: string {text!r} contains a control character that would break the shader map')
        return text

    entries = []
    for i in range(shader_cnt):
        item = f'{where} entry {i}'
        name_off, entry_off, u_start, u_cnt, d_off, d_sz, kind, _ = struct.unpack_from('<6IBI', d, pos + i * DBX_ENTRY)
        name, entry = cstr(name_off, f'{item} name'), cstr(entry_off, f'{item} entry')
        if u_start > uniform_cnt or u_cnt > uniform_cnt - u_start:
            red(f'{item} ({name}:{entry}): uniform range [{u_start}, {u_start + u_cnt}) lies outside {uniform_cnt} uniforms')
        if kind not in (0, 1):
            red(f'{item} ({name}:{entry}): unsupported shader kind {kind}')
        if d_sz < DBX_BLOB_HEAD or d_off > data_len or d_sz > data_len - d_off:
            red(f'{item} ({name}:{entry}): blob ({d_sz:#x} bytes at {d_off:#x}) lies outside the {data_len:#x}-byte data section')
        entries.append((i, name, entry, u_cnt, d_off, d_sz, kind))

    # Validate non-overlapping blobs before copying code or control sections.
    cursor = 0
    for _, name, entry, _, d_off, d_sz, _ in sorted(entries, key=lambda e: (e[4], e[5])):
        if d_off < cursor: red(f'{where} ({name}:{entry}): shader blob at {d_off:#x} overlaps preceding blob ending at {cursor:#x}')
        cursor = d_off + d_sz

    out = []
    for i, name, entry, u_cnt, d_off, d_sz, kind in entries:
        item = f'{where} entry {i} ({name}:{entry})'
        base = data_start + d_off
        code_len, nctl, n_uni, _, _ = struct.unpack_from('<5I', d, base)
        if n_uni != u_cnt:
            red(f'{item}: blob uniform count {n_uni} does not match entry count {u_cnt}')
        code_off = DBX_BLOB_HEAD + DBX_UNIFORM * n_uni
        ctl_off = code_off + code_len
        if ctl_off + nctl != d_sz:
            red(f'{item}: blob spans ({code_off:#x} + {code_len:#x} + {nctl:#x}) do not match entry size {d_sz:#x}')
        code = d[base + code_off:base + ctl_off]
        ctl = d[base + ctl_off:base + ctl_off + nctl]
        if ctl[:8] == CTL_MAGIC + b'\xc9\0\0\0': red(f'{item}: unsupported NVN2 control section')
        if code[:4] != GFX_MAGIC or len(code) < 0x80:
            red(f'{item}: graphics code area ({len(code):#x} bytes) missing header or truncated SPH')
        st = sph_stage(code)
        expected = ('vs', 'ps')[kind]
        if st != expected:
            red(f'{item}: code stage {st!r} does not match entry stage {expected!r}')
        why = check(item, st, ctl, code)
        if why: red(f'{item}: {why}')
        out.append((f'{label}#SHDR#{name}:{entry}', st, ctl, code))
    return out


def glslc_stage(ctl, code):
    """A GLSLC output's stage, from its code area's header (graphics: the SPH's stage bits), or compute when the code has no header and the control's thread group (+0x748) is filled"""
    headerless_cs = code[:4] not in (CS_MAGIC, GFX_MAGIC) and len(ctl) >= 0x754 and all(struct.unpack_from('<3I', ctl, 0x748))
    return 'cs' if code[:4] == CS_MAGIC or headerless_cs else sph_stage(code) if code[:4] == GFX_MAGIC and len(code) >= 0x34 else None

def glslc_section(d, h, size):
    """The GPU code sections of the GLSLC output at h, from its section headers: output +0x4c = section count, section i's header at +0x90 + 0x90 i = {u32 size, u32 data offset (from the
    output), u32 type (0 = GPU code)}; a GPU code header adds +0x30 control offset, +0x34 code offset (both from the section's data), +0x38 code length, +0x3c control length.
    → [(control, code)] of each GPU code section, or None"""
    n, secs = struct.unpack_from('<I', d, h + 0x4c)[0], []
    if not 0 < n <= 16 or h + 0x90 * (n + 1) > len(d): return None
    for i in range(n):
        s = h + 0x90 + 0x90 * i
        ssz, soff, typ = struct.unpack_from('<3I', d, s)
        if typ: continue
        co, ko, kn, cn = struct.unpack_from('<4I', d, s + 0x30)
        if soff + ssz > size or co + cn > ssz or ko + kn > ssz: return None
        secs.append((d[h + soff + co:h + soff + co + cn], d[h + soff + ko:h + soff + ko + kn]))
    return secs

def glslc_program(d, h, size, label):
    """A GLSLC output of several stages, compiled together as one program (Baba Is You: each of the 120 outputs in Assets.dat holds a pixel and a vertex shader, then a reflection section): every
    GPU code section by the section headers. Its stages pair with each other (var_pairs), not as single-stage programs (separable_pairs). [] when a section fails the triple check or two share a stage"""
    secs = glslc_section(d, h, size) or []
    sts = [glslc_stage(ctl, code) for ctl, code in secs]
    if len(secs) < 2 or len(set(sts)) < len(sts) or any(not st or check(label, st, ctl, code) for st, (ctl, code) in zip(sts, secs)): return []
    return [(f'{label}#GLSLC@{h:#x}#var', st, ctl, code) for st, (ctl, code) in zip(sts, secs)]

def glslc_shaders(d, label, need=True):
    """GLSLC compiler outputs (838 in 13 Sentinels' main read-only segment, one stage each): from the magic 0x19866891, +0x44 = the whole output's length; an output of one stage holds exactly one control section with the code area right after it (control +0x20 = control length),
    one of several stages is read by its section headers (glslc_program).
    The magic is only 4 bytes, so only outputs that pass the triple check are kept. Every game's main is searched: Unity's player has 11 of its own (Fire Emblem Engage, Ace Attorney Investigations
    Collection) beside the game's shaders in its bundles, KTGL and Vanillaware's engine compile theirs into main (13 Sentinels: 838), the others have none.
    need: stop when there is none (a capture file); a Koei Tecmo G2S container (idrk_shaders) or a main may hold none.
    SDK 6's GLSLC (output version 0x1d.2, Fire Emblem: Three Houses) writes 0x848- and 0x850-byte control sections (ctl_len's lower range) and compute code with no 0x12345679 header: the instructions
    start at code +0 (the first word is a scheduling word), and the stage then comes from the control's thread group (+0x748), which only compute sections fill. Its few version-0x1d.0 outputs keep
    something else at control +0x20 (odd values such as 0x136b), so a length that is not a multiple of 4 is not a control length"""
    out = []
    for m in re.finditer(b'\x91\x68\x86\x19', d):
        h = m.start()
        # a resource block of a bundle (bnd2_shaders) is untrusted: the magic's 4 bytes may be all it holds
        if h + 0x48 > len(d): continue
        size = struct.unpack_from('<I', d, h + 0x44)[0]
        c = d.find(CTL_MAGIC, h, h + size) if 0x760 < size <= len(d) - h else -1
        if c < 0: continue
        if d.find(CTL_MAGIC, c + 4, h + size) >= 0:
            out += glslc_program(d, h, size, label); continue
        # the found control magic may end the block short of its own header
        if c + 0x708 > len(d): continue
        nctl, ncode = struct.unpack_from('<I', d, c + 0x20)[0], struct.unpack_from('<I', d, c + 0x704)[0]
        ctl, code = d[c:c + nctl], d[c + nctl:c + nctl + ncode]
        st = glslc_stage(ctl, code) if nctl >= 0x760 and not nctl & 3 and c + nctl + ncode <= h + size else None
        if not st or check(label, st, ctl, code):
            # SDK 4's GLSLC (output version 0x20.4, Dark Souls Remastered: 44 of main's 72 outputs and the pixel shaders in its archives) writes control sections whose +0x20 is
            # 12 bytes short of their length, so the code area is not right after it; the output's own section header says where both are (glslc_section). Only outputs the rule
            # above rejects are read this way: on every output it keeps (1,073 in 13 Sentinels, Three Houses, FINAL FANTASY TACTICS, Engage and Age of Calamity) both give the same key
            sec = glslc_section(d, h, size)
            if not sec or len(sec) != 1: continue
            (ctl, code), = sec; st = glslc_stage(ctl, code)
            if not st or check(label, st, ctl, code): continue
        else:
            # Cardfight!! Vanguard Dear Days 2's pack.*.obj (output version 0x1d.3): 56 headerless compute outputs keep 0x80 bytes between the control's own length (+0x20, 0x8d18 in one)
            # and the code area; the section header gives the code's true start (0x8d98), and the device draws with that code (missing-shader capture fd552bc71b96e0f4). The rule
            # runs in every game, but only on that shape: both readings compute, the section's control longer than +0x20 says and starting with the same bytes, the code of the same
            # length. In those 56 the section's control is 0x80 bytes longer, and so is the code's start; an output of any other shape keeps the key it had (2026-12-07)
            sec = glslc_section(d, h, size)
            if sec and len(sec) == 1 and st == 'cs' and len(sec[0][0]) > len(ctl) and sec[0][0][:len(ctl)] == ctl and len(sec[0][1]) == len(code) \
                    and sec[0][1] != code and glslc_stage(*sec[0]) == 'cs' and not check(label, 'cs', *sec[0]): ctl, code = sec[0]
        out.append((f'{label}#GLSLC@{h:#x}', st, ctl, code))
    if not out and need: red(f'{label}: no GLSLC output')
    return out

IDRK, PDRK = b'IDRK0000', b'PDRK0000'

def bl_shader_archive(data, image, label):
    """BL's Shader.dat wraps one ARC in a ZIP. Undo the three-bit circular shift and the two repeating XOR tables used by the game before it inflates the member.
    The ZIP magic identifies word 8 of the first table in main. The second table follows the first, and the recovered ZIP header and member CRC verify the candidate."""
    import io, zipfile

    if len(data) < 30:
        return []
    shifted = bytes(((a << 3) & 0xff) | (b >> 5) for a, b in zip(data, data[1:] + data[:1]))
    marker = (struct.unpack_from('<I', shifted)[0] ^ int.from_bytes(b'PK\x03\x04', 'little')).to_bytes(4, 'little')
    for match in re.finditer(re.escape(marker), image):
        start = match.start() - 8 * 4
        if start < 0 or start % 4 or start + 32 * 4 > len(image):
            continue
        masks = struct.unpack_from('<32I', image, start)
        _, version_flags, method_time, date_crc = (word ^ masks[i + 8] for i, word in enumerate(struct.unpack_from('<4I', shifted)))
        if not 10 <= (version_flags & 0xffff) <= 63 or method_time & 0xffff not in (zipfile.ZIP_STORED, zipfile.ZIP_DEFLATED):
            continue
        second_start = (date_crc >> 24) & 0x7f
        decoded = bytearray(shifted)
        for i, (word,) in enumerate(struct.iter_unpack('<I', shifted[:len(shifted) & ~3])):
            mask = masks[(8 + i) % 15]
            if i >= 4:
                mask ^= masks[15 + (second_start + i - 4) % 17]
            struct.pack_into('<I', decoded, i * 4, word ^ mask)
        try:
            with zipfile.ZipFile(io.BytesIO(decoded)) as archive:
                entries = archive.infolist()
                if len(entries) != 1 or entries[0].header_offset != 0:
                    red(f'{label}: expected one ZIP member')
                member = entries[0]
                raw = archive.read(member)
        except (ValueError, RuntimeError, zipfile.BadZipFile, zlib.error) as e:
            red(f'{label}: cannot decode BL shader archive: {e}')
        if not raw.startswith(b'ARC\0\0\1'):
            red(f'{label}#{member.filename}: expected BL ARC version 0x100')
        return glslc_shaders(raw, f'{label}#{member.filename}')
    return []

def idrk_entries(d):
    """Koei Tecmo RDB data files (Hyrule Warriors: Age of Calamity: asset/*.rdb.bin*, asset/data/*.file) are a run of IDRK entries: 'IDRK0000', u64 entry length, u64 stored length, u64 length,
    u32 0, u32 file KTID, u32 type KTID, u32 flags, a few parameter words, and the stored data at the end of the entry. Entries follow each other directly, some after padding (to 64 KB).
    ROMANCE OF THE THREE KINGDOMS 8 REMAKE's RDB (0002/root.rdb and system.rdb, indexed by .rdx) keeps the entries in .fdata files named by KTID, each starting with 'PDRK0000' and u64 0x10
    (its length), and in data/*.file as before; its entries have u32 1 or 0 where Age of Calamity's have 0, and pad to 16 bytes.
    → (start of the stored data, its end, flags) for each entry"""
    o = 0
    while o + 0x30 <= len(d):
        if d[o:o + 8] != IDRK:
            o = d.find(IDRK, o)
            if o < 0: return
        esz, csz = struct.unpack_from('<QQ', d, o + 8)
        yield o + esz - csz, o + esz, struct.unpack_from('<I', d, o + 0x2c)[0]
        o += esz

def idrk_data(d, a, b, flags, head=None):
    """An entry's data. Flag 0x100000 alone = zlib in chunks (Age of Calamity): u32 stored length + a zlib stream each, a zero length ends; the chunks inflate to at most 16 KB.
    Flag 0x400000 = chunks of another form (ROMANCE OF THE THREE KINGDOMS 8 REMAKE): u16 stored length, 8 bytes that the reader does not need, the stream; a zero length ends, and each chunk
    inflates to at most 16 KB (0x4000, which LZ4 is given as the most). The streams are LZ4 blocks when 0x100000 is set too, zlib otherwise: of that game's 51,655 entries, 49,620 have flags
    0x500000, 2,026 have 0x400000 and 9 are stored (0); all of them inflate to the length in their header. Anything else is stored. head: only the first bytes"""
    import zlib
    new, lz4b = flags & 0x400000, flags & 0x500000 == 0x500000
    if not flags & 0x500000: return d[a:min(b, a + head) if head else b]
    out = []
    while a + 4 <= b:
        if new: cs = struct.unpack_from('<H', d, a)[0]; a += 10
        else: cs = struct.unpack_from('<I', d, a)[0]; a += 4
        if not cs: break
        if lz4b:
            import lz4.block
            r = lz4.block.decompress(d[a:a + cs], uncompressed_size=0x4000)
            if head: return r[:head]
        elif head: return zlib.decompressobj().decompress(d[a:a + min(cs, 1024)], head)
        else: r = zlib.decompress(d[a:a + cs])
        out.append(r); a += cs
    return b''.join(out)

def idrk_shaders(path, label, out):
    """Koei Tecmo's KTGL keeps its shaders in G2S containers ('_S2G3000', type KTID 0x7bcd279f in Age of Calamity: 23,108 entries in three RDB files, 2.3 GB inflated), each a material's variations
    as GLSLC compiler outputs (glslc_shaders). One '_DOK0000' container (type KTID 0x20a6a0bb, the engine's system resources; once in system.rdb.bin and once in the update's .bin1) holds 151 bare
    GLSLC outputs without a G2S wrapper, among them 21 shaders the first battle draws. No other entry type holds any. The RDB files are up to 3.8 GB, so they are mapped rather than read,
    and only entries whose data starts with one of those two magics are inflated"""
    import mmap
    with open(path, 'rb') as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as d:
        for a, b, flags in idrk_entries(d):
            if idrk_data(d, a, b, flags, 4) in (b'_S2G', b'_DOK'): out.extend(glslc_shaders(idrk_data(d, a, b, flags), f'{label}#IDRK@{a:#x}', need=False))

G2S, SPKG = b'_S2G3000', b'SPKG'
def kt_gz(d, chunk=0x10000):
    """Koei Tecmo's older chunked zlib (Fire Emblem: Three Houses: the compressed entries of DATA1.bin and the patch*/…/*.gz files; Ultra Kaiju Monster Rancher: its RomFS *.gz files, among them
    shader/*Shader.lnkbin.gz, shader/ScreenLayoutShader.g1s.gz and stage/stage_terrain_shader.lnkbin.gz): u32 chunk size (0x10000 in Three Houses, 0x20000 in Ultra Kaiju), u32 chunk count, u32 inflated length,
    u32 stored length of each chunk, then the chunks at 0x80 alignment, each a u32 length + one zlib stream, or the plain bytes when the stored length equals the chunk's inflated length (a short last
    chunk, or one that does not compress). → the inflated data, or None when d is not in that form"""
    import zlib
    if len(d) < 16: return None
    cs, n, tot = struct.unpack_from('<III', d)
    if cs != chunk or not n or n != (tot + cs - 1) // cs or 12 + 4 * n > len(d): return None
    sizes = struct.unpack_from(f'<{n}I', d, 12); o = (12 + 4 * n + 0x7f) & ~0x7f; out = []
    for i, s in enumerate(sizes):
        if o + s > len(d): return None
        if s == min(cs, tot - i * cs): out.append(bytes(d[o:o + s]))
        else:
            ln = struct.unpack_from('<I', d, o)[0]
            try: out.append(zlib.decompress(d[o + 4:o + 4 + ln]))
            except zlib.error: return None
        o = (o + s + 0x7f) & ~0x7f
    return b''.join(out)

def gunzip(d):
    """A whole-file gzip stream (RFC 1952, magic 1f 8b; BlazBlue Centralfiction keeps its 341 BNSH as RomFS gzip/shader/*.bnshgz, which the game inflates with nn::util::DecompressGzip
    at load, and every other file of its RomFS as a .pacgz): → the inflated data, members one after another, or None when d does not inflate whole"""
    import gzip
    try: return gzip.decompress(d) or None   # (b"" inflates to b"")
    except (OSError, EOFError, zlib.error): return None

def gust_gz(d):
    """Gust's chunked zlib (Atelier Ryza DX: 156 of its 4,112 *.elixir.gz files, among them PostEffect/pe_pack.elixir.gz with the post effects' 162 GLSLC outputs; the other 3,956 are plain
    'CRAE' archives): chunks of a u32 stored length and one zlib stream (16 KB inflated, the last shorter) until a zero length, which ends the file. → the inflated data, or None when d is
    not in that form"""
    import zlib
    o, out = 0, []
    while o + 4 <= len(d):
        n = struct.unpack_from('<I', d, o)[0]; o += 4
        if not n: return b''.join(out) if out and o == len(d) else None
        if o + n > len(d) or d[o] != 0x78: return None
        z = zlib.decompressobj()
        try: out.append(z.decompress(d[o:o + n]))
        except zlib.error: return None
        if not z.eof or z.unused_data: return None
        o += n
    return None

def kt_shaders(d, label, out):
    """Three Houses' KTGL keeps its shaders in SPKG packages (patch*/nx/shader/*.spkg, and 132 entries of DATA1.bin), each holding G2S containers ('_S2G3000', as in Age of Calamity) of GLSLC outputs,
    and in '_SPK4100' packages without G2S (DATA1.bin entry 549, the post effects: 27 outputs); map and model archives in DATA1.bin carry packages of their own. So every inflated file or entry is
    searched for GLSLC outputs, and its SARC archives (the Nintendo layouts, 2D UI) for BNSH, as everywhere else"""
    z = kt_gz(d)
    if z is not None: d = z
    if b'\x91\x68\x86\x19' in d: out.extend(glslc_shaders(d, label, need=False))
    if d[:4] == b'SARC' or b'BNSH\0\0\0\0' in d: scan_blob(d, label, out)

def linkdata_jobs(path, rel, parts=64):
    """Three Houses' LINKDATA: DATA0.bin, beside DATA1.bin (6.9 GB), indexes it with 32-byte entries {u64 offset, u64 inflated length, u64 stored length, u64 compressed}. The entries are split into
    ranges of about equal stored size, one scan job each. → [(path, rel, (first entry, end entry)), …], or None when there is no index beside the file"""
    idx = os.path.join(os.path.dirname(path), 'DATA0.bin')
    if os.path.basename(path) != 'DATA1.bin' or not os.path.exists(idx): return None
    size = os.path.getsize(path)
    if not size: return None   # an empty DATA1.bin: a DLC patch with no data of its own (its index entries are empty too), nothing to read
    n = os.path.getsize(idx) // 32; step = size / parts; jobs, lo = [], 0
    with open(idx, 'rb') as f: ents = [struct.unpack('<QQQQ', f.read(32)) for _ in range(n)]
    for i in range(1, n + 1):
        if i == n or ents[i][0] >= (len(jobs) + 1) * step: jobs.append((path, rel, (lo, i))); lo = i
    return jobs

def linkdata_shaders(path, rel, rng, out):
    import mmap
    if not os.path.getsize(path): return   # an empty DATA1.bin: nothing to read
    with open(os.path.join(os.path.dirname(path), 'DATA0.bin'), 'rb') as f: idx = f.read()
    with open(path, 'rb') as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as d:
        for i in range(*rng):
            off, n, stored, comp = struct.unpack_from('<QQQQ', idx, i * 32)
            if n: kt_shaders(d[off:off + (stored if comp else n)], f'/{rel}#{i}', out)

KPKA = b'KPKA'
SDF_STAGES = ['vs', 'hs', 'ds', 'gs', 'ps', 'cs']   # an SDF entry's stage offsets, in BNSH order
def kpka_entries(path):
    """Capcom's RE Engine PAK (Monster Hunter Rise: re_chunk_000.pak plus 16 .patch_NNN.pak, 19.6 GB): 'KPKA', u8 version 4, u8 0, u16 features (0: the table is not encrypted), u32 count, u32 fingerprint,
    then count 0x30-byte entries {u32 hash of the lower-case path, u32 hash of the upper-case path, u64 offset, u64 stored length, u64 length, u64 attributes, u64 checksum}.
    Attribute bits 0-3: 0 stored, 1 raw deflate, 2 zstd. → [(path hash, offset, stored length, length, attributes)]"""
    with open(path, 'rb') as f:
        h = f.read(16)
        if h[:4] != KPKA: return None
        ver, feat, n = h[4], struct.unpack_from('<H', h, 6)[0], struct.unpack_from('<I', h, 8)[0]
        if ver != 4 or feat: red(f'{path}: PAK version {ver}, features {feat:#x}: only version 4 with a plain entry table is known')
        t = f.read(0x30 * n)
    return [(lo | hi << 32, off, csz, usz, attr) for lo, hi, off, csz, usz, attr, _ in struct.iter_unpack('<IIqqqqQ', t)]

def kpka_data(d, e, head=None):
    """An entry's data (head: only its first bytes)"""
    import zlib
    _, off, csz, usz, attr = e; raw = d[off:off + csz]
    if attr & 0xf == 0: return raw[:head] if head else raw
    if attr & 0xf == 1: return zlib.decompressobj(-15).decompress(raw, head or 0)
    if attr & 0xf == 2:
        zstd = zstd_mod()
        if not head: return zstd.decompress(raw)
        return zstd.ZstdDecompressor().decompress(raw, max_length=head)
    red(f'PAK entry {e[0]:016x}: compression {attr & 0xf} is not known')

def kpka_jobs(files, parts=64):
    """The game reads its PAKs as one view: a path in a later patch PAK (re_chunk_000.pak.patch_NNN.pak, in name order after re_chunk_000.pak) replaces the same path hash in earlier ones.
    Only the newest copy of each path is scanned, so shaders of replaced files do not enter the tables. → ([(path, rel, entries), …] in about equal stored sizes, the PAK paths taken)"""
    paks = [(p, r) for p, r in files if p.endswith('.pak') and kpka_entries(p) is not None]
    if not paks: return [], set()
    view = {}
    for p, r in sorted(paks, key=lambda x: x[1]):
        for e in kpka_entries(p): view[e[0]] = (p, r, e)
    jobs, cur, size, step = [], collections.defaultdict(list), 0, sum(e[2] for _, _, e in view.values()) / parts
    for p, r, e in sorted(view.values(), key=lambda x: (x[1], x[2][1])):
        cur[(p, r)].append(e); size += e[2]
        if size >= step: jobs += [(p_, r_, tuple(es)) for (p_, r_), es in cur.items()]; cur, size = collections.defaultdict(list), 0
    jobs += [(p_, r_, tuple(es)) for (p_, r_), es in cur.items()]
    return jobs, {p for p, _ in paks}

def sdf_shaders(d, label):
    """RE Engine shader definition ('SDF\\0', 2,685 entries in Monster Hunter Rise's PAKs): u16 version 1, u16 entry count, u64, then 0x108-byte entries from +0x10. Entry +0x10: six u64 offsets
    (vertex, hull, domain, geometry, pixel, compute; 0 = no stage), each to {u32 control length, u32 code length} followed by the control section and the code area. Compute code has no header.
    The stages of one entry form a program, so its vertex / pixel stages are a pair"""
    ver, n = struct.unpack_from('<HH', d, 4); out = []
    if not ver and not n: return out   # an empty definition: 16 bytes, version 0, no entries
    if ver != 1: red(f'{label}: SDF version {ver}')
    for i in range(n):
        offs = struct.unpack_from('<6Q', d, 0x10 + 0x108 * i + 0x10)
        for st, o in zip(SDF_STAGES, offs):
            if not o: continue
            nctl, ncode = struct.unpack_from('<II', d, o); ctl, code = d[o + 8:o + 8 + nctl], d[o + 8 + nctl:o + 8 + nctl + ncode]
            why = check(label, st, ctl, code)
            if not why and st != 'cs' and sph_stage(code) != st: why = 'the SPH stage does not match the entry slot'
            if why: red(f'{label} SDF entry {i} {st}: {why}')
            out.append((f'{label}#SDF#var{i}', st, ctl, code))
    return out

def kpka_shaders(path, rel, ents, out):
    import mmap
    with open(path, 'rb') as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as d:
        for e in ents:
            if e[3] >= 0x10 and kpka_data(d, e, 4) == b'SDF\0': out.extend(sdf_shaders(kpka_data(d, e), f'/{rel}#{e[0]:016x}'))

LSPK = 'Larian LSPK'
def lspk_entries(path):
    """Larian's package (Divinity: Original Sin 2 - Definitive Edition: 47 .pak files, 10.6 GB), version 13: the header is at the end, 'LSPK' in the last 4 bytes and the header's length in the 4
    before (0x28): u32 version, u32 file list offset, u32 file list length, u16 part count, u8 flags, u8 priority, 16-byte MD5. The file list is u32 count, then an LZ4 block of count 280-byte entries
    {256-byte path, u32 offset, u32 stored length, u32 length (0: stored), u32 part, u32 flags, u32 CRC}; flags bits 0-3: 0 stored, 1 zlib, 2 LZ4 block. A part above 0 lives in <name>_<part>.pak,
    which has no header of its own (Voice_1.pak … Voice_3.pak). → [(path, offset, stored length, length, part, flags)], or None for a file with no LSPK footer"""
    import lz4.block
    with open(path, 'rb') as f:
        f.seek(0, 2); n = f.tell()
        if n < 0x30: return None
        f.seek(n - 8); hsz, magic = struct.unpack('<I4s', f.read(8))
        if magic != b'LSPK' or not 0x28 <= hsz <= n: return None
        f.seek(n - hsz); ver, flo, fls = struct.unpack('<III', f.read(12))
        if ver != 13: red(f'{path}: LSPK version {ver}: only version 13 is known')
        f.seek(flo); cnt, = struct.unpack('<I', f.read(4)); raw = lz4.block.decompress(f.read(fls - 4), uncompressed_size=cnt * 280)
    return [(nm.split(b'\0', 1)[0].decode('utf-8', 'replace'), off, csz, usz, part, fl) for nm, off, csz, usz, part, fl, _ in struct.iter_unpack('<256sIIIIII', raw)]

def lspk_jobs(files, parts=64):
    """Every member of every LSPK package (the header decides, not the name), in ranges of about equal stored length. → ([(pak path, rel, (LSPK, entries)), …], the package paths and their parts)"""
    paks = [(p, r, es) for p, r in files if p.endswith('.pak') and (es := lspk_entries(p)) is not None]
    jobs, step = [], sum(e[2] for _, _, es in paks for e in es) / parts or 1
    taken = set()
    for p, r, es in paks:
        taken.add(p); taken |= {f'{p[:-4]}_{e[4]}.pak' for e in es if e[4]}
        cur, size = [], 0
        for e in sorted(es, key=lambda e: (e[4], e[1])):
            cur.append(e); size += e[2]
            if size >= step: jobs.append((p, r, (LSPK, tuple(cur)))); cur, size = [], 0
        if cur: jobs.append((p, r, (LSPK, tuple(cur))))
    return jobs, taken

def lspk_shaders(path, rel, ents, out):
    """GLSLC outputs in a range of LSPK members (lspk_jobs). The shaders are the .bshd members (EngineShaders.pak and Materials.pak stored, Engine.pak and CommunityMods.pak LZ4): a u32, then a zlib
    stream of the engine's shader file, which holds whole GLSLC outputs (vertex and pixel, one stage each). A stored member is tested by its first 8 bytes before it is read whole, so the 6 GB of
    stored Wwise voices and Bink movies are not read"""
    import lz4.block, zlib
    files = {}
    try:
        for nm, off, csz, usz, part, fl in ents:
            if not csz: continue
            fp = path if not part else f'{path[:-4]}_{part}.pak'
            f = files.get(fp) or files.setdefault(fp, open(fp, 'rb'))
            f.seek(off)
            if fl & 0xf == 0:
                head = f.read(8)
                if head[4:5] != b'\x78' and b'\x91\x68\x86\x19' not in head: continue
                d = head + f.read(csz - 8)
            elif fl & 0xf == 1: d = zlib.decompress(f.read(csz))
            elif fl & 0xf == 2: d = lz4.block.decompress(f.read(csz), uncompressed_size=usz)
            else: red(f'/{rel}/{nm}: LSPK compression {fl & 0xf} is not known')
            if d[4:5] == b'\x78':
                try: d = zlib.decompress(d[4:])
                except zlib.error: pass
            if b'\x91\x68\x86\x19' in d: out.extend(glslc_shaders(d, f'/{rel}/{nm}', need=False))
    finally:
        for f in files.values(): f.close()

PKZL, PGDAT = b'pkzl', b'DAT\0'
PG_STAGES = {b'VSO\0': 'vs', b'HSO\0': 'hs', b'DSO\0': 'ds', b'GSO\0': 'gs', b'PSO\0': 'ps', b'CSO\0': 'cs'}
def pkz_entries(path):
    """A PlatinumGames PKZ archive (Bayonetta 3: 72 in the RomFS root, 14 GB): 'pkzl', u32 version 0x20000, u64 archive length, u32 file count, u32 entry table offset (0x20), u32 name table length,
    u32 alignment (0x1000); then one 0x20-byte entry per file {u32 name offset, u32 compression name offset (both into the name table right after the entries), u64 length, u64 offset,
    u64 stored length}. ASTRAL CHAIN's version 0x10000 uses the same layout (82 archives, 8,556 ZStandard entries); its last header word is zero instead of the v2 alignment.
    The compression is named per entry: 'OodleKraken' (main+0xcbdf80 maps it to 0xc9 and reads it through Oodle's streaming decoder), 'ZStandard' (0x65) or 'None'.
    → [(name, compression, offset, stored length, length)], or None when path is no PKZ"""
    with open(path, 'rb') as f:
        h = f.read(0x20)
        if h[:4] != PKZL: return None
        ver, _, n, eo, nl = struct.unpack_from('<IQIII', h, 4)
        if ver not in (0x10000, 0x20000): red(f'{path}: PKZ version {ver:#x}: only 0x10000 and 0x20000 are known')
        f.seek(eo); t = f.read(0x20 * n + nl)
    nm = lambda o: t[0x20 * n + o:t.index(b'\0', 0x20 * n + o)].decode()
    return [(nm(a), nm(c), off, csz, usz) for a, c, usz, off, csz in struct.iter_unpack('<IIQQQ', t[:0x20 * n])]

def pkz_jobs(files, parts=64):
    """Every entry of every PKZ in ranges of about equal stored length (all of Bayonetta 3's shaders are in root_000.pkz, but no file name is relied on). → ([(path, rel, entries), …], the PKZ paths)"""
    pk = [(p, r, pkz_entries(p)) for p, r in files if p.endswith('.pkz')]
    pk = [x for x in pk if x[2] is not None]
    jobs, step = [], sum(e[3] for _, _, es in pk for e in es) / parts
    for p, r, es in pk:
        cur, size = [], 0
        for e in es:
            cur.append(e); size += e[3]
            if size >= step: jobs.append((p, r, tuple(cur))); cur, size = [], 0
        if cur: jobs.append((p, r, tuple(cur)))
    return jobs, {p for p, _, _ in pk}

def pkz_shaders(path, rel, ents, out):
    """A range of PKZ entries (pkz_jobs), each decoded and scanned like a loose file: Oodle Kraken through the game's own decoder in the Mac host (oodle)"""
    with open(path, 'rb') as f:
        for name, comp, off, csz, usz in ents:
            f.seek(off); c = f.read(csz)
            if comp == 'None': d = c
            elif comp == 'OodleKraken': d = oodle(c, usz)
            elif comp == 'ZStandard': d = zstd_mod().decompress(c)
            else: red(f'/{rel}/{name}: compression {comp!r} is not known')
            if len(d) != usz: red(f'/{rel}/{name}: {len(d)} bytes decoded, the entry says {usz}')
            scan_blob(d, f'/{rel}/{name}', out)

# From seedds/nxnative, as frostbite.py is.
FB_CAS = 'Frostbite cas'
def frostbite_jobs(files, parts=64):
    """Frostbite (EA SPORTS FC 27): its shaders are the CompiledBytecode resources of the bundles (frostbite.resources), stored in the cas files. → ([(cas path, rel, (FB_CAS, ((offset,
    stored size, size, name), …))), …] in about equal stored sizes, the paths taken: every .toc and .cas file, which hold nothing a loose scan reads (31.8 GB in FC 27)"""
    import frostbite
    roots = {p[:-len('Data/layout.toc')] for p, _ in files if p.endswith(os.sep + os.path.join('Data', 'layout.toc'))}
    jobs, taken = [], set()
    for root in sorted(roots):
        if not frostbite.is_frostbite(root): continue
        res = frostbite.resources(root, frostbite.COMPILED_BYTECODE)
        rel_of = {p: r for p, r in files if p.startswith(root)}
        taken |= {p for p in rel_of if p.endswith(('.toc', '.cas'))}
        by_cas = collections.defaultdict(list)
        for (cas, off, stored), (size, name) in res.items(): by_cas[cas].append((off, stored, size, name))
        step = sum(stored for (_, _, stored) in res) / parts
        for cas in sorted(by_cas):
            cur, size_ = [], 0
            for e in sorted(by_cas[cas]):
                cur.append(e); size_ += e[1]
                if size_ >= step: jobs.append((cas, rel_of[cas], (FB_CAS, tuple(cur)))); cur, size_ = [], 0
            if cur: jobs.append((cas, rel_of[cas], (FB_CAS, tuple(cur))))
    return jobs, taken

def frostbite_shaders(path, rel, ents, out):
    """A range of one cas file's CompiledBytecode resources (frostbite_jobs), each decoded with the game's Oodle and read as one shader (frostbite.nvn_shader). Labels: /<cas>#<resource name>"""
    import frostbite, mmap
    with open(path, 'rb') as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as d:
        for off, stored, size, name in ents:
            label = f'/{rel}#{name}'
            sh = frostbite.nvn_shader(frostbite.read(d, off, stored, size, oodle))
            if sh is None: print(f'[RED] {label}: a CompiledBytecode resource without a VNVN record; left out', flush=True); continue
            code, ctl = sh; st = glslc_stage(ctl, code)
            why = check(label, st, ctl, code) if st else 'no stage in the code area header'
            if why: print(f'[RED] {label}: {why}; left out', flush=True); continue
            out.append((label, st, ctl, code))

# Adapted from seedds/nxnative's shader_split.py (3bf15409 and 48492c50) under the MIT licence, as d3cpk.py is.
D3CPK = b'D3CPK'   # job tag of a Diablo III package's sub-block range (d3cpk_jobs)
def d3cpk_jobs(files, parts=64):
    """Diablo III's console packages (d3cpk.py; .cpk like CRI's, another format) in sub-block ranges of about equal physical size: Diablo III: Eternal Collection 2.7.7 has 37, 16 GB.
    → ([(path, rel, (D3CPK, start_sub, end_sub)), …], the package paths)"""
    import d3cpk
    ds, taken = [], set()
    for p, r in files:
        if not p.lower().endswith('.cpk'): continue
        with open(p, 'rb') as f: h = f.read(d3cpk.HEAD_V7)
        if not d3cpk.is_d3cpk(h): continue
        taken.add(p)
        try: hdr = d3cpk.parse_header(h, os.path.getsize(p))
        except d3cpk.Error as e:
            print(f'[RED] /{r}: {e}; its shaders are left out', flush=True)
            continue
        if hdr.n_subblocks: ds.append((p, r, hdr.n_subblocks, hdr.subblock_size))
    byte_step = max(sum(n * sub for _, _, n, sub in ds) // parts, 1 << 24)
    jobs = []
    for p, r, n, sub in ds:
        step = max(1, byte_step // sub)
        jobs.extend((p, r, (D3CPK, a, min(a + step, n))) for a in range(0, n, step))
    return jobs, taken

def d3cpk_shaders(path, rel, k0, k1, out):
    """A sub-block range [k0, k1) of a Diablo III package (d3cpk_jobs): decodes each physical sub-block through its header and table-3 logical offsets (d3cpk.py, including cut
    sub-block streams and 0x8000 XOR-scrambled records), stitches decoded bytes across sub-block and job boundaries, and extracts every control section (0x760..0x880 bytes) directly
    followed by its code area (control +0x704 bytes). Each is a program of one stage (separable_pairs). A control section whose code area is missing or invalid is named in a red line."""
    import d3cpk
    try:
        size = os.path.getsize(path)
        with open(path, 'rb') as f:
            hdr = d3cpk.parse_header(f.read(d3cpk.HEAD_V7), size)
            offs = d3cpk.read_subblock_offsets(f, hdr)
            k1 = min(k1, hdr.n_subblocks)
            if k0 >= k1: return
            limit = offs[k1]
            buf = bytearray()
            buf_log = offs[k0]
            scan_pos = 0
            lost = []
            mlen = len(CTL_MAGIC)

            def drain(*, final=False):
                nonlocal buf_log, scan_pos
                while True:
                    max_start = min(len(buf), limit - buf_log)
                    if scan_pos >= max_start: break
                    c = buf.find(CTL_MAGIC, scan_pos, min(len(buf), max_start + mlen - 1))
                    if c < 0:
                        scan_pos = max_start if final else max(scan_pos, min(max_start, len(buf) - (mlen - 1)))
                        break
                    if c + 0x708 > len(buf):
                        if final: scan_pos = c + mlen; continue
                        scan_pos = c; break
                    n, k = struct.unpack_from('<I', buf, c + 0x20)[0], struct.unpack_from('<I', buf, c + 0x704)[0]
                    if not 0x760 <= n <= 0x880 or not 0 < k < (1 << 24):   # the magic in other data
                        scan_pos = c + mlen; continue
                    label = f'/{rel}#D3@{buf_log + c:#x}'
                    if c + n + 4 <= len(buf):
                        code4 = bytes(buf[c + n:c + n + 4])
                        maybe_cs = n >= 0x754 and all(struct.unpack_from('<3I', buf, c + 0x748))
                        if code4 not in (GFX_MAGIC, CS_MAGIC) and not maybe_cs:
                            lost.append(label); scan_pos = c + mlen; continue
                    if c + n + k > len(buf):
                        if not final and buf_log + c + n + k <= hdr.total_size:
                            scan_pos = c; break
                        lost.append(label); scan_pos = c + mlen; continue
                    ctl, code = bytes(buf[c:c + n]), bytes(buf[c + n:c + n + k])
                    st = glslc_stage(ctl, code)
                    if st and not check(label, st, ctl, code):
                        out.append((label, st, ctl, code)); scan_pos = c + n + k
                    else:
                        lost.append(label); scan_pos = c + mlen
                if scan_pos > 0:
                    del buf[:scan_pos]; buf_log += scan_pos; scan_pos = 0

            for _, _, chunk in d3cpk.iter_subblocks(f, hdr, offs, k0, k1):
                buf += chunk
                drain(final=False)
            if buf_log < limit and k1 < hdr.n_subblocks:
                for _, _, chunk in d3cpk.iter_subblocks(f, hdr, offs, k1, hdr.n_subblocks):
                    buf += chunk
                    drain(final=False)
                    if buf_log >= limit: break
            drain(final=True)
    except d3cpk.Error as e:
        print(f'[RED] /{rel} sub-blocks {k0}..{k1}: {e}; its shaders are left out', flush=True)
        return
    if lost: print(f'[RED] /{rel} sub-blocks {k0}..{k1}: {len(lost)} control section(s) not followed by their code area, left out (first: {lost[0]})', flush=True)

# CPK and binding-table readers adapted from seedds/nxnative's shader_split.py.
# The local NieR 1.0.3 DAT census matches its 1,371 objects / 1,225 distinct keys.
CPK = b'CPK '
def cpk_jobs(files, parts=64):
    """Every entry of every CRI CPK archive in ranges of about equal length (Bayonetta 2: six in the RomFS root, 9.5 GB, 6,091 files, 12 GB of them CRILAYLA-compressed; its shaders are BNSH
    files in shader.dat, shader2.dat and shadereff.dat, but no file name is relied on). → ([(path, rel, entries), …], the CPK paths)"""
    import cpk
    with_head = []
    for p, r in files:
        if p.lower().endswith('.cpk'):
            with open(p, 'rb') as f: h = f.read(4)
            if h != CPK: continue
            try: with_head.append((p, r, cpk.files(p)))
            except (ValueError, struct.error, KeyError, UnicodeDecodeError) as e:   # a layout cpk.py does not read: scanned as a loose file, as before CPKs were read (13 Sentinels and Catherine: Full Body were not checked)
                print(f'[RED] /{r}: the CPK cannot be read ({e}); scanned as one file', flush=True)
    jobs, step = [], sum(e[3] for _, _, es in with_head for e in es) / parts
    for p, r, es in with_head:
        cur, size = [], 0
        for e in es:
            cur.append(e); size += e[3]
            if size >= step: jobs.append((p, r, tuple(cur))); cur, size = [], 0
        if cur: jobs.append((p, r, tuple(cur)))
    return jobs, {p for p, _, _ in with_head}

def cpk_shaders(path, rel, ents, out):
    """A range of CPK entries (cpk_jobs), each decoded (CRILAYLA or stored) and scanned like a loose file"""
    import cpk
    for e in ents:
        try: d = cpk.read(path, e)
        except (ValueError, IndexError) as x:   # a compression cpk.py does not decode: the entry is left out, and the split goes on
            print(f'[RED] /{rel}/{e[0]}: {x}; not scanned', flush=True); continue
        scan_blob(d, f'/{rel}/{e[0]}', out)

def pgdat_members(d, label):
    """A PlatinumGames DAT archive: 'DAT\\0', u32 file count, then the offsets of five tables: file offsets (u32 each), extensions (4 bytes each), names (u32 name length, then one name of that
    length each), file lengths (u32 each), a name hash map. Members may be DAT archives again. → [(name, data)], or None when the tables do not fit the data (another game's file that only starts
    with the same four bytes is then scanned as before)"""
    n, ot, et, nt, st = struct.unpack_from('<5I', d, 4)
    if not n: return []
    if max(ot + 4 * n, st + 4 * n, nt + 4) > len(d): return None
    offs, sizes, w = struct.unpack_from(f'<{n}I', d, ot), struct.unpack_from(f'<{n}I', d, st), struct.unpack_from('<I', d, nt)[0]
    if nt + 4 + w * n > len(d) or any(o + s > len(d) for o, s in zip(offs, sizes)): return None
    names = [d[nt + 4 + w * i:nt + 4 + w * (i + 1)].split(b'\0')[0].decode(errors='replace') for i in range(n)]
    return [(nm, d[o:o + s]) for nm, o, s in zip(names, offs, sizes)]

def pg_shader(d, label):
    """A PlatinumGames shader object (Bayonetta 3: 8,024 in root_000.pkz's shader*.dat and autoshadereff.dat): 'VSO\\0' / 'PSO\\0' / 'CSO\\0' / 'HSO\\0' / 'DSO\\0' (the stage), 4 version bytes
    (bytes 6 and 7: the GPU code version, 1.9 to 1.16, which the engine checks against the driver's, main+0xd0da20), u32 control length, u32 control offset (0x18), u32 code length, u32 code offset; nothing else. One stage each: the engine binds its programs per stage,
    so they are paired as single-stage programs (separable_pairs)"""
    st = PG_STAGES[d[:4]]
    nctl, octl, ncode, ocode = struct.unpack_from('<4I', d, 8)
    if octl + nctl > len(d) or ocode + ncode > len(d): red(f'{label}: shader object sections out of bounds')
    ctl, code = d[octl:octl + nctl], d[ocode:ocode + ncode]
    why = check(label, st, ctl, code)
    if not why and st != 'cs' and sph_stage(code) != st: why = f'the SPH stage {sph_stage(code)} does not match the object\'s magic'
    if why: red(f'{label} ({st}): {why}')
    return [(f'{label}#PGSO', st, ctl, code)]

def pg_sized_shader(d, label):
    """PlatinumGames' binding-table form: u32 prefix length (including itself), bindings, u32 code length, code, u32 control length, control. NieR:Automata's 1,371 objects in five DATs
    all have a 0x88-byte prefix and 0x880 control bytes; keys match the objects passed to NVN at boot. Recognize the section boundaries and NVN magics, without relying on a title or filename."""
    if len(d) < 12: return []
    prefix = struct.unpack_from('<I', d)[0]
    if prefix < 4 or prefix & 3 or prefix + 8 > len(d): return []
    ncode = struct.unpack_from('<I', d, prefix)[0]
    codeoff, ctlsize = prefix + 4, prefix + 4 + ncode
    if ncode < 0x80 or ctlsize + 4 > len(d) or d[codeoff:codeoff + 4] not in (GFX_MAGIC, CS_MAGIC): return []
    nctl = struct.unpack_from('<I', d, ctlsize)[0]
    ctloff = ctlsize + 4
    if nctl < 0x760 or ctloff + nctl != len(d) or d[ctloff:ctloff + 4] != CTL_MAGIC: return []
    ctl, code = d[ctloff:], d[codeoff:ctlsize]
    st = 'cs' if code[:4] == CS_MAGIC else sph_stage(code)
    if st is None: red(f'{label}: binding-table shader has an unknown SPH stage')
    why = check(label, st, ctl, code)
    if why: red(f'{label} ({st}): {why}')
    return [(f'{label}#PGSO', st, ctl, code)]

def sized_sections(d, label):
    """One stage in a file of its own: u32 control length, control section, u32 code length, code area, nothing else (GRANDIA HD Collection: the first game's 10 *.ncso, the second's 74 shaders/*.bin). Both
    lengths must fill the file exactly and agree with the control section's own (+0x20, +0x704), so no title or file name is needed; [] for any other file"""
    if len(d) < 0x770 or d[4:8] != CTL_MAGIC: return []
    nctl = struct.unpack_from('<I', d)[0]
    if nctl < 0x760 or nctl & 3 or nctl + 8 > len(d): return []
    ncode = struct.unpack_from('<I', d, 4 + nctl)[0]
    ctl, code = d[4:4 + nctl], d[8 + nctl:]
    if ncode != len(code) or struct.unpack_from('<I', ctl, 0x20)[0] != nctl: return []
    st = glslc_stage(ctl, code)
    return [(f'{label}#SIZED', st, ctl, code)] if st and not check(label, st, ctl, code) else []

MTARC, MTSPK = b'ARC\0', b'SPK\0'
def mtarc_members(d, label):
    """Capcom's MT Framework archive (The Great Ace Attorney Chronicles: 447 '.arc' files under nativeNXx64): 'ARC\\0', u16 version 7, u16 entry count, then one 0x90-byte entry per file
    {char path[128] ('\\\\'-separated, no extension), u32 type hash, u32 stored length, u32 length in the low 29 bits (flags above), u32 offset}; the data is a zlib stream, or stored when the
    stored length equals the length. Mega Man 11's version 7 archives have 0x50-byte entries instead (char path[64], then the same four fields): the entry size is the one whose first
    entry's data starts after the whole entry table. → (path, data) of each entry"""
    import zlib
    ver, n = struct.unpack_from('<HH', d, 4)
    if ver != 7: red(f'{label}: ARC version {ver}: only version 7 is known')
    def first_off(es): return struct.unpack_from('<I', d, 8 + es - 4)[0] if n and 8 + es <= len(d) else None
    es = next((es for es in (0x90, 0x50) if first_off(es) is not None and 8 + n * es <= first_off(es) < len(d)), 0x90)
    for i in range(n):
        o = 8 + es * i
        path = d[o:o + es - 0x10].split(b'\0')[0].decode('latin-1')
        csz, usz, off = struct.unpack_from('<3I', d, o + es - 0xc); usz &= 0x1fffffff
        data = d[off:off + csz] if csz == usz else zlib.decompress(d[off:off + csz])
        if len(data) != usz: red(f'{label}#{path}: {len(data):#x} bytes, the entry says {usz:#x}')
        yield path.replace('\\', '/'), data

def mtspk_shaders(d, label):
    """MT Framework's shader package ('SPK\\0'; The Great Ace Attorney Chronicles keeps its only one, sc\\NX_64\\root, in sa/NX_64/root.arc): after the package's tables every shader is a
    code area followed directly by its control section, back to back to the end of the file (230 vertex shaders, then 230 pixel shaders). Each control section names its code length (+0x704),
    so the code area is the bytes right before it, and every block must start where the previous one ended. The tables that say which vertex and pixel shaders the engine combines are not
    read, so the shaders are paired as single-stage programs (separable_pairs)"""
    out, end, c = [], None, d.find(CTL_MAGIC)
    while c >= 0:
        nctl, ncode = struct.unpack_from('<I', d, c + 0x20)[0], struct.unpack_from('<I', d, c + 0x704)[0]
        a = c - ncode
        if a < 0 or d[a:a + 4] != GFX_MAGIC or end is not None and a != end: red(f'{label} SPK control section @{c:#x}: its code area does not end right before it')
        ctl, code = d[c:c + nctl], d[a:c]
        st = sph_stage(code)
        why = check(label, st, ctl, code) if st else 'no stage in the SPH'
        if why: red(f'{label} SPK @{a:#x}: {why}')
        out.append((f'{label}#MTSPK@{a:#x}', st, ctl, code))
        end = c + nctl; c = d.find(CTL_MAGIC, end)
    if end != len(d): red(f'{label} SPK: the last shader ends at {end}, not at the end of the package ({len(d):#x})')
    return out

def mtarc_shaders(d, label, out):
    for path, m in mtarc_members(d, label):
        if m[:4] == MTSPK: out.extend(mtspk_shaders(m, f'{label}#{path}'))

SCNE, ZSTD_MAGIC = b'SCNE', bytes.fromhex('28b52ffd')
def bea_members(d, label):
    """NintendoWare Bezel Engine archive ('.bea', magic 'SCNE', a NintendoWare binary file of version 0x10100; Big Brain Academy: Brain vs. Brain keeps nearly all of RomFS in 603 of them):
    +0x20 u64 entry count, +0x28 u64 offset of the entry pointer array (u64 each), each pointing at a 0x30-byte 'ASST' entry {+0x10 u16 kind, u16 alignment shift, u32 stored length,
    u32 length, +0x20 u64 data offset, +0x28 u64 name offset (u16 length + the path)}. Every entry of the game's 7,665 is one zstd frame (kind 2, and 258 for the one sound project),
    even the two whose stored length equals their length, so the frame magic decides. → (path, data) of each entry"""
    n, arr = struct.unpack_from('<QQ', d, 0x20)
    zstd = None
    for i in range(n):
        o = struct.unpack_from('<Q', d, arr + 8 * i)[0]
        if d[o:o + 4] != b'ASST': red(f'{label}: entry {i} @{o:#x} is not an ASST entry')
        csz, usz, off, nm = struct.unpack_from('<II4xQQ', d, o + 0x14)
        path = d[nm + 2:nm + 2 + struct.unpack_from('<H', d, nm)[0]].decode('utf-8', 'replace')
        data = d[off:off + csz]
        if data[:4] == ZSTD_MAGIC:
            zstd = zstd or zstd_mod(); data = zstd.decompress(data)
        if len(data) != usz: red(f'{label}/{path}: {len(data):#x} bytes, the entry says {usz:#x}')
        yield path, data

GFPAK = b'GFLXPACK'
def gfpak_members(d, label):
    """Game Freak's GFPAK archive (Pokémon Legends: Arceus: 678 '.gfpak' files under bin/archive, 1.6 GB): 'GFLXPACK', u32 version 0x1000, u32 0, u32 file count, u32 folder count,
    u64 offset of the file table, u64 offset of the file hashes (FNV-1a 64 of each path; no names are stored), u64 offset of the folder table pointers. The file table holds 0x18 bytes
    per file {u16 level, u16 compression, u32 length, u32 stored length, u32 0, u64 data offset}: compression 0 stored, 1 zlib, 2 LZ4 (one block), 3 Oodle Kraken (pkNX; upstream's
    reader is the reference). Arceus's entries are all Oodle Kraken, decoded by the game's own decoder: DM_GFPAK_DECODED = a folder of those already decoded (the porter decodes them
    on the Android device, gfpak_decoded), else through the Mac host (oodle, DM_OODLE_HOST), else left out with a red line, and the app captures the shaders only they hold
    (73 rows upstream: battle, field and Pokédex UI) for the next port (gfx_vk_shader.c vk_shader_missing). → (#index, data) of each entry"""
    if d[8:12] != b'\0\x10\0\0': red(f'{label}: GFPAK version {d[8:12].hex()}, not 0x1000')
    n, _, files = struct.unpack_from('<IIQ', d, 0x10)
    ents = [struct.unpack_from('<2xHII4xQ', d, files + 0x18 * i) for i in range(n)]
    dec = gfpak_decoded(label, len(d)) if any(ct == 3 for ct, _, _, _ in ents) else None
    skipped = 0
    for i, (ct, usz, csz, off) in enumerate(ents):
        raw = d[off:off + csz]
        if ct == 0: data = raw
        elif ct == 1: data = __import__('zlib').decompress(raw)
        elif ct == 2:
            import lz4.block
            data = lz4.block.decompress(raw, uncompressed_size=usz)
        elif ct == 3 and dec is not None:
            if i not in dec: continue   # decoded on the device: no shader in it
            data = dec[i]
        elif ct == 3 and os.environ.get('DM_OODLE_HOST'): data = oodle(raw, usz)
        elif ct == 3: skipped += 1; continue
        else: red(f'{label}: entry {i} has compression {ct}, which this reader does not decode')
        if len(data) != usz: red(f'{label}#{i}: {len(data):#x} bytes, the entry says {usz:#x}')
        yield f'#{i}', data
    if skipped: print(f'[RED] {label}: {skipped} of {n} entries are Oodle Kraken and nothing decodes them (DM_GFPAK_DECODED, DM_OODLE_HOST): their shaders are left out (the app captures the ones it meets)', flush=True)

def gfpak_decoded(label, size):
    """The Oodle entries of a GFPAK that hold a BNSH file, decoded already: DM_GFPAK_DECODED/<label with / as __>.dec = 'DGFD', u64 the archive's size, u32 count, then per entry
    u32 index, u32 length and the bytes (porter/pipeline.py device_oodle: the game's own decoder on the Android device). → {index: bytes}, or None without a folder or without a file
    of this archive at this size"""
    root = os.environ.get('DM_GFPAK_DECODED')
    if not root: return None
    p = os.path.join(root, label.lstrip('/').replace('/', '__') + '.dec')
    if not os.path.exists(p): return None
    b = open(p, 'rb').read()
    if b[:4] != b'DGFD' or struct.unpack_from('<Q', b, 4)[0] != size: return None
    out, o = {}, 16
    for _ in range(struct.unpack_from('<I', b, 12)[0]):
        i, n = struct.unpack_from('<II', b, o); out[i] = b[o + 8:o + 8 + n]; o += 8 + n
    return out

NLG_DICT = bytes.fromhex('5824f3a9')
def nlg_dict(d):
    """Next Level Games' archive index (Luigi's Mansion 3: '<name>.dict' beside '<name>.data', every RomFS file but the Wwise banks): u32 magic 0xa9f32458, u8 4, u8 1, u8 compressed,
    u8 0, u32 the largest stored chunk, u8 chunk count, u8 record count, u8 name count, u8 0; then one 0x18-byte record per variant {u32 hash, u16 top-level entry count of its
    table, u16, u8 chunk of each of its 16 sections (0 = none)}, one 0x10-byte chunk per piece of data {u32 offset, u32 length, u32 stored length (one zlib stream), u16 alignment
    (log2 in the low 5 bits), u8 file, u8 GPU memory}, and the file names ('.data', '.debug', '.nxpc'). Record v's own entry table is chunk v: 12 bytes per entry {u32 kind (bit 31: a
    list of w1 entries from entry w2; bits 27..30 section; bits 22..26 log2 alignment), u32 length, u32 offset in the section}. The game reads the archive in main+0x1ba00 (Luigi's
    Mansion 3 1.4.0). → (compressed, records [(top, chunks)], chunks [(offset, length, stored, file)], file names)"""
    comp, nchunk, nrec, nname = d[6], d[0xc], d[0xd], d[0xe]
    recs = [(struct.unpack_from('<H', d, 0x14 + 0x18 * i)[0], list(d[0x18 + 0x18 * i:0x28 + 0x18 * i])) for i in range(nrec)]
    co = 0x10 + 0x18 * nrec
    chunks = [struct.unpack_from('<3I2xB', d, co + 0x10 * i) for i in range(nchunk)]
    names = d[co + 0x10 * nchunk:].split(b'\0')[:nname]
    return comp, recs, chunks, [n.decode('latin-1') for n in names]

def nlg_walk(tab, start, count, out):
    """The plain entries of a variant's table in the game's order (lists inline, depth first; main+0x1cbd0)"""
    for i in range(start, start + count):
        w0, w1, w2 = struct.unpack_from('<3I', tab, 12 * i)
        if w0 >> 31: nlg_walk(tab, w2, w1, out)
        else: out.append(i)

def nlg_patch_section(tab, order, s, old, body, cut, end, size):
    """An update's section s, rebuilt as the game does after loading the old one (main+0x1c8d0 and main+0x1cbd0, Luigi's Mansion 3 1.4.0): the entries of section s in table order are packed
    from the start of the section at their alignment, each taking its data from the old section (offsets below its length) or from the update's body (the rest, counted from the old length),
    and the entry's offset becomes the new one. The game does it in place and keeps a copy of old[cut:end] for the data the packing overwrites before it is read; this does the same"""
    buf = bytearray(max(len(old), size)); buf[:len(old)] = old
    keep, cur = bytes(old[cut:end]) if end else b'', 0
    for i in order:
        w0, n, src = struct.unpack_from('<3I', tab, 12 * i)
        if (w0 >> 27) & 0xf != s: continue
        al = 1 << ((w0 >> 22) & 0x1f) if w0 & 0x7c00000 else 1
        cur = (cur + al - 1) & -al
        if src >= len(old): buf[cur:cur + n] = body[src - len(old):src - len(old) + n]
        elif end and cut <= src < end: buf[cur:cur + n] = keep[src - cut:src - cut + n]
        elif src != cur: buf[cur:cur + n] = bytes(buf[src:src + n])
        struct.pack_into('<I', tab, 12 * i + 8, cur); cur += n
    return bytes(buf[:size])

def nlg_shaders(path, label, out):
    """Shaders of a Next Level Games archive (nlg_dict). Luigi's Mansion 3 keeps all 5,149 of the base game (5,317 in update 1.4.0) in init: section 8 of each variant starts with the control
    sections back to back (0x850 bytes each), section 7 with their code areas in the same order (a compute code area without a header), and the engine makes one program per stage. An update
    ships '<name>.patch' beside the unchanged archive: u64 the variants it patches (bit = record), u32 offset, stored and inflated length of its body (one zlib stream: 16 u32 section
    offsets, 16 u16 alignments, then each section's new data), then per patched variant (in record order) 0xd0 bytes {u32 offset, stored length and entry count of its new table (one zlib
    stream), u16 top-level entry count, u16, u32 new length of each of 16 sections, 16 u32 end and 16 u32 start of the old data the packing overwrites before reading it} (main+0x1bb60).
    Every variant whose files are in RomFS is read (the 13 even records; the odd ones point into '.nxpc', which is not shipped), and the shaders found pair by order (checked one by one)"""
    import zlib
    d = open(path, 'rb').read(); stem = path[:-len('.dict')]
    comp, recs, chunks, names = nlg_dict(d)
    files = {i: open(stem + nm, 'rb').read() for i, nm in enumerate(names) if os.path.exists(stem + nm)}
    patch = open(stem + '.patch', 'rb').read() if os.path.exists(stem + '.patch') else None
    cache = {}
    def chunk(ci):
        if ci not in cache:
            off, n, stored, f = chunks[ci]
            raw = files[f][off:off + (stored if comp else n)]   # an archive stored as is keeps 0 there (Movies, flow)
            cache[ci] = zlib.decompressobj().decompress(raw) if comp else raw[:n]
            if len(cache[ci]) != n: red(f'{label}: chunk {ci} inflates to {len(cache[ci]):#x} bytes, the index says {n:#x}')
        return cache[ci]
    mask, body = 0, b''
    if patch:
        mask, (boff, bstored, bn) = struct.unpack_from('<Q', patch)[0], struct.unpack_from('<3I', patch, 8)
        body = zlib.decompress(patch[boff:boff + bstored])
        if len(body) != bn: red(f'{label}: the patch body inflates to {len(body):#x} bytes, its header says {bn:#x}')
        bsec = struct.unpack_from('<16I', body)
    for v, (top, secs) in enumerate(recs):
        if any(chunks[ci][3] not in files for ci in [v] + [c for c in secs if c]): continue   # a variant of a file the game does not ship
        if mask >> v & 1:
            r = struct.unpack_from('<4I48I', patch, 0x18 + 0xd0 * bin(mask & ((1 << v) - 1)).count('1'))
            tab = bytearray(zlib.decompress(patch[r[0]:r[0] + r[1]]))
            if len(tab) != 12 * r[2]: red(f'{label}: variant {v} patch table has {len(tab)} bytes for {r[2]} entries')
            order = []; nlg_walk(tab, 0, r[3] & 0xffff, order)
            sec = {}
            def section(s):
                if s not in sec:
                    old = chunk(secs[s]) if secs[s] else b''
                    sec[s] = nlg_patch_section(tab, order, s, old, body[bsec[s]:bsec[s + 1] if s < 15 else len(body)], r[36 + s], r[20 + s], r[4 + s])
                return sec[s]
            live = [s for s in range(16) if r[4 + s]]
        else:
            section = lambda s: chunk(secs[s]); live = [s for s in range(16) if secs[s]]
        for c in [s for s in live if section(s)[:4] == CTL_MAGIC]:
            ctls = section(c); n = struct.unpack_from('<I', ctls, 0x20)[0]
            for k in live:   # the section whose data pairs with every control section in turn: code areas back to back from its start
                if k == c: continue
                code, found, p, i = section(k), [], 0, 0
                while ctls[i * n:i * n + 4] == CTL_MAGIC:
                    ctl = ctls[i * n:(i + 1) * n]; ln = struct.unpack_from('<I', ctl, 0x704)[0]; cd = code[p:p + ln]
                    st = glslc_stage(ctl, cd)
                    if not st or check(label, st, ctl, cd): found = None; break
                    found.append((f'{label}#NLG{v}:{c}@{i * n:#x}', st, ctl, cd)); p += ln; i += 1
                if found: out.extend(found); break
            else: red(f'{label}: variant {v} section {c} holds control sections, but no section of the variant holds their code areas in order')

BHD5, DCX, BND3 = b'BHD5', b'DCX\0', b'BND3'
def bhd5_entries(path):
    """FromSoftware's dvdbnd archive (Dark Souls Remastered: dvdbnd0.bdt and dvdbnd1.bdt, 3.6 GB, starting 'BDF3'), indexed by the .bhd5 file beside it: 'BHD5', 0xff (little-endian), u32 1, u32 file size,
    u32 bucket count, u32 0, u64 bucket table offset; each 16-byte bucket {u32 count, u32, u64 offset} points at count 16-byte entries {u32 path hash, u32 size, u64 offset in the .bdt}.
    The index holds only path hashes, no names. → [(hash, offset, size)], or None when there is no index beside the file"""
    idx = path[:-4] + '.bhd5'
    if not path.endswith('.bdt') or not os.path.exists(idx): return None
    with open(idx, 'rb') as f: d = f.read()
    if d[:5] != BHD5 + b'\xff': red(f'{idx}: not a little-endian BHD5 index')
    nb, tab = struct.unpack_from('<I4xQ', d, 0x10)
    out = []
    for i in range(nb):
        n, _, at = struct.unpack_from('<IIQ', d, tab + 16 * i)
        out += [(h, off, size) for h, size, off in struct.iter_unpack('<IIQ', d[at:at + 16 * n])]
    return out

def bdt_jobs(files, parts=64):
    """The entries of every dvdbnd archive, in ranges of about equal stored size, one scan job each. → ([(path, rel, entries), …], the .bdt paths taken)"""
    jobs, taken = [], set()
    for p, r in files:
        ents = bhd5_entries(p)
        if ents is None: continue
        taken.add(p); ents.sort(key=lambda e: e[1]); step, cur, size = sum(e[2] for e in ents) / parts, [], 0
        for e in ents:
            cur.append(e); size += e[2]
            if size >= step: jobs.append((p, r, tuple(cur))); cur, size = [], 0
        if cur: jobs.append((p, r, tuple(cur)))
    return jobs, taken

def undcx(d, label):
    """FromSoftware's DCX container (big-endian): 'DCX\\0', +0x18 'DCS\\0' u32 length, u32 stored length, +0x24 'DCP\\0' + the method, +0x44 'DCA\\0' u32 8, then the stream. Dark Souls Remastered
    uses only DFLT (a zlib stream) on all 5,184 of its DCX entries"""
    import zlib
    n, csz = struct.unpack_from('>II', d, 0x1c)
    if d[0x28:0x2c] != b'DFLT' or d[0x44:0x48] != b'DCA\0': red(f'{label}: DCX method {d[0x28:0x2c]}: only DFLT is known')
    out = zlib.decompress(d[0x4c:0x4c + csz])
    if len(out) != n: red(f'{label}: DCX holds {len(out):#x} bytes, its header says {n:#x}')
    return out

def bnd3_members(d, label):
    """FromSoftware's BND3 archive: 'BND3', 8 bytes of version, u8 format, u8 big-endian, u8 bit-big-endian, u8 0, i32 count, i32 header end, 8 bytes 0, then count 28-byte entries {u8 flags, 3 bytes 0,
    i32 length, u64 offset, i32 ID, u32 name offset, i32 unpacked length} (the formats Dark Souls Remastered uses, 0x5c and 0x7c: 64-bit offsets, IDs, names and the unpacked length). Names are
    Shift JIS paths ('N:\\FRPG\\Source\\Shader\\…') or base names. → (name, data) of each entry"""
    if d[12] not in (0x5c, 0x7c) or d[13]: red(f'{label}: BND3 format {d[12]:#x}, big-endian {d[13]}: only formats 0x5c and 0x7c, little-endian, are known')
    for i in range(struct.unpack_from('<i', d, 0x10)[0]):
        _, n, off, _, nm, usz = struct.unpack_from('<B3xiQiIi', d, 0x20 + 28 * i)
        if n != usz: red(f'{label}: BND3 entry {i} is compressed ({n:#x} of {usz:#x} bytes)')
        name = d[nm:d.index(b'\0', nm)].decode('shift-jis', 'replace').replace('\\', '/')
        yield name.split('/Source/', 1)[-1], d[off:off + n]

def bdt_shaders(path, rel, ents, out):
    """Dark Souls Remastered's shaders: GLSLC outputs, one per BND3 entry ('.vpo' vertex, '.fpo' pixel; 3,225 in six DCX-compressed BND3 archives in dvdbnd0.bdt, 3,088 of them the
    FLVER material shaders). The engine combines vertex and pixel shaders per draw, so they are paired as single-stage programs (separable_pairs)"""
    import mmap
    with open(path, 'rb') as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as m:
        for h, off, n in ents:
            label = f'/{rel}#{h:08x}'; d = m[off:off + n]
            if d[:4] == DCX: d = undcx(d, label)
            if d[:4] != BND3 or b'\x91\x68\x86\x19' not in d: continue   # the game's other BND3 archives use other formats (0x78) and hold no shaders
            for nm, b in bnd3_members(d, label):
                if b[:4] == b'\x91\x68\x86\x19': out.extend(glslc_shaders(b, f'{label}/{nm}'))

class _Rd:   # a little-endian reader over bytes, with .NET's BinaryReader strings (7-bit encoded length + UTF-8)
    def __init__(s, d, p): s.d, s.p = d, p
    def u8(s): s.p += 1; return s.d[s.p - 1]
    def un(s, f): v = struct.unpack_from(f, s.d, s.p); s.p += struct.calcsize(f); return v[0] if len(v) == 1 else v
    def raw(s, n): s.p += n; return s.d[s.p - n:s.p]
    def str(s):
        n = sh = 0
        while True:
            b = s.u8(); n |= (b & 0x7f) << sh; sh += 7
            if b < 0x80: return s.raw(n)

MGFX = b'MGFX'
def mgfx_effect(d, p, label):
    """A MonoGame effect at d[p:] (Celeste: MonoGame for the Switch, its C# compiled to C++ by Sickhead's BRUTE; 13 in Content/Effects/*.xnb, whose XNB 'S' files are read by EffectReader,
    and SpriteBatch's in main): 'MGFX', u8 version 8, u8 profile, u32 effect key; the constant buffers {name, i16 size, u8 count, {u8 parameter, u16 offset} each}; the shaders {u8 vertex (1) or
    pixel (0), u32 length, the bytecode, u8 sampler count, {u8 type, u8 texture slot, u8 sampler slot, u8 has state (then 20 bytes of state), name, u8 parameter} each, u8 count + constant buffer
    indices, u8 count + attributes {name, u8 usage, u8 index, i16 location}}; the bytecode is u32 control length, the control section, u32 code length, the code area. Then the parameters and the
    techniques and passes, read to the end so that a misread shows: a pass names its vertex and pixel shader by index, 255 for none. → [(label, stage, ctl, code)], or None when the header is not
    version 8's or its first shader is not an NVN one (four bytes 'MGFX' anywhere in a main)"""
    if d[p + 4:p + 5] != b'\x08': return None
    r = _Rd(d, p + 10)
    try:
        for _ in range(r.u8()): r.str(); r.raw(2); r.raw(3 * r.u8())
        if d[r.p + 10:r.p + 14] != CTL_MAGIC: return None   # shader count, then the first shader's stage, length and control length
    except IndexError: return None
    def no_annotations():
        if r.u8(): red(f'{label} MGFX @{p:#x}: annotations (MonoGame writes none)')
    out = []
    for i in range(r.u8()):
        vs, n = r.u8(), r.un('<I'); bc = r.raw(n)
        nctl = struct.unpack_from('<I', bc, 0)[0]; ncode = struct.unpack_from('<I', bc, 4 + nctl)[0] if 8 + nctl <= n else -1
        if vs > 1 or 8 + nctl + ncode != n: red(f'{label} MGFX @{p:#x} shader {i}: {n:#x} bytes, not a control section and a code area')
        ctl, code = bc[4:4 + nctl], bc[8 + nctl:]
        st = sph_stage(code) if code[:4] == GFX_MAGIC else None
        why = check(label, st, ctl, code) if st == ('ps', 'vs')[vs] else f'the SPH stage is {st}, the effect says {("pixel", "vertex")[vs]}'
        if why: red(f'{label} MGFX @{p:#x} shader {i}: {why}')
        out.append((f'{label}#MGFX@{p:#x}#{i}', st, ctl, code))
        for _ in range(r.u8()):
            r.raw(3)
            if r.u8(): r.raw(20)   # address u / v / w, border colour, filter, max anisotropy, max mip level, mip LOD bias
            r.str(); r.u8()
        r.raw(r.u8())
        for _ in range(r.u8()): r.str(); r.raw(4)
    def params():   # {u8 class, u8 type, name, semantic, annotations, u8 rows, u8 columns, elements, struct members, the value when it has neither} each → how many
        n = r.u8()
        for _ in range(n):
            typ = r.raw(2)[1]; r.str(); r.str(); no_annotations()
            rows, cols = r.u8(), r.u8()
            if params() + params(): continue
            if typ in (1, 2, 3): r.raw(4 * rows * cols)   # bool, int32, single
            elif typ == 4: r.str()
        return n
    params()
    for _ in range(r.u8()):   # techniques
        r.str(); no_annotations()
        for _ in range(r.u8()):   # passes: name, annotations, vertex / pixel shader index, then the blend, depth-stencil and rasterizer states when present
            r.str(); no_annotations(); v, f = r.u8(), r.u8()
            if v != 255 and v >= len(out) or f != 255 and f >= len(out): red(f'{label} MGFX @{p:#x}: a pass names shader {v} / {f} of {len(out)}')
            for n in (18, 25, 12):
                if r.u8(): r.raw(n)
    if r.p > len(d) or label.endswith('.xnb') and r.p != len(d): red(f'{label} MGFX @{p:#x}: the effect ends at {r.p:#x}, the file at {len(d):#x}')
    return out

def mgfx_shaders(d, label):
    out = []
    for m in re.finditer(MGFX, d): out += mgfx_effect(d, m.start(), label) or []
    if label.endswith('.xnb') and b'EffectReader' in d[:0x200] and not out: red(f'{label}: an XNB effect without an MGFX version 8 effect of NVN shaders')
    return out

def rel_targets(img):
    """A module image's relative relocations: {slot: target}, both module offsets. RELA's R_AARCH64_RELATIVE entries (type 0x403) carry the target as their addend; DT_RELR (SDK 20, tag 36,
    size tag 35) packs slots whose own 8 bytes are the target: an even entry is a slot (the next slot follows it), an odd one a bitmap of the 63 slots after the last (as loader.c relr_apply)"""
    m = struct.unpack_from('<I', img, 4)[0]; o = m + struct.unpack_from('<i', img, m + 4)[0]; t = {}
    while o + 16 <= len(img):
        tag, v = struct.unpack_from('<qQ', img, o); o += 16
        if tag == 0: break
        t.setdefault(tag, v)
    out = {}
    for i in range(0, t.get(8, 0) if 7 in t else 0, 24):
        off, info, add = struct.unpack_from('<QQq', img, t[7] + i)
        if info & 0xffffffff == 0x403: out[off] = add
    nxt = 0
    for i in range(0, t.get(35, 0) if 36 in t else 0, 8):
        e = struct.unpack_from('<Q', img, t[36] + i)[0]
        if not e & 1: out[e] = struct.unpack_from('<Q', img, e)[0]; nxt = e + 8; continue
        for b in range(63):
            if e >> (b + 1) & 1: s = nxt + 8 * b; out[s] = struct.unpack_from('<Q', img, s)[0]
        nxt += 8 * 63
    return out

def adrp_targets(d, lo, hi):
    """Addresses in [lo, hi) that the code builds with adrp + add on the same register (the add within the next 8 instructions) → the offsets of those adds, all module offsets. Every word of
    the image is tried (a data word that decodes so only adds a candidate)"""
    w, out = memoryview(d)[:len(d) & ~3].cast('I'), collections.defaultdict(list)
    for i, x in enumerate(w):
        if x & 0x9f000000 != 0x90000000: continue
        rd = x & 31; imm = (x >> 5 & 0x7ffff) << 2 | x >> 29 & 3
        if imm & (1 << 20): imm -= 1 << 21   # signed 21-bit page offset; Python shifts do not truncate
        page = (i * 4 & ~0xfff) + (imm << 12)
        if not lo - 0x1000 <= page < hi: continue
        for j, y in enumerate(w[i + 1:i + 9]):
            if y & 0xffc00000 == 0x91000000 and y >> 5 & 31 == rd:
                t = page + (y >> 10 & 0xfff)
                if lo <= t < hi: out[t].append((i + 1 + j) * 4)
                break
    return out

def phyre_shaders(d, label):
    """Phyre's NVN code immediately precedes its control section, unaligned in RYHP effects; loose blobs also prefix their two lengths (FFX/X-2)."""
    out = []
    for m in re.finditer(re.escape(CTL_MAGIC), d):
        c = m.start()
        if c + 0x708 > len(d): continue
        cn = struct.unpack_from('<I', d, c + 0x20)[0]
        kn = struct.unpack_from('<I', d, c + 0x704)[0]
        k = c - kn
        if k < 0 or kn < 0x80 or cn < 0x760 or c + cn > len(d) or d[k:k + 4] != GFX_MAGIC: continue
        ctl, code = d[c:c + cn], d[k:c]
        st = sph_stage(code)
        if st and not check(label, st, ctl, code): out.append((f'{label}#PHYRE@{k:#x}', st, ctl, code))
    return out


def raw_shaders(d, label, known=()):
    """Control sections in main that are in no GLSLC output and no BNSH file: a shader compiled offline whose control section and code area the code hands to nvnShaderData itself (Advance Wars 1+2:
    Re-Boot Camp, Unity 2020.2 with Bink 2: the movie player's 32: 2 vertex, 22 pixel and 8 compute shaders; without them its movies drew white). Most are 0x20-byte records in data {code area
    pointer, control section pointer, u32 code length, u32 control length} (two tables, main+0x49eae50 and +0x49fb5c0), found as two relocated slots, the second pointing at the control section and
    the first at a code area of the length its control +0x704 gives. The rest the code uses by address (main+0x1546b4c, +0x1547efc): adrp + add to the control section and to a code area it copies
    from, which lies right after the control section's own length (control +0x20, at 16-byte alignment) or right before it. Only a code area the code builds the address of is taken: both neighbours
    can look right, so the one whose address the code builds nearest to the control section's (within 1 KB) is taken: main+0x4a2c670 is a compute shader whose code is the 0x100 bytes before it (adds 0x20 apart,
    main+0x1548014 / +0x1548034); after it lies another vertex shader's code area, whose first 0x100 bytes pass the header and length checks, and that area is the vertex shader main+0x4a2d290 takes from
    before itself (main+0x1548358 / +0x1548374, 0x324 bytes from the first). Compute code areas have no header (SDK 10), so the stage is glslc_stage's, and a headerless one is checked by its length only, never
    across a control section. known: the control sections the other readers took from this main (Celeste's MonoGame effect in main holds some outside any GLSLC output or BNSH file), left out.
    Of 25 mains on hand only that one has such control sections, so the tables of every other game stay as they were"""
    skip = []
    for m in re.finditer(b'\x91\x68\x86\x19', d):
        size = struct.unpack_from('<I', d, m.start() + 0x44)[0]
        if 0x760 < size <= len(d) - m.start(): skip.append((m.start(), m.start() + size))
    for m in re.finditer(b'BNSH\0\0\0\0', d): skip.append((m.start(), m.start() + struct.unpack_from('<I', d, m.start() + 0x1c)[0]))
    ctls = [c for m in re.finditer(re.escape(CTL_MAGIC), d) if not (c := m.start()) & 3 and not any(a <= c < b for a, b in skip) and d[c:c + struct.unpack_from('<I', d, c + 0x20)[0]] not in known]
    if not ctls: return []
    rel, code_of, cset = rel_targets(d), {}, set(ctls)
    for s, c in rel.items():
        if c in cset and s - 8 in rel and c not in code_of and struct.unpack_from('<I', d, s + 8)[0] == struct.unpack_from('<I', d, c + 0x704)[0]: code_of[c] = rel[s - 8]
    built = adrp_targets(d, min(ctls) - 0x100000, max(ctls) + 0x100000) if any(c not in code_of for c in ctls) else {}
    out = []
    for c in ctls:
        nctl, n = struct.unpack_from('<I', d, c + 0x20)[0], struct.unpack_from('<I', d, c + 0x704)[0]
        ctl, why = d[c:c + nctl], 'no code area: no data record points at one, and the code builds the address of none right after or right before it'
        near = lambda k: min(abs(a - b) for a in built[k] for b in built[c])   # how close the code builds this code area's address to the control section's
        for k in ([code_of[c]] if c in code_of else sorted((k for k in ((c + nctl + 15) & ~15, c - n) if k in built and c in built and near(k) < 0x400), key=near)):
            code = d[k:k + n]; st = glslc_stage(ctl, code) if k >= 0 and CTL_MAGIC not in code else None
            if st and not check(label, st, ctl, code): out.append((f'{label}#RAW@{c:#x}', st, ctl, code)); why = None; break
        if why and INLINE and c + nctl + n <= len(d):   # the code area right after the control section: it must pass the stage, header and length checks
            code = d[c + nctl:c + nctl + n]; st = glslc_stage(ctl, code) if CTL_MAGIC not in code else None
            if st and not check(label, st, ctl, code): out.append((f'{label}#RAW@{c:#x}', st, ctl, code)); why = None
        if why: print(f'[RED] {label} control section @{c:#x}: {why}; left out', flush=True)
    return out

from trinity import ONEPACK, fb_field, fb_vec, fb_refs, fb_root   # noqa: E402  (Game Freak's Trinity file system, shared with the porter)
import trinity   # noqa: E402

def trpfs_jobs(files, parts=64):
    """Game Freak's Trinity engine (Pokémon Legends: Z-A): almost everything is in arc/data.trpfs, packs of files, with arc/data.trpfd as their index (trinity.py packs).
    → ([(path, rel, ((pack offset, pack name), …)), …] in about equal sizes, the paths taken)"""
    jobs, taken = [], set()
    for p, r in files:
        packs = trinity.packs(p)
        if packs is None: continue
        for off, name, _ in packs:
            if name is None: red(f'{r}: the pack at {off:#x} has no file the descriptor lists')
        cur, size, step = [], 0, sum(s for _, _, s in packs) / parts
        for off, name, s in sorted(packs):
            cur.append((off, name)); size += s
            if size >= step: jobs.append((p, r, tuple(cur))); cur, size = [], 0
        if cur: jobs.append((p, r, tuple(cur)))
        taken |= {p, p[:-1] + 'd'}
    return jobs, taken

def smash_arc_jobs(files, parts=128):
    """Super Smash Bros. Ultimate's data.arc (17.6 GB, smash_arc.py): the game's current files, in ranges of about equal stored size. → ([(path, rel, entries), …], the paths taken)"""
    import smash_arc
    jobs, taken = [], set()
    for p, r in files:
        if not p.endswith('.arc'): continue   # only .arc files are opened (MT Framework's ARC archives share the extension, not the magic)
        with open(p, 'rb') as f:
            if f.read(8) != smash_arc.MAGIC: continue
        ents = smash_arc.files(p, regions=True); taken.add(p)   # every region's files: some effects exist only in other regions'
        cur, size, step = [], 0, sum(e[2] for e in ents) / parts
        for e in ents:
            cur.append(e); size += e[2]
            if size >= step: jobs.append((p, r, tuple(cur))); cur, size = [], 0
        if cur: jobs.append((p, r, tuple(cur)))
    return jobs, taken

def smash_arc_shaders(path, rel, ents, out):
    """Each file of a range scanned as a file of its own: GLSLC outputs in the SSBH shader databases ('HBSS' … 'RDHS', the .nushdb files: 41 in 13.0.5), BNSH in the effects ('EFFN') and the UI
    layout archives (SARC). Labels name the file by its format (an SSBH resource by its type, 'SHDR') and its path's hash40: /data.arc/SHDR#<hash40>"""
    import mmap, smash_arc
    with open(path, 'rb') as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as d:
        for e in ents:
            if not e[3]: continue
            b = smash_arc.read(d, e)
            kind = b[0x13:0x0f:-1] if b[:4] == b'HBSS' else b[:4]
            label = f'/{rel}/{kind.decode("latin1") if kind.isalnum() else "data"}#{e[0]:010x}'
            n = len(out); scan_blob(b, label, out)
            if len(out) == n and b'\x91\x68\x86\x19' in b: out.extend(glslc_shaders(b, label, need=False))

_OODLE = None
def oodle(comp, n):
    """The game's own decoder: OodleLZ_Decompress (Trinity's packs are Oodle Mermaid, and Oodle is linked into main), or LZ5_decompress_safe (DRAGON QUEST XI S's legacy Unreal paks):
    one Mac host per worker process in its tool mode (dm/host/hle_oodle.c, DM_OODLE_SERVE), fed over a pipe. DM_OODLE_HOST = the host, DM_OODLE_MODULES = the rewritten modules it loads
    (the NSP script sets both for a game with Trinity packs or legacy Unreal paks, profile_guess.py shader_sources)"""
    global _OODLE
    if _OODLE is None:
        import tempfile
        host, mods = os.environ.get('DM_OODLE_HOST'), os.environ.get('DM_OODLE_MODULES')
        if not host or not mods: red('Oodle- or LZ5-compressed game files: set DM_OODLE_HOST (the Mac host, make -C dm/host GAME=<id> dmhost) and DM_OODLE_MODULES (the rewritten modules) to decode them with the game\'s own decoder')
        err = tempfile.TemporaryFile()
        _OODLE = (subprocess.Popen([host, mods], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=err, env=dict(os.environ, DM_OODLE_SERVE='1')), err)
    p, err = _OODLE
    try:
        p.stdin.write(struct.pack('<QQ', len(comp), n)); p.stdin.write(comp); p.stdin.flush()
        got = struct.unpack('<Q', p.stdout.read(8))[0]
    except (BrokenPipeError, struct.error): got = None
    if got != n:
        err.seek(0); red(f'the game\'s decoder in the Mac host failed on a {len(comp)} → {n} byte stream; ---- host output ----\n' + err.read().decode(errors='replace')[-3000:])
    return p.stdout.read(n)

def trinity_shaders(path, rel, packs, out):
    """A range of Trinity packs (trpfs_jobs); each file is scanned like a loose one. Oodle files are decoded by the game's own decoder: DM_GFPAK_DECODED = a folder of those already decoded
    (the porter decodes them on the Android device, trpfs_decoded), else through the Mac host (oodle, DM_OODLE_HOST)"""
    import mmap
    dec = trpfs_decoded('/' + rel, os.path.getsize(path))
    with open(path, 'rb') as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as d:
        for off, name in packs:
            for k, h, comp, n, st, sz in trinity.pack_files(d, off):
                if comp == 3 and dec is not None:
                    if (off, k) not in dec: continue   # decoded on the device: no shader in it
                    data = bytes(dec[off, k])
                elif comp == 3: data = oodle(d[st:st + sz], n)
                elif sz == n: data = d[st:st + sz]
                else: red(f'/{rel}#{name}: file {k} has compression {comp} ({sz} → {n} bytes), which is not known')
                scan_blob(data, f'/{rel}#{name}#{h:016x}', out)

def trpfs_decoded(label, size):
    """The Oodle files of a Trinity file system that hold a BNSH file, decoded already: DM_GFPAK_DECODED/<label with / as __>.dec = 'DTPD', u64 the .trpfs's size, u32 count, then per file
    u64 pack offset, u32 index in the pack, u32 length and the bytes (porter/pipeline.py device_oodle). One file holds the whole file system's shaders, so each worker maps it once and
    indexes it (the split runs one job per range of packs). → {(pack offset, index): memoryview}, or None without a folder or without a file of this size"""
    import mmap
    root = os.environ.get('DM_GFPAK_DECODED')
    if not root: return None
    p = os.path.join(root, label.lstrip('/').replace('/', '__') + '.dec')
    if p in _TRPFS_DEC: return _TRPFS_DEC[p]
    if not os.path.exists(p): return None
    with open(p, 'rb') as f: b = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
    if b[:4] != b'DTPD' or struct.unpack_from('<Q', b, 4)[0] != size: return None
    out, o, mv = {}, 16, memoryview(b)
    for _ in range(struct.unpack_from('<I', b, 12)[0]):
        off, k, n = struct.unpack_from('<QII', b, o); out[off, k] = mv[o + 16:o + 16 + n]; o += 16 + n
    _TRPFS_DEC[p] = out
    return out
_TRPFS_DEC = {}

MONO_ARD, ARH1, ARH2, XBC1, HCPS = 'Monolith ard', b'arh1', b'arh2', b'xbc1', b'HCPS'
def arh_entries(path):
    """Monolith Soft's file archive, an index (.arh) beside the data (.ard) (Xenoblade Chronicles 3: bf3.arh / bf3.ard, 76,445 files in 9.7 GB; each DLC a bf3_dlcNN pair of its own), the format of
    Xenoblade 2's (XbTool's FileArchive): 'arh1', then u32 words: +8 node count, +0xc / +0x10 string table offset / length, +0x14 / +0x18 node table offset / length, +0x1c file table offset,
    +0x20 file count, +0x24 key ^ 0xf3f35353. The string and node tables are XORed word by word with the key. The paths are a trie in the node table ({i32 next, i32 prev}; a node with next < 0
    ends a path: -next is its suffix in the string table, followed by the file index), read back from each end node. The file table: 0x18-byte entries {u64 offset in the .ard, u32 stored length,
    u32 length, u32 type (0 stored, 2 an xbc1 container: 0x30-byte header, then the stream), u32 index}. → [(path, offset, stored length, length, type)], or None when path is no index"""
    with open(path, 'rb') as f: a = f.read()
    if a[:4] == ARH2:   # Xenoblade X: Definitive Edition (sts.arh, 104,824 members): 'arh2', u32 count / alignment, then {u64 hash, u32 disk size, u32 expanded size}
        # from +0x10; offsets accumulate the disk sizes aligned to the index's alignment, and a disk size already includes any xbc1 wrapper (its stream is decoded by the scan)
        if len(a) < 16: return None
        count, align = struct.unpack_from('<2I', a, 4)
        if not align or align & (align - 1) or count > (len(a) - 16) // 16: return None
        out, off = [], 0
        for i in range(count):
            key, size, _ = struct.unpack_from('<Q2I', a, 16 + i * 16)
            if size: out.append((f'/#{key:016x}', off, size, size, 0))
            off += (size + align - 1) & -align
        return out
    if a[:4] != ARH1: return None
    w = list(struct.unpack_from(f'<{len(a) // 4}I', a)); key = w[9] ^ 0xF3F35353
    for o, n in ((w[3], w[4]), (w[5], w[6])):
        for i in range(o // 4, (o + n) // 4): w[i] ^= key
    d = struct.pack(f'<{len(w)}I', *w)
    nn, so, sl, no, _, fo, fc = w[2:9]; strt = d[so:so + sl]
    nodes = list(struct.iter_unpack('<ii', d[no:no + 8 * nn])); names = {}
    for i, (nx, pv) in enumerate(nodes):
        if nx >= 0 or pv < 0: continue
        e = strt.index(b'\0', -nx); ch, cur = [], i
        while nodes[cur][0]: prev = nodes[cur][1]; ch.append(chr(cur ^ nodes[prev][0])); cur = prev
        names[struct.unpack_from('<i', strt, e + 1)[0]] = ''.join(reversed(ch)) + strt[-nx:e].decode('utf-8', 'replace')
    return [(names.get(i, f'#{i}'), off, csz, usz, t) for i, (off, csz, usz, t, _) in enumerate(struct.iter_unpack('<qIIII', d[fo:fo + 0x18 * fc]))]

def ard_jobs(files, parts=64):
    """Every file of every Monolith archive (an .ard with its .arh beside it), in ranges of about equal stored length. → ([(ard path, rel, (MONO_ARD, entries)), …], the .ard / .arh paths)"""
    ar = [(p, r, arh_entries(p[:-1] + 'h')) for p, r in files if p.endswith('.ard') and os.path.exists(p[:-1] + 'h')]
    ar = [x for x in ar if x[2] is not None]
    jobs, step = [], sum(e[2] for _, _, es in ar for e in es) / parts
    for p, r, es in ar:
        cur, size = [], 0
        for e in sorted(es, key=lambda e: e[1]):
            cur.append(e); size += e[2]
            if size >= step: jobs.append((p, r, (MONO_ARD, tuple(cur)))); cur, size = [], 0
        if cur: jobs.append((p, r, (MONO_ARD, tuple(cur))))
    return jobs, {x for p, _, _ in ar for x in (p, p[:-1] + 'h')}

def xbc1(d, at=0):
    """An xbc1 container: 'xbc1', u32 compression (0 stored, 1 zlib, 3 zstd), u32 length, u32 stored length, u32 hash, 28-byte name, the stream from +0x30"""
    import zlib
    t, usz, csz = struct.unpack_from('<III', d, at + 4); raw = d[at + 0x30:at + 0x30 + csz]
    out = zstd_mod().decompress(raw) if t == 3 else zlib.decompress(raw) if t == 1 else raw if t == 0 else None
    if out is None or len(out) != usz: raise ValueError(f'xbc1 compression {t}, {len(out or b"")} of {usz} bytes')
    return out

CMPZ = b'cmp\0zlib'
def cmp_zlib(d, off):
    """A Firehawk effect resource's zlib stream: 'cmp\0zlib', u32 stored length, u32 length, the stream (as upstream nxnative's monolith_cmp_data). → its bytes, or None for bytes that only look like one"""
    import zlib
    if off + 16 > len(d): return None
    size, raw = struct.unpack_from('<2I', d, off + 8)
    if not size or size > len(d) - off - 16: return None
    z = zlib.decompressobj()
    try: data = z.decompress(d[off + 16:off + 16 + size]) + z.flush()
    except zlib.error: return None
    if not z.eof or len(data) != raw: red(f'cmp zlib @{off:#x}: {len(data)} bytes, not the {raw} its header gives')
    return data

def spch_shaders(d, b, label):
    """A Monolith shader archive ('HCPS', version 1010 in Xenoblade Chronicles 3; xc3_lib's Spch): u32 offset / count pairs from +8 of the SLCT offsets (8 bytes each, offset into the SLCT section
    first), an unknown table, the SLCT section, the code section (xV4, the code areas) and the control sections (0x880 each), all relative to the HCPS. An SLCT: 'SLCT', u32, u32 count / offset of
    strings, u32 count / offset of programs ({u32 offset, u32 length} of each program's NVSD), then from +0x28 u32 control offset / length and code offset / length of its programs, which follow each
    other in both sections. An NVSD lists its stages from +0x18 (u32 offset / count of 20-byte entries {u32 stage index, u32 code offset, u32 code length, u32 control offset, u32 control length},
    relative to the program's start in each section). A program's vertex / pixel stages are a pair"""
    try:
        ver, so, sc, _, _, slo, sll, xo, xl, uo, ul = struct.unpack_from('<11I', d, b + 4)
    except struct.error: return None
    if not (0 < sc < 0x100000 and b + max(so + 8 * sc, slo + sll, xo + xl, uo + ul) <= len(d)): return None   # 'HCPS' in other data
    sl, xv4, ctls, out = d[b + slo:b + slo + sll], d[b + xo:b + xo + xl], d[b + uo:b + uo + ul], []
    if xv4[:4] not in (GFX_MAGIC, CS_MAGIC): return None   # a PC build's archive (GLSL; XC3's first DLC still carries six .pcsmt files), which the Switch game never loads
    for k in range(sc):
        s = sl[struct.unpack_from('<I', d, b + so + 8 * k)[0]:]
        if s[:4] != b'SLCT': red(f'{label} HCPS @{b:#x} (version {ver}): SLCT {k} has no magic')
        uc, _, xc, _ = struct.unpack_from('<4I', s, 0x28)
        for where, st, ctl, code in slct_programs(s, xv4, xc, ctls, uc, f'{label} HCPS @{b:#x} SLCT {k}', strict=True):
            out.append((f'{label}#HCPS@{b:#x}#slct{k}#{where}', st, ctl, code))
    return out

def slct_programs(s, xv4, xc, ctls, uc, label, strict):
    """The programs of an SLCT (s: its bytes on): each program's stages, their code areas from xv4[xc:] and control sections from ctls[uc:], the programs following each other in both.
    → [('var<program>', stage, control, code)]; strict: a stage that does not check is a red line, else the whole SLCT is taken for no shader (None)"""
    _, _, _, npr, opr = struct.unpack_from('<5I', s, 4); out = []
    for p in range(npr):
        po, pl = struct.unpack_from('<II', s, opr + 8 * p); nv = s[po:po + pl]
        eo, en = struct.unpack_from('<II', nv, 0x18); xe = ue = 0
        for si, co, cl, to, tl in (struct.unpack_from('<5I', nv, eo + 20 * i) for i in range(en)):
            if not cl: continue
            code, ctl = xv4[xc + co:xc + co + cl], ctls[uc + to:uc + to + tl]
            st = 'cs' if code[:4] == CS_MAGIC else sph_stage(code) if code[:4] == GFX_MAGIC else 'cs' if STAGE5_CS and si == 5 else None   # stage 5 is compute, whose code may have no header (Xenoblade Chronicles X: Definitive Edition's sts.ard, Xenoblade Chronicles: Definitive Edition's loose shd_lgt / shd_post.wishp) for profiles that say so (shader_stage5_compute, or shader_loose_monolith); check() still matches the control's code length
            why = 'no code area header' if not st else check(label, st, ctl, code)
            if why and strict: red(f'{label} program {p} stage {si}: {why}')
            if why: return None
            out.append((f'var{p}', st, ctl, code)); xe, ue = max(xe, co + cl), max(ue, to + tl)
        xc, uc = xc + xe, uc + (ue + 7 & ~7)   # control sections are 8-byte aligned (main's are 0x9e1, 0x87f … bytes long)
    return out

def slct_loose(d, label):
    """SLCTs outside an HCPS, their offsets relative to the SLCT itself (Xenoblade Chronicles 3's main+0x14e01c0: three programs of the engine's own, 6 shaders, controls at +0x368, code at
    +0x4000, used from the title screen on). Taken only when every stage checks (slct_programs), so an 'SLCT' in other data adds nothing"""
    out = []
    for m in re.finditer(b'SLCT', d):
        b = m.start()
        try:
            uc, un, xc, xn = struct.unpack_from('<4I', d, b + 0x28)
            if not (0 < un and 0 < xn and b + max(uc + un, xc + xn) <= len(d) and d[b + uc:b + uc + 4] == CTL_MAGIC and d[b + xc:b + xc + 4] in (GFX_MAGIC, CS_MAGIC)): continue
            r = slct_programs(d[b:], d[b:], xc, d[b:], uc, f'{label} SLCT @{b:#x}', strict=False)
        except struct.error: continue
        if r: out += [(f'{label}#SLCT@{b:#x}#{w}', st, ctl, code) for w, st, ctl, code in r]
    return out

def mono_shaders(d, label, out, depth=0):
    """Shader archives in a Monolith file: HCPS in the file itself (.wishp, .wimdo models, .wiefxa effects, .wipac) or in its xbc1 streams (.wismt model and .wismda map streams)"""
    for m in re.finditer(HCPS, d):
        r = spch_shaders(d, m.start(), label)
        if r: out.extend(r)
    if depth: return
    for m in re.finditer(XBC1, d):
        try: s = xbc1(d, m.start())
        except Exception: continue   # 'xbc1' in other data (bad lengths, zlib / zstd errors)
        mono_shaders(s, f'{label}#xbc1@{m.start():#x}', out, 1)

def ard_shaders(path, rel, ents, out):
    """A range of a Monolith archive's files (ard_jobs), each taken out of its xbc1 container and scanned (mono_shaders)"""
    with open(path, 'rb') as f:
        for name, off, csz, usz, t in ents:
            f.seek(off); d = f.read(csz + (0x30 if t == 2 else 0))
            if t == 2:
                if d[:4] != XBC1: red(f'/{rel}{name}: type 2 without an xbc1 container')
                d = xbc1(d)
            if HCPS in d or XBC1 in d: mono_shaders(d, f'/{rel}{name}', out)
            # GLSLC outputs: the Firehawk effect archives (.wipac, 'FirehawkAssetArchive') keep their effects' shaders as whole compiler outputs beside a few HCPS
            if b'\x91\x68\x86\x19' in d: out.extend(glslc_shaders(d, f'/{rel}{name}', need=False))
            # ... and more of them in zlib streams of their own inside the file ('cmp\0zlib', upstream nxnative's monolith_cmp_data): 4,412 effect shaders of Xenoblade Chronicles 3
            # (.wipac, .wiefxa), among them the particles' update (vertex 09bd50b78ed863f0, geometry 293ecebc0136519b). Without them the husks' red particles, the send-off's
            # white ones, the glow of far items and many cutscene effects were missing, and the app captured a few of them at run time
            if CMPZ in d:
                for m in re.finditer(CMPZ, d):
                    z = cmp_zlib(d, m.start())
                    if z is None: continue
                    lab = f'/{rel}{name}#cmp-zlib@{m.start():#x}'
                    if HCPS in z or XBC1 in z: mono_shaders(z, lab, out)
                    if b'\x91\x68\x86\x19' in z: out.extend(glslc_shaders(z, lab, need=False))

UE_LEGACY = 'UE legacy pak'
UE_IOSTORE = 'UE inline IoStore'
def ue_legacy_jobs(files, parts=64):
    """Legacy Unreal paks (version 4, DRAGON QUEST XI S: pakchunk0-Switch.pak and pakchunk1-Switch.pak, 13.8 GB, and the update's *_0_P.pak): the engine mounts them all as one view, and a patch pak
    (name ending in _P.pak) wins over the others for the same path. Version 8 reads shader archives (Unreal 4.22, Minecraft Dungeons) and the shaders a game keeps inline instead
    (Trials of Mana: .uexp and GlobalShaderCache-*.bin), and orders patches by the numeric suffix before _P.
    → ([(pak path, rel, (UE_LEGACY, names)), …] in about equal raw sizes, the pak paths taken)"""
    inline = uepak.inline_set(p for p, _ in files if p.endswith('.pak'))   # inline version 11 paks, decided for the whole RomFS (uepak.inline_set: ASTRONEER)
    def pak_priority(p, rel):
        try:
            with open(p, 'rb') as f: version = uepak.pak_version(f)
        except (OSError, ValueError, struct.error): return None
        if version not in uepak.LEGACY and p not in inline: return None
        if not rel.endswith('_P.pak'): return 0
        patch = re.search(r'_([0-9]+)_P\.pak$', posixpath.basename(rel)) if version == 8 else None
        return int(patch[1]) + 1 if patch else 1
    paks = [(priority, r, p) for p, r in files if p.endswith('.pak') and (priority := pak_priority(p, r)) is not None]
    if not paks: return [], set()
    view = {}
    for priority, r, p in sorted(paks):   # higher-priority patches replace earlier entries within each pak folder
        pk = uepak.Pak(p)
        folder = os.path.dirname(p)
        with pk.f:
            # Unreal searches all paks at a delete record's priority for a live copy. A patch can move an asset between chunks at the same priority.
            for name in pk.deleted:
                key = folder, posixpath.normpath(pk.mount + name)
                if (current := view.get(key)) and current[0] < priority: del view[key]
            for name, e in pk.legacy_shader_entries(): view[(folder, posixpath.normpath(pk.mount + name))] = (priority, p, r, name, e['raw'])
    jobs, cur, size, step = [], collections.defaultdict(list), 0, sum(v[4] for v in view.values()) / parts
    for _, p, r, name, raw in sorted(view.values(), key=lambda x: (x[2], x[3])):
        cur[(p, r)].append(name); size += raw
        if size >= step: jobs += [(p_, r_, (UE_LEGACY, tuple(ns))) for (p_, r_), ns in cur.items()]; cur, size = collections.defaultdict(list), 0
    jobs += [(p_, r_, (UE_LEGACY, tuple(ns))) for (p_, r_), ns in cur.items()]
    # Unreal 4.26's IoStore beside an inline pak (Ender Lilies): the material shaders are in the ExportBundleData chunks of its TOC (Zlib), in jobs of about equal raw size
    done = set(); rels = {p: r for p, r in files}
    for folder in sorted({os.path.dirname(p) for _, _, p in paks if p in inline}):
        for tp in uepak.io_inline_tocs(folder):
            t = uepak.Toc(tp); rel = rels.get(tp) or os.path.basename(tp); chunks = t.of_type_any(uepak.IO_EXPORT_BUNDLE)
            step, cur, size = max(1, sum(t.ranges[i][1] for i in chunks) // parts), [], 0
            for i in chunks:
                cur.append(i); size += t.ranges[i][1]
                if size >= step: jobs.append((tp, rel, (UE_IOSTORE, tuple(cur)))); cur, size = [], 0
            if cur: jobs.append((tp, rel, (UE_IOSTORE, tuple(cur))))
            done.add(tp)
    return jobs, {p for _, _, p in paks} | done

_PAKS = {}
def ue_iostore_shaders(path, rel, chunks, out):
    """Chunks of an Unreal 4.26 IoStore container (ue_legacy_jobs): the cooked packages, scanned for the inline shader records"""
    t = uepak.Toc(path)
    for i in chunks: ue_inline_shaders(t.read(i), f'/{rel}#{t.ids[i].hex()}', out)

def ue_legacy_shaders(path, rel, names, out):
    """Files of a legacy Unreal pak (ue_legacy_jobs), each decoded block by block with the game's own decoder (DRAGON QUEST XI S: LZ5; zlib blocks, OCTOPATH TRAVELER's, by uepak itself) and scanned for the shader records the engine keeps inline"""
    pk = _PAKS.get(path) or _PAKS.setdefault(path, uepak.Pak(path, uepak.file_key(path)))   # file_key: a pak with encrypted files and an open index (Security Breach)
    dec = ue_legacy_decoded(path, rel)
    for name in names:
        e = pk.entry(name)
        if dec is not None and e['method'] and e['method'] not in uepak.ZLIB:   # LZ5 (version 4) or Oodle (an inline version 11 pak), decoded on the device
            if name not in dec[1]: continue   # decoded on the device and holds no shader record (hle_oodle.c ue_has_shader)
            o, n = dec[1][name]; dec[0].seek(o); d = dec[0].read(n)
            if len(d) != n or n != e['raw']: red(f'/{rel}#{name}: the file decoded on the device is cut short ({len(d)} of {e["raw"]} bytes)')
        else: d = pk.read(name, decode=oodle)
        # The labels use forward slashes on every host. Version 4 labels once followed the host's separators: OCTOPATH TRAVELER's tables, written on Windows, held
        # "..\..\..\Engine\..." (the mount point not cut off), its shader_groups (#Engine/, #Kingship/) matched none of them, and a split on Linux or the Mac, which
        # files them as engine and game, differed from them, so the port stopped there
        label = re.sub(r"^(\.\./)+", "", posixpath.normpath(pk.mount + name))
        if pk.version == 8 and name.endswith('.ushaderbytecode'): out.extend(ue_shaders(d, f'/{rel}#{label}', version=1))
        else: ue_inline_shaders(d, f'/{rel}#{label}', out)

_UEL_DEC = {}
def ue_legacy_decoded(path, rel):
    """A legacy Unreal pak's LZ5 files decoded already, on the Android device (the porter's device_ue_legacy; DRAGON QUEST XI S, profile key ue_legacy_decode device): the files that can hold a
    shader record, in <version dir>/ue_legacy/<rel with / as __>.dec = 'DULD', u64 the pak's size, u32 count, then per file u16 name length, the name (UTF-8), u32 length and the bytes.
    A DLC pak (rel aoc/<index>/…, DM_SPLIT_AOC) has its file in <id>_build/aoc_ue_legacy/<rel after aoc/ with / as __>.dec (porter device_ue_legacy).
    An LZ5 file not in it holds no shader record. None: no such file (the Mac decodes through the host, oodle). → (open file, {name: (offset, length)})"""
    if path in _UEL_DEC: return _UEL_DEC[path]
    ap = os.path.abspath(path); romfs = ap[:len(ap) - len(rel)].rstrip('\\/')
    if rel.startswith('aoc/'): p = os.path.join(romfs, 'aoc_ue_legacy', rel[len('aoc/'):].replace('/', '__') + '.dec')
    else: p = os.path.join(os.path.dirname(romfs), 'ue_legacy', rel.replace('/', '__') + '.dec')
    if not os.path.isfile(p): _UEL_DEC[path] = None; return None
    f = open(p, 'rb'); head = f.read(16)
    if len(head) != 16 or head[:4] != b'DULD' or struct.unpack_from('<Q', head, 4)[0] != os.path.getsize(path): red(f'{p}: not the decoded files of /{rel} (stale: port again)')
    ent = {}
    for _ in range(struct.unpack_from('<I', head, 12)[0]):
        name = f.read(struct.unpack('<H', f.read(2))[0]).decode('utf-8'); n = struct.unpack('<I', f.read(4))[0]
        ent[name] = (f.tell(), n); f.seek(n, os.SEEK_CUR)
    _UEL_DEC[path] = (f, ent); return _UEL_DEC[path]

ZLIB_HEAD = re.compile(b'\x78[\x01\x5e\x9c\xda]')
def ue_inline_shaders(d, label, out):
    """Shaders kept inline in cooked Unreal packages (UE 4.18, DRAGON QUEST XI S: each material's shader map in its .uexp, 38 to 87 shaders in the ones looked at, and the engine's global shaders in
    Engine/GlobalShaderCache-GLSL_SWITCH.bin, 945): each shader's code is a byte array (i32 length, then the bytes) holding one zlib stream, which inflates to an LSLG record as in the shader code
    archives (uepak.lslg). Found by the zlib header and the length in front of it: a stream that inflates whole from exactly that many bytes and starts with LSLG (every such stream in the files
    looked at). A record stored without compression (LSLG right after its length) is taken too. The engine combines vertex and pixel shaders per draw (separable_pairs)"""
    import zlib
    def take(s, at):
        rec = uepak.lslg(s)
        if not rec: red(f'{label}: the shader record at {at:#x} is not an LSLG record of the known layout')
        tag, ctl, code = rec; st = UE_TAG.get(tag)
        if not st: red(f'{label}: the shader record at {at:#x} has stage tag {tag}')
        why = check(label, st, ctl, code)
        if why: red(f'{label}: shader at {at:#x} ({st}): {why}')
        out.append((f'{label}#UE{at:x}', st, ctl, code))
    for m in ZLIB_HEAD.finditer(d):
        i = m.start(); n = int.from_bytes(d[i - 4:i], 'little') if i >= 4 else 0
        if not 2 <= n <= len(d) - i: continue
        z = zlib.decompressobj()
        try: s = z.decompress(d[i:i + n])
        except zlib.error: continue
        if z.eof and not z.unused_data and s[:4] == b'LSLG': take(s, i)
    import lz4.block   # (requirements.txt; imported here, not under the decode's except, so a missing module stops the split instead of skipping every LZ4 record)
    for m in re.finditer(b'LSLG', d):
        i = m.start(); n = int.from_bytes(d[i - 4:i], 'little') if i >= 4 else 0
        if 2 <= n <= len(d) - i and uepak.lslg(d[i:i + n]): take(d[i:i + n], i); continue
        # An LZ4 block (ASTRONEER, an inline version 11 pak: uepak.inline_set): the record's first bytes are the block's first literals, after its token and, when there are 15 or more
        # of them, the literal length's extra bytes (73 for 7; ff 03 for 18), and the block's i32 length is in front of the token. 1,530 of 1,530 in the global shader cache and
        # 47,720 in the materials' .uexp decoded this way, none left over
        for k in range(1, 7):
            j = i - k; n = int.from_bytes(d[j - 4:j], 'little') if j >= 4 else 0
            if not 8 <= n <= len(d) - j: continue
            try: s = lz4.block.decompress(d[j:j + n], uncompressed_size=1 << 22)
            except (lz4.block.LZ4BlockError, ValueError): continue
            if uepak.lslg(s): take(s, j); break

def ue_modern_pack(path):
    """Whether the file is an Unreal modern pak (version 11) or an IoStore container (.utoc / .ucas): the shaders of a modern Unreal game live in the shader code archives the decode stage
    wrote (ue_shaders), not in the file, and these are the biggest files of its RomFS (FINAL FANTASY RESONANCE's are 8.9 GB) — reading them whole finds nothing and fills the device's
    memory. A legacy pak (version 4) keeps its shaders inline in the cooked packages, so it is left to the legacy path"""
    ext = os.path.splitext(path)[1].lower()
    if ext in ('.ucas', '.utoc'): return True
    if ext != '.pak': return False
    try:
        with open(path, 'rb') as f: return uepak.pak_version(f) == 11
    except (OSError, ValueError, struct.error): return False

def yaz0(s):
    """Yaz0 decompression (Super Mario 3D World + Bowser's Fury: almost all of RomFS is .szs = SARC wrapped in Yaz0). Pure Python runs at about 20–45 MB/s per core, under a minute for the whole 4.7 GB RomFS in parallel, and needs no extra dependency.
    Group header bits: 1 = one literal byte; 0 = back-reference, 2 bytes {length high nibble, 12-bit distance} (distance + 1); length 0 reads one more byte + 0x12, else + 2. Overlapping copies are expanded by their period"""
    n = int.from_bytes(s[4:8], 'big'); out = bytearray(); si = 16
    while len(out) < n:
        h = s[si]; si += 1
        for _ in range(8):
            if h & 0x80:
                out.append(s[si]); si += 1
            else:
                b1, b2 = s[si], s[si + 1]; si += 2
                dist, ln = ((b1 & 15) << 8 | b2) + 1, b1 >> 4
                if ln: ln += 2
                else: ln = s[si] + 0x12; si += 1
                st = len(out) - dist
                out += out[st:st + ln] if dist >= ln else (out[st:] * (ln // dist + 1))[:ln]
            if len(out) >= n: break
            h <<= 1
    return bytes(out[:n])

def sarc_members(d):
    hl, bom, size, doff = struct.unpack_from('<HHII', d, 4)
    n = struct.unpack_from('<H', d, hl + 6)[0]
    names = hl + 12 + 16 * n + 8
    for i in range(n):
        h, attr, s, e = struct.unpack_from('<IIII', d, hl + 12 + 16 * i)
        # the name up to its NUL, not the rest of the archive split at every NUL: Pokémon Legends: Z-A's Trinity packs hold SARCs of thousands of members, and splitting the whole tail
        # for each name kept the split's workers busy for over 40 minutes
        p = names + (attr & 0xffffff) * 4; z = d.find(b'\0', p)
        nm = d[p:z if z >= 0 else len(d)].decode('utf-8', 'replace') if attr >> 24 else f'#{i}'
        yield nm, d[doff + s:doff + e]

NV_STAGES = ['vs', 'ps', 'gs', 'hs', 'ds', 'cs']   # NVN stage order
COMMON, TREES = None, {}   # Unity common strings and borrowed type trees (given when the pool starts)
ZDICTS, _ZD = {}, {}       # zstd dictionaries by ID (given when the pool starts) and their digested form in this process

def _pool_init(common, trees, zdicts={}):
    global COMMON, TREES, ZDICTS
    COMMON, TREES, ZDICTS = common, trees, zdicts

def zs_dicts(romfs):
    """Tears of the Kingdom compresses its RomFS files with zstd dictionaries (the frame header names one, ID 1 for the shader packages). They ship as Pack/ZsDic.pack.zs:
    a SARC (itself plain zstd) of *.zsdic files, each a zstd dictionary (magic 0xEC30A437, then its ID). → {ID: dictionary}; {} without that file (Mario's .zs are plain zstd)"""
    p = os.path.join(romfs, 'Pack/ZsDic.pack.zs')
    if not os.path.exists(p): return {}
    d = zstd_mod().decompress(open(p, 'rb').read())
    return {struct.unpack_from('<I', m, 4)[0]: m for _, m in sarc_members(d) if m[:4] == bytes.fromhex('37a430ec')}

def unzs(path):
    """A zstd file decompressed: frames without a dictionary as they are, frames that name one with that dictionary from ZDICTS. The zstd module, not the zstd command: Windows has no
    such command (Mario vs. Donkey Kong's .zs shaders stopped the split there), and the porter already requires the module"""
    d = open(path, 'rb').read()
    fhd = d[4] if len(d) > 5 and d[:4] == bytes.fromhex('28b52ffd') else 0
    n, o = (0, 1, 2, 4)[fhd & 3], 6 - (fhd >> 5 & 1)   # dictionary ID size; it follows the window descriptor, which single-segment frames omit
    did = int.from_bytes(d[o:o + n], 'little')
    zstd = zstd_mod()
    if not did: return zstd.decompress(d)
    if did not in ZDICTS: red(f'{path}: a frame needs zstd dictionary {did}, which Pack/ZsDic.pack.zs does not have')
    if did not in _ZD: _ZD[did] = zstd.ZstdDict(ZDICTS[did])
    return zstd.decompress(d, zstd_dict=_ZD[did])

LZ4_FRAME_MAGIC = bytes.fromhex('04224d18')   # an LZ4 frame (lz4.frame); HAL's .cmp containers hold these as well as zstd frames

def frame_size(f):
    """The decompressed size a zstd or LZ4 frame header gives, or None when the header gives none.
    zstd: frame header descriptor at +4; the size field (0, 1, 2, 4 or 8 bytes; 2 bytes count from 256) follows the window descriptor (absent in a single-segment frame) and
    the dictionary ID (0, 1, 2 or 4 bytes). LZ4: FLG at +4, BD at +5, then an 8-byte content size when FLG bit 3 is set"""
    if len(f) < 6: return None
    if f[:4] == LZ4_FRAME_MAGIC: return int.from_bytes(f[6:14], 'little') if f[4] & 8 and len(f) >= 14 else None
    fhd = f[4]
    single = fhd >> 5 & 1
    width = (single, 2, 4, 8)[fhd >> 6]
    if not width: return None
    at = 5 + (not single) + (0, 1, 2, 4)[fhd & 3]
    return int.from_bytes(f[at:at + width], 'little') + (256 if width == 2 else 0)

def unsized(d, where):
    """HAL's .cmp container (Kirby and the Forgotten Land): a u32 decompressed size, then one zstd or LZ4 frame. → the decompressed bytes.
    A file only looks like one when its frame header gives a size other than the prefix (Tears of the Kingdom's *.quad files: a hash, then a zstd frame of its own size):
    it is returned unchanged. A frame that fails to decompress, or decompresses to another size than the prefix, is a red line and the file is scanned as it is"""
    size, frame = struct.unpack_from('<I', d)[0], d[4:]
    if frame_size(frame) not in (None, size): return d
    try:
        if frame[:4] == LZ4_FRAME_MAGIC:
            import lz4.frame
            out = lz4.frame.decompress(frame)
        else: out = zstd_mod().decompress(frame)
    except Exception as e: why = str(e) or type(e).__name__
    else:
        if len(out) == size: return out
        why = f'{len(out)} bytes where the prefix gives {size}'
    print(f'[RED] {where}: a size-prefixed frame did not decompress ({why}); scanned as it is', flush=True)
    return d

def unity_program(code, where, stage=None):
    """Unity's Switch program code → [(stage, control, code)]; stage = the subprogram's stage from m_ParsedForm, which only the pre-2019.3 layout needs"""
    if len(code) >= 0x14 and code[0x10:0x14] == CTL_MAGIC:   # before 2019.3: 0x10 header + control section + code area, one stage
        if stage is None: red(f'{where}: pre-2019.3 subprogram whose stage is not in m_ParsedForm')
        nctl, ncode = struct.unpack_from('<2i', code, 8); a = 0x10; end = a + nctl + ncode
        ctl, cd = code[a:a + nctl], code[a + nctl:end]
        why = check(where, stage, ctl, cd) if end <= len(code) else 'block out of bounds'
        if why: red(f'{where} {stage}: {why}')
        if end != len(code): red(f'{where}: program code is {len(code):#x} bytes, but control section + code area end at {end:#x}')
        return [(stage, ctl, cd)]
    h = struct.unpack_from('<24i', code, 0); out = []; end = 0x60
    for i, st in enumerate(NV_STAGES):
        off, nctl, ncode = h[6 + i], h[12 + i], h[18 + i]
        if off == -1: continue
        a = 0x60 + off; ctl, cd = code[a:a + nctl], code[a + nctl:a + nctl + ncode]
        why = check(where, st, ctl, cd) if a + nctl + ncode <= len(code) else 'block out of bounds'
        if why: red(f'{where} {st}: {why}')
        out.append((st, ctl, cd)); end = max(end, a + nctl + ncode)
    if end != len(code): red(f'{where}: program code is {len(code):#x} bytes, but the stage blocks end at {end:#x}')
    return out

def unity_stages(o):
    """Shader object → {subprogram index: stage}, from the passes of m_ParsedForm (progVertex / progFragment / ... m_SubPrograms[].m_BlobIndex)"""
    m = {}
    for sub in (o.get('m_ParsedForm') or {}).get('m_SubShaders', []):
        for p in sub.get('m_Passes', []):
            for field, st in (('progVertex', 'vs'), ('progFragment', 'ps'), ('progGeometry', 'gs'), ('progHull', 'hs'), ('progDomain', 'ds')):
                for sp in (p.get(field) or {}).get('m_SubPrograms', []): m.setdefault(sp.get('m_BlobIndex'), st)
    return m

def unity_code_blobs(o):
    """Shader object → the subprogram indices that hold program code, or None when every entry does (before Unity 2022). Unity 2022 also keeps the parameters of each program in the blob
    as entries of their own (m_ParameterBlobIndices of each program), and the player's programs are m_PlayerSubPrograms[tier][].m_BlobIndex (Ace Attorney Investigations Collection, Unity 2022.3).
    Both fields came together: UnityPy's type trees for 2020.3.18 (Engage) and 2021.3 have neither, so older games read every entry as before"""
    progs = [p.get(f) or {} for sub in (o.get('m_ParsedForm') or {}).get('m_SubShaders', []) for p in sub.get('m_Passes', [])
             for f in ('progVertex', 'progFragment', 'progGeometry', 'progHull', 'progDomain')]
    if not any('m_ParameterBlobIndices' in p for p in progs): return None
    return {sp['m_BlobIndex'] for p in progs for tier in p.get('m_PlayerSubPrograms', []) for sp in tier}

def unity_compute(x, base, trees):
    """ComputeShader objects (class 72) of a serialized file → [(where, 'cs', control, code)]: each kernel variant's code is a program code with one stage, compute (Monster Train 2,
    Unity 2022.3: the post-processing stack's 12 compute shaders, its colour grading LUT baker among them, in Data/sharedassets2.assets). Raises NoTree in the first pass, so the file is scanned
    again with the borrowed trees and unityfs.py's layouts; in the second pass a class still without a tree is reported and its kernels left out, as before compute shaders were read.
    Unity 2022.3 lists a kernel's variants in uniqueVariants; Unity 2020.3 keys them by keyword set in variantMap (AI: THE SOMNIUM FILES - nirvanA Initiative's bundles, whose type trees say so);
    in Unity 2019.4 each kernel is its one variant, with the code itself (Unpacking)"""
    import unityfs
    out = []
    try:
        for cid, pid, o in unityfs.serialized_objects(x, COMMON, {unityfs.CLASS_COMPUTE_SHADER}, trees):
            for v in o['variants']:
                for k in v['kernels']:
                    for i, u in enumerate(k['uniqueVariants'] if 'uniqueVariants' in k else [p['second'] for p in k['variantMap']] if 'variantMap' in k else [k]):
                        if not u['code']: continue   # Unity 6 may ship empty kernels (DAVE THE DIVER); they have no program to decode
                        where = f'{base}#{o["m_Name"]}#{k["name"]}.{i}'
                        out.extend((where, st, ctl, cd) for st, ctl, cd in unity_program(u['code'], where, 'cs'))
    except unityfs.NoTree as e:
        if not TREES: raise
        print(f'[RED] {base}: ComputeShader objects that no bundle lends a type tree to and unityfs.py has no layout for, their kernels are left out ({e})', flush=True)
        return []
    return out

# Unity's shader compiler platform of the Switch (ShaderCompilerPlatform: 4 is Direct3D 11, 18 Vulkan, 19 Switch). A Shader may hold programs for other platforms too: Picture Painting
#   Puzzle 1000 (Unity 2017.4) ships its Windows bundles beside the Switch ones (Data/StreamingAssets/StandaloneWindows64 and .../Switch), whose shaders hold only Direct3D 11 programs
#   that the NVN reader cannot read (2026-12-09). The game never loads them, so programs of every other platform are left out
UNITY_SWITCH = 19

def unity_shaders(d, label, out, trees):
    """Shaders and compute shaders in a UnityFS bundle or serialized file → out; raises NoTree when no type tree is available"""
    import unityfs
    if COMMON is None: red(f'{label}: a Unity asset, but main has no Unity common string table')
    sers = unityfs.bundle_nodes(d, unityfs.serialized_head) if d[:8] == b'UnityFS\0' else [('', d)]   # one node at a time, and only the serialized files
    for node, x in sers:
        if not unityfs.is_serialized(x): continue
        for cid, pid, o in unityfs.serialized_objects(x, COMMON, {unityfs.CLASS_SHADER}, trees):
            name = o['m_ParsedForm']['m_Name'] if 'm_ParsedForm' in o else o.get('m_Name', '?')
            stages = unity_stages(o); other = set()
            for plat, k, sp in unityfs.shader_programs(o, unity_code_blobs(o)):
                if plat != UNITY_SWITCH: other.add(plat); continue
                where = f'{label}{":" + node if node else ""}#{name}#var{plat}.{k}'
                code = unityfs.subprogram(sp)[4]
                out.extend((where, st, ctl, cd) for st, ctl, cd in unity_program(code, where, stages.get(k)))
            if other: print(f'{label}{":" + node if node else ""}#{name}: programs for Unity shader platform(s) {sorted(other)} left out (not Switch, {UNITY_SWITCH})', flush=True)
        out.extend(unity_compute(x, f'{label}{":" + node if node else ""}', trees))
        x = None   # let this node go before bundle_nodes unpacks the next

def scan_blob(d, label, out):
    if d[:4] == b'Yaz0': d = yaz0(d)
    if d[:4] == b'SARC':
        for nm, m in sarc_members(d): scan_blob(m, f'{label}/{nm}', out)
        return
    if d[:4] == b'BAHS': out.extend(bahs_shaders(d, label)); return
    if d[:4] == b'MSHD': out.extend(mshd_shaders(d, label)); return
    if NMPL in d: out.extend(nmpl_shaders(d, label)); return
    if d[:4] == b'GFS0' and b'HNSHV002' in d: out.extend(gsc_shaders(d, label)); return
    if d[:8] == DBX: out.extend(dbx_shaders(d, label)); return
    if d[:4] == PGDAT and len(d) >= 0x1c and (mem := pgdat_members(d, label)) is not None:   # PlatinumGames
        for nm, m in mem: scan_blob(m, f'{label}/{nm}', out)
        return
    if d[:4] in PG_STAGES and len(d) >= 0x18 and d[(o := struct.unpack_from('<I', d, 0xc)[0]):o + 4] == CTL_MAGIC: out.extend(pg_shader(d, label)); return
    if pg := pg_sized_shader(d, label): out.extend(pg); return
    if one := sized_sections(d, label): out.extend(one); return
    for m in re.finditer(b'BNSH\0\0\0\0', d):
        size = struct.unpack_from('<I', d, m.start() + 0x1c)[0]
        if m.start() + size <= len(d) and d[m.start() + 0x60:m.start() + 0x64] == b'grsc': out.extend(bnsh_shaders(d, m.start(), label))
    if MGFX in d: out.extend(mgfx_shaders(d, label))
    if b'SLCT' in d: out.extend(slct_loose(d, label))   # Monolith SLCTs outside an HCPS (Xenoblade Chronicles 3's main)

def group(label):
    """source group (second half of the package file name)"""
    if label.startswith('main'): return 'main'
    for k, g in GROUPS:   # the profile's shader_groups, first match wins
        if k in label: return g
    return 'other'

def ps_inputs(code):
    """Generic attributes a pixel shader reads: SPH words 6–13 are the input map, 8 bits for each of the 32 attributes (Ryujinx ShaderHeader.ImapTypes), non-zero = read; the translated MSL inputs are exactly user(locn<attribute>)"""
    return {i for i in range(32) if struct.unpack_from('<I', code, 0x30 + 4 * (6 + (i >> 2)))[0] >> ((i & 3) * 8) & 0xff}

SINGLE_STAGE = ('#D3@', '#TTDAT@', '#GLSLC@', '#TFXO@', '#ZLIB@', '#UE', '#MTSPK@', '#MGFX@', '#NLG', '#PGSO', '#SIZED', '#RAW@', '#OCT@', '#SHDR#', '#PHYRE@')   # sources whose every shader is a program of one stage: GLSLC outputs, Unreal's shader records, MT Framework's shader package (BNSH variations, Unity programs, MSHD and SDF pair theirs);
# MonoGame's effects, whose passes may name no vertex shader and keep the one bound (Celeste: 10 of its 13 effects draw through SpriteBatch's vertex shader, which is in main); Next Level Games'
# archives (Luigi's Mansion 3 makes 5,317 programs of one stage each at boot); PlatinumGames' shader objects (Bayonetta 3: one stage each, pg_shader); and control sections loose in main
# (Advance Wars 1+2: Re-Boot Camp's Bink shaders, raw_shaders), which no file pairs
def separable_pairs(keys):
    """Single-stage programs (13 Sentinels: each GLSLC output becomes a program with one stage, and BindProgram's stage bits combine vertex and pixel programs per draw; Unreal combines its shaders per draw
    from the pipeline state) have their real pairs only at draw time. vs_pad uses only the union of the locations the paired pixel shaders read, so every single-stage vertex shader is paired with
    a "cover": the fewest pixel shaders whose read locations together equal those of all pixel shaders (greedy, ties go to the smaller key); padded that way, a vertex shader links with any pixel shader.
    All pairs would be 376 × 375 rows; the cover needs a few rows × 376. No single-stage vertex shader, no cover"""
    single = [v for v in keys if keys[v][1] == 'vs' and any(s in keys[v][0] for s in SINGLE_STAGE) and '#var' not in keys[v][0] and '#UE3@' not in keys[v][0]]   # '#var': a GLSLC output of several stages (glslc_program)
    if not single: return set(), []
    ins = {k: ps_inputs(v[3]) for k, v in keys.items() if v[1] == 'ps'}
    left, cover = set().union(*ins.values()) if ins else set(), []
    while left:
        k = min(ins, key=lambda k: (-len(ins[k] & left), k)); cover.append(k); left -= ins[k]
    return {(v, p) for v in single for p in cover}, cover

SMASH_ARC = struct.pack('<Q', 0xABCDEF9876543210)   # smash_arc.MAGIC (scan_file reads only the first bytes, without importing the reader)
HEAPS_CACHE = 'shaders.cache.nx'

def heaps_pak_files(f):
    """The files of a Heaps PAK archive, open at +0 → [(path, offset in the archive, size)], or None when it is not one (other engines' .pak files share the magic's first bytes).
    'PAK', a version byte, i32 header size (it counts these bytes, and the file data starts there), i32 data size; version 1 then holds a 64-character hash. The root entry follows, then 'DATA'.
    An entry: u8 name length, name, u8 flags; a folder (bit 0) has i32 child count and its children, a file has its position in the data (f64 with bit 1, else i32), i32 size, i32 checksum"""
    head = f.read(12)
    if len(head) < 12 or head[:3] != b'PAK' or head[3] > 1: return None
    size, _dsize = struct.unpack_from('<ii', head, 4)   # signed data size is only a hint; wide offsets can exceed it
    if not 12 < size <= 1 << 28: return None
    f.seek(0, os.SEEK_END); end = f.tell(); f.seek(12)
    if size > end: return None
    h = f.read(size - 12); out = []
    if len(h) != size - 12: return None
    def entry(p, path):
        n = h[p]; name = h[p + 1:p + 1 + n].decode('utf-8'); fl = h[p + 1 + n]; p += n + 2
        if fl & ~3: raise ValueError('unknown entry flags')
        path = f'{path}/{name}' if name else path
        if fl & 1:
            cnt, = struct.unpack_from('<i', h, p); p += 4
            if not 0 <= cnt <= len(h): raise ValueError('invalid child count')
            for _ in range(cnt): p = entry(p, path)
            return p
        pos = struct.unpack_from('<d', h, p)[0] if fl & 2 else struct.unpack_from('<i', h, p)[0]; p += 8 if fl & 2 else 4
        n, _ = struct.unpack_from('<iI', h, p)
        offset = int(pos)   # rejects NaN/infinity before seeking
        if offset != pos or offset < 0 or n < 0 or size + offset + n > end: raise ValueError('invalid file range')
        out.append((path, size + offset, n))
        return p + 8
    try: header_end = entry(64 if head[3] else 0, '')
    except (IndexError, struct.error, ValueError, OverflowError, RecursionError): return None
    return out if h[header_end:header_end + 4] == b'DATA' else None

def heaps_shaders(d, label):
    """Heaps' hxsl.CacheFile for the Switch (Dead Cells' shaders.cache.nx): a table of programs, then each stage's GLSL; a GLSL that was compiled ends with a comment holding the base64 of its
    GLSLC output, //BIN=<base64>#. Dead Cells: 1,222 of its 1,271 sources have one, the others are vertex shaders the outputs already hold, since an output is the whole program"""
    found = []
    for m in re.finditer(rb'//BIN=([^#\r\n]*)(#|[\r\n]|$)', d):
        if m[2] != b'#': red(f'{label}@{m.start():#x}: unterminated //BIN= comment')
        try: raw = base64.b64decode(m[1], validate=True)
        except ValueError: red(f'{label}@{m.start():#x}: invalid base64 in //BIN= comment')
        found += glslc_shaders(raw, f'{label}@{m.start():#x}')
    if not found: red(f'{label}: no GLSLC output in //BIN= comments')
    return found

UE_TAG = {'SV': 'vs', 'SH': 'hs', 'SD': 'ds', 'SG': 'gs', 'SP': 'ps', 'SC': 'cs'}
def main_imports(img):   # the names main imports (its dynamic symbols)
    sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../tools')); import nso_syms
    return {s for s, defined, _ in nso_syms.dynsyms(img) if not defined}

def glslc_module(exefs):   # a module of the profile's that defines glslcCompile, beside main in its ExeFS (profile_guess.py build_sources); None: main's import is never bound
    sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '../../tools')); import nso_syms
    for m in GAME.words('modules', 'main'):
        p = os.path.join(exefs, m)
        if m != 'main' and os.path.exists(p) and any(s == 'glslcCompile' and defined for s, defined, _ in nso_syms.dynsyms(nso_image(p))): return m
    return None

def ue_shaders(d, label, version=2):
    """An Unreal Engine shader code archive with every shader decoded (Octopath Traveler 0: the two .ushaderbytecode files of its pak, whose shaders are Oodle-compressed; the NSP script decodes them
    on the Mac with the game's own Oodle, uepak.py): each shader is an LSLG record holding one stage's code area and control section (uepak.lslg); the stage is the record's tag (SV vertex,
    SP pixel, SC compute), checked against the archive entry's frequency. The engine combines vertex and pixel shaders per draw, so they are paired as single-stage programs (separable_pairs)"""
    def decoded_v2():
        a = uepak.archive(d)
        for i, (off, size, raw, fr) in enumerate(a['shaders']):
            if size != raw: red(f'{label}: shader {i} is still compressed (an archive the NSP script has not decoded)')
            yield d[a['code'] + off:a['code'] + off + size], fr
    out = []
    records = uepak.archive_v1_shaders(d) if version == 1 else decoded_v2()
    for i, (record, fr) in enumerate(records):
        rec = uepak.lslg(record)
        if not rec: red(f'{label}: shader {i} is not an LSLG record')
        tag, ctl, code = rec; st = UE_TAG.get(tag)
        if not st or uepak.FREQ.get(fr) != st: red(f'{label}: shader {i} has tag {tag} but frequency {fr}')
        why = check(label, st, ctl, code)
        if why: red(f'{label}: shader {i} ({st}): {why}')
        out.append((f'{label}#UE{i}', st, ctl, code))
    return out

def var_pairs(found):
    """(vertex key, pixel key) within the same BNSH variation"""
    var = collections.defaultdict(dict)
    for where, st, ctl, code in found:
        if '#var' in where: var[where][st] = skey(ctl, code)
    return {(v['vs'], v['ps']) for v in var.values() if 'vs' in v and 'ps' in v}

TGP0 = b'TGP0'
def tgp0_members(path):
    """Sakuna TGP0 archive (.arc) → (name, bytes) per .nhshd member; other members are not decoded. Header: 'TGP0', u16 3, u16 2, u32 count (+8), u32 total size (+12), then count × 0x70 bytes
    {0x60 NUL-padded path, u32 offset, u32 size, u32 flag, u32 0}, then ONE LZ4 block holding every member back to back (offset and size index the decompressed stream)."""
    import lz4.block
    with open(path, 'rb') as f:
        n, total = struct.unpack('<II', f.read(16)[8:16])
        tab = f.read(n * 0x70)
        ents = [(tab[i * 0x70:i * 0x70 + 0x60].split(b'\0')[0].decode('utf-8', 'replace'), *struct.unpack_from('<II', tab, i * 0x70 + 0x60)) for i in range(n)]
        if not any(e[0].lower().endswith('.nhshd') for e in ents): return
        data = lz4.block.decompress(f.read(), uncompressed_size=total)
    for nm, off, sz in ents:
        if nm.lower().endswith('.nhshd'): yield nm, data[off:off + sz]

def nhshd_shaders(d, label):
    """Sakuna .nhshd: control sections (0x98761234, length u32 at +0x20) each followed by its code area (length u32 at +0x704); a file holds one vertex stage, an optional geometry stage and N pixel variations,
    so every pixel stage is paired with the file's vertex stage (same '#var' label)."""
    out = []; c = d.find(CTL_MAGIC)
    while c >= 0:
        if c % 4 == 0 and c + 0x708 <= len(d):
            nctl, ncode = struct.unpack_from('<II', d, c + 0x20)[0], struct.unpack_from('<I', d, c + 0x704)[0]
            ctl, code = d[c:c + nctl], d[c + nctl:c + nctl + ncode]
            st = glslc_stage(ctl, code)
            if st is None: red(f'{label}@{c:#x}: stage not recognised')
            elif (why := check(label, st, ctl, code)): red(f'{label}@{c:#x} ({st}): {why}')
            else: out.append((f'{label}#NHSHD@{c:#x}', st, ctl, code))
        c = d.find(CTL_MAGIC, c + 4)
    vs = [o for o in out if o[1] == 'vs']
    res = []
    for w, st, ctl, code in out:
        if st == 'ps' and vs: res += [(f'{w}#var', 'vs') + vs[0][2:], (f'{w}#var', 'ps', ctl, code)]
        elif st != 'vs': res.append((f'{w}#var', st, ctl, code))
    return res or out

BND2 = b'bnd2'
IGA = b'IGA\x1a\x0d\0\0\0'   # an Alchemy IGA archive of version 13 starts with it (seedds nxnative dm/gfx/tools/iga.py MAGIC)
def iga_members(d, label):
    """Alchemy IGA archive (version 13, Crash Team Racing Nitro-Fueled) → (name, bytes) per member. d: the file (a mmap: update.pak is 4 GB).
    Header: +0xc member count, +0x10 sector size, +0x1c / +0x20 large / medium block table lengths, +0x28 name table offset, +0x30 its size (u32 each). Then at 0x38 one u32 hash per member,
    then 16-byte entries {offset, ordinal, length, mode}, then the block tables (large u32, medium u16, small u8): the table follows the member length (up to 0x7f sectors small, up to 0x7fff medium).
    mode 0xffffffff: stored at offset; otherwise its low 28 bits index the member's first block, one block per 0x8000 bytes; a block value with the table's top bit set is an LZMA1 chunk at
    offset + (value & mask) × sector (u32 packed size, 5 property bytes, raw stream), else 0x8000 stored bytes there."""
    import lzma
    ver, n, ss = struct.unpack_from('<I', d, 4)[0], struct.unpack_from('<I', d, 0xc)[0], struct.unpack_from('<I', d, 0x10)[0]
    if ver != 13: red(f'{label}: IGA version {ver}, only 13 is known')
    nlarge, nmed = struct.unpack_from('<II', d, 0x1c)
    nto, ntsz = struct.unpack_from('<I', d, 0x28)[0], struct.unpack_from('<I', d, 0x30)[0]
    nt = d[nto:nto + ntsz]
    e0 = 0x38 + n * 4; lt = e0 + n * 16; mt = lt + nlarge * 4; st = mt + nmed * 2
    for i in range(n):
        nm = nt[struct.unpack_from('<I', nt, i * 4)[0]:].split(b'\0', 1)[0].decode('utf-8', 'replace')
        off, _, ln, mode = struct.unpack_from('<4I', d, e0 + i * 16)
        if mode == 0xffffffff: yield nm, bytes(d[off:off + ln]); continue
        if mode >> 28 not in (0, 2): red(f'{label}/{nm}: IGA compression {mode >> 28}, only LZMA (2) is known')
        bi, out = mode & 0xfffffff, bytearray()
        for j in range((ln + 0x7fff) // 0x8000):
            if ln <= 0x7f * ss: v, flag, mask = d[st + bi + j], 0x80, 0x7f
            elif ln <= 0x7fff * ss: v, flag, mask = struct.unpack_from('<H', d, mt + (bi + j) * 2)[0], 0x8000, 0x7fff
            else: v, flag, mask = struct.unpack_from('<I', d, lt + (bi + j) * 4)[0], 0x80000000, 0x7fffffff
            p, want = off + (v & mask) * ss, min(0x8000, ln - j * 0x8000)
            if v & flag:
                cs, props = struct.unpack_from('<I', d, p)[0], d[p + 4:p + 9]
                r = props[0] // 9
                dec = lzma.LZMADecompressor(lzma.FORMAT_RAW, filters=[{'id': lzma.FILTER_LZMA1, 'lc': props[0] % 9, 'lp': r % 5, 'pb': r // 5, 'dict_size': struct.unpack_from('<I', props, 1)[0]}])
                out += dec.decompress(bytes(d[p + 9:p + 9 + cs]), want)[:want]
            else: out += d[p:p + want]
        if len(out) != ln: red(f'{label}/{nm}: IGA member is {len(out)} bytes, the entry says {ln}')
        yield nm, bytes(out)
OCTZIP = b'PK\x05\x06'   # an Octane zip starts with its end-of-central-directory record (octane_members)

def octane_members(d, label):
    """(name, data) of each member of an Octane zip (Toy Story 3 Complete Edition's 1,903 RomFS .zip files): the end-of-central-directory record is at +0 (+0xa entry count, +0x10 central
    directory offset), then the central directory, then local headers with raw deflate data; CRCs are 0, so zipfile cannot open them. Members are stored (0) or deflate (8, all 54,143 seen)"""
    n, cd = struct.unpack_from('<H', d, 0xa)[0], struct.unpack_from('<I', d, 0x10)[0]
    for _ in range(n):
        if d[cd:cd + 4] != b'PK\x01\x02': red(f'{label}: Octane zip central directory entry @{cd:#x} has no signature')
        meth, csz, usz, fnl, exl, cml = struct.unpack_from('<H8xII3H', d, cd + 10); lho = struct.unpack_from('<I', d, cd + 42)[0]
        name = d[cd + 46:cd + 46 + fnl].decode('utf-8', 'replace'); cd += 46 + fnl + exl + cml
        if d[lho:lho + 4] != b'PK\x03\x04': red(f'{label}/{name}: Octane zip local header @{lho:#x} has no signature')
        at = lho + 30 + sum(struct.unpack_from('<2H', d, lho + 26)); raw = d[at:at + csz]
        if meth not in (0, 8): red(f'{label}/{name}: Octane zip method {meth}')
        yield name, raw if meth == 0 else zlib.decompress(raw, -15, usz or 65536)

def octane_shaders(d, label):
    """The NVN stages of an Octane .tfx effect: past the PC build's D3D9 bytecode, each stage is its code area (0x12345678 header, length = control +0x704) immediately followed by its control
    section (Toy Story 3 Complete Edition: 7,201 stages in 1,405 files of assets/effects/fx_new.zip, 3,070 distinct keys, every one laid out so). The vertex and pixel stages of a pass are combined
    per draw by the effect's technique, so each is a program of one stage (SINGLE_STAGE)"""
    out, c = [], d.find(CTL_MAGIC)
    while c >= 0:
        n = struct.unpack_from('<I', d, c + 0x704)[0] if c + 0x708 <= len(d) else 0
        nctl = struct.unpack_from('<I', d, c + 0x20)[0] if c + 0x24 <= len(d) else 0
        code, ctl = d[c - n:c] if 0 < n <= c else b'', d[c:c + nctl]
        st = glslc_stage(ctl, code) if code[:4] in (GFX_MAGIC, CS_MAGIC) else None
        why = check(label, st, ctl, code) if st else 'no code area right before it'
        if why: red(f'{label} Octane control section @{c:#x}: {why}')
        out.append((f'{label}#OCT@{c:#x}', st, ctl, code))
        c = d.find(CTL_MAGIC, c + nctl)
    return out

def field(d, fmt, at, where):
    """struct.unpack_from(fmt, d, at) of a field a header or table points at: red() naming where and the offset when it is not inside d (a damaged or cut file)"""
    if not 0 <= at <= len(d) - struct.calcsize(fmt): red(f'{where}: {struct.calcsize(fmt):#x} bytes at {at:#x} lie outside the {len(d):#x} bytes there are')
    return struct.unpack_from(fmt, d, at)

def span(d, at, n, where):
    """d[at:at + n], or red() naming where when the range is not inside d (a slice would silently come out short)"""
    if not (0 <= at and 0 <= n <= len(d) - at): red(f'{where}: {n:#x} bytes at {at:#x} lie outside the {len(d):#x} bytes there are')
    return d[at:at + n]

# UE3 record framing adapted from seedds/nxnative, commit 56d340099b650be2fb9e00a504321cd4b217e728.
# Copyright (c) 2026 seedds
#
# Permission is hereby granted, free of charge, to any person obtaining a copy
# of this software and associated documentation files (the "Software"), to deal
# in the Software without restriction, including without limitation the rights
# to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
# copies of the Software, and to permit persons to whom the Software is
# furnished to do so, subject to the following conditions:
#
# The above copyright notice and this permission notice shall be included in all
# copies or substantial portions of the Software.
#
# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
# IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
# FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
# AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
# LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
# OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
# SOFTWARE.
def ue3_shaders(d, label):
    """Read control-first UE3 shader records from an already decoded package."""
    out = []
    end = 0
    for m in re.finditer(re.escape(CTL_MAGIC), d):
        c = m.start()
        if c < end or c < 16 or c + 0x708 > len(d): continue
        nc, nk, zero, repeat = struct.unpack_from('<IIII', d, c - 16)
        own, ncode = struct.unpack_from('<I', d, c + 0x20)[0], struct.unpack_from('<I', d, c + 0x704)[0]
        a = c + nc
        if zero or nc != repeat or not 0x760 <= own <= nc or nk != ncode or not nk or a + nk > len(d): continue
        ctl, code = d[c:a], d[a:a + nk]
        st = glslc_stage(ctl, code)
        why = check(label, st, ctl, code) if st else 'no stage in the code area header'
        if why: red(f'{label}: shader record at {c:#x} ({st}): {why}')
        out.append((f'{label}#UE3@{c:x}', st, ctl, code))
        end = a + nk
    return out

def bnd2_v2_resources(d, label):
    """Burnout Paradise's Bundle 2 (version 2): the resources bnd2_resources returns: → [(resource ID, type, block, data)].
    Header: +0x04 version, +0x08 platform, +0x10 entry count, +0x14 entry table offset, +0x18/+0x1C/+0x20 the three blocks' data offsets (block 1: graphics memory).
    An entry is 0x40 bytes: +0x00 resource ID u64, +0x10 three uncompressed sizes, +0x1C three sizes on disk (each with the alignment in the top nibble), +0x28 three
    offsets from that block's data offset, +0x38 type ID (0x12 a shader, 0x32 its program, in the game's own numbering). A block is zlib or raw and nothing in the header
    says which: the shader and AI bundles zlib their blocks (stored < expected; AI.DAT keeps its one resource in block 0, 0x367e60 bytes, 0x1b14a8 on disk; SHADERS.BNDL
    keeps its 242 shaders' GLSLC outputs in block 1, its first, resource 00433b5e, 0x9f00 bytes at 0), the track bundles store every block uncompressed (stored ==
    expected) — and a raw block's first two bytes can still look like a zlib header, so the inflate and its size decide"""
    import zlib
    cnt, eoff, *datoff = field(d, '<5I', 0x10, f'{label}: bnd2 header')
    table_end = eoff + cnt * 0x40
    if eoff < 0x30 or table_end > len(d) or any(x > len(d) for x in datoff):
        red(f'{label}: bnd2 version 2 with {cnt} entries at {eoff:#x} and blocks at {", ".join(map(hex, datoff))} is not a layout this reader knows')
    out = []
    for i in range(cnt):
        e = eoff + i * 0x40
        rid, = struct.unpack_from('<Q', d, e); typ, = struct.unpack_from('<I', d, e + 0x38)
        unpacked = struct.unpack_from('<3I', d, e + 0x10)
        sizes = struct.unpack_from('<3I', d, e + 0x1C); offs = struct.unpack_from('<3I', d, e + 0x28)
        for k in range(3):
            n = sizes[k] & 0x0FFFFFFF; expected = unpacked[k] & 0x0FFFFFFF
            where = f'{label}: bnd2 resource {rid:016x} block {k}'
            if not n:
                if expected: red(f'{where}: declares {expected} bytes and has none stored')
                continue
            start = datoff[k] + offs[k]
            if start < table_end: red(f'{where}: its data at {start:#x} starts inside the resource table')
            raw = span(d, start, n, where)
            # the stream's own header says zlib: CMF 0x78 (deflate, 32 KB window) and a FLG that makes CMF * 256 + FLG a multiple of 31 (78 01, 78 5e, 78 9c, 78 da).
            # That is no proof, though: a raw block can start with those two bytes by chance. Track bundles store every block uncompressed (stored == expected), the
            # shader and AI bundles zlib theirs (stored < expected), so inflate when the header says zlib — and on a failed inflate or a wrong size, the stored bytes
            # are the data when stored == expected
            if len(raw) >= 2 and raw[0] == 0x78 and (raw[0] << 8 | raw[1]) % 31 == 0:
                dec = zlib.decompressobj()
                try:
                    zraw = dec.decompress(raw, expected + 1)
                    if dec.eof and len(zraw) == expected: raw = zraw
                    elif n != expected: red(f'{where}: incomplete zlib stream or decompressed size differs from declared size {expected}')
                except zlib.error as e:
                    if n != expected: red(f'{where}: damaged zlib stream ({e})')
            elif len(raw) != expected: red(f'{where}: stored size differs from declared size {expected}')
            out.append((rid, typ, k, raw))
    return out

def bnd2_resources(d, label):
    """The resources of a Criterion Bundle 2 ('bnd2', Burnout Paradise's format; version 3 in Need for Speed: Hot Pursuit Remastered): → [(resource ID, type, block, data)].
    Version 2 (Burnout Paradise) has another layout: bnd2_v2_resources.
    Header: +0x04 version, +0x08 platform, +0x10 entry count, +0x14 entry table offset, +0x18 four block data offsets (u32), +0x28 flags (bit 0: resources zlib-compressed).
    An entry is 0x50 bytes: +0x00 resource ID u64, +0x08 import hash u64, +0x10 four uncompressed sizes, +0x20 four sizes on disk (each with the alignment in the top
    nibble), +0x30 four offsets (from that block's data offset), +0x40 import offset, +0x44 type ID, +0x48 import count u16, flags u8, stream index u8.
    A resource has up to four blocks (0: main memory, 1: graphics memory). Hot Pursuit Remastered's SHADERS.BNDL keeps one whole GLSLC output in block 1 of each type 0x8 resource (2,112)"""
    import zlib
    if field(d, '<I', 4, f'{label}: bnd2 version')[0] == 2: return bnd2_v2_resources(d, label)
    ver, _, _, cnt, eoff, *datoff, flags = field(d, '<10I', 4, f'{label}: bnd2 header')
    table_end = eoff + cnt * 0x50
    if ver not in (2, 3) or eoff < 0x30 or table_end > len(d): red(f'{label}: bnd2 version {ver} with {cnt} entries at {eoff:#x} is not a layout this reader knows')
    out = []
    for i in range(cnt):
        e = eoff + i * 0x50
        rid, = struct.unpack_from('<Q', d, e); typ, = struct.unpack_from('<I', d, e + 0x44)
        unpacked = struct.unpack_from('<4I', d, e + 0x10)
        sizes = struct.unpack_from('<4I', d, e + 0x20); offs = struct.unpack_from('<4I', d, e + 0x30)
        for k in range(4):
            n = sizes[k] & 0x0FFFFFFF; expected = unpacked[k] & 0x0FFFFFFF
            where = f'{label}: bnd2 resource {rid:016x} block {k}'
            if not n:
                if expected: red(f'{where}: declares {expected} bytes and has none stored')
                continue
            start = datoff[k] + offs[k]
            if start < table_end: red(f'{where}: its data at {start:#x} starts inside the resource table')
            raw = span(d, start, n, where)
            if flags & 1:
                dec = zlib.decompressobj()
                try: raw = dec.decompress(raw, expected + 1)
                except zlib.error as e: red(f'{where}: damaged zlib stream ({e})')
                if not dec.eof or len(raw) != expected: red(f'{where}: incomplete zlib stream or decompressed size differs from declared size {expected}')
            elif len(raw) != expected: red(f'{where}: stored size differs from declared size {expected}')
            out.append((rid, typ, k, raw))
    return out

def bnd2_shaders(d, label):
    """GLSLC outputs in the resources of a Criterion Bundle 2 (bnd2_resources), each resource block scanned with glslc_shaders. Bundles without shaders (tracks, vehicles, UI) cost one
    inflate of each resource; the outputs' magic decides, not the resource type, whose numbering is per game"""
    found = []
    for rid, typ, k, r in bnd2_resources(d, label):
        if b'\x91\x68\x86\x19' in r: found += glslc_shaders(r, f'{label}/{rid:016x}.{typ:x}.{k}', need=False)
    return found

NX_SHADER_STAGES = {b'NXVS': 'vs', b'NXFS': 'ps', b'NXCS': 'cs'}


def nx_shader_sections(data):
    """Read the sections named in a Media.Vision shader record."""
    magic, size, _, control_at, control_span, code_at, code_len = struct.unpack_from('<4s6I', data)
    stage = NX_SHADER_STAGES.get(magic)
    if not stage or size != len(data) or not 28 <= control_at <= control_at + control_span <= code_at <= code_at + code_len <= size:
        raise ValueError('invalid shader header')
    if control_span < 0x708:
        raise ValueError('truncated NVN control section')
    control_len = struct.unpack_from('<I', data, control_at + 0x20)[0]
    if not 0x760 <= control_len <= control_span:
        raise ValueError('invalid NVN control section length')
    ctl = data[control_at:control_at + control_len]
    code = data[code_at:code_at + code_len]
    if glslc_stage(ctl, code) != stage or check('NX shader', stage, ctl, code):
        raise ValueError('inconsistent NVN shader sections')
    return stage, ctl, code


TFXO = b'.tfxo file\0'

# Migrated from seedds nxnative: its shader_split.py reads the .tfxo library in main for every game (tfxo_streams, tfxo_shaders); this reader also takes other NVN streams.
def tt_archives(romfs):
    """The TT Games archives (.DATNX, .pkdswitch) of a RomFS, relative paths: their shaders come from dm/tools/tt_dat (tt_shaders)"""
    return sorted(os.path.relpath(os.path.join(r, f), romfs).replace(os.sep, '/') for r, _, fs in os.walk(romfs) for f in fs if f.upper().endswith(('.DATNX', '.PKDSWITCH')))

def tt_shaders(d, label):
    """The NVN shaders of a TT Games archive (.DATNX: LEGO Harry Potter Collection), written by dm/tools/tt_dat (the archives' entries are LZHAM-compressed, so the RomFS scan sees none):
    control sections each followed right away by its code area, once each. TT's engine sets a vertex and a pixel shader per material, so each is a program of one stage (SINGLE_STAGE)"""
    out = []; a = 0
    while a < len(d):
        nctl = struct.unpack_from('<I', d, a + 0x20)[0] if a + 0x708 <= len(d) else 0
        if d[a:a + 4] != CTL_MAGIC or not 0x760 <= nctl <= 0x880: red(f'{label}: no control section at {a:#x}')
        ctl = d[a:a + nctl]; ncode = struct.unpack_from('<I', d, a + 0x704)[0]; code = d[a + nctl:a + nctl + ncode]
        st = glslc_stage(ctl, code); why = check(label, st, ctl, code) if st else 'no stage in the code area header'
        if why: red(f'{label} @{a:#x}: {why}')
        out.append((f'{label}#TTDAT@{a:#x}', st, ctl, code)); a += nctl + ncode
    return out

def zlib_shaders(d, label):
    """Shaders in the zlib streams of main, whatever holds them: every stream is found by its zlib header (0x78 and a second byte that makes the u16 a multiple of 31) and inflated whole,
    and a stream with the NVN control magic in it is read as control sections each followed right away by its code area (control +0x20 long, control +0x704 the code's length);
    a stream with control sections in some other layout (BNSH, GLSLC outputs) goes to scan_blob and glslc_shaders.
    Pokémon Sword and Shield: a .tfxo effect library, one stream at main+0x1c98ed9 in 1.3.2, 39,541,575 bytes inflated. It starts '.tfxo file', then decimal ASCII fields at 16-byte steps
    (the library's length, the index's length, the count of shaders: 3155), 'hlsl', and a text index of techniques and their stages ('TexUtil_NVN_NX\\n3152\\ntech_…,vs_2D_Tex…'), then the
    shaders. The game hands them to NVN itself at run time, so no file of the RomFS holds them: before this reader the app captured each one on the device (gfx_vk_shader.c vk_shader_missing).
    All 67 shaders captured on the device in Postwick and the first routes are in Sword's library, control section and code area alike. Labels: #TFXO@ for a .tfxo library, #ZLIB@ otherwise"""
    out = []; end = 0; mv = memoryview(d)   # a slice of the bytes would copy all of main once per candidate (Crash Team Racing: 26,394 candidates, 80 MB main)
    for m in re.finditer(rb'\x78[\x01\x5e\x9c\xda]', d):
        o = m.start()
        if o < end or (d[o] << 8 | d[o + 1]) % 31: continue
        z = zlib.decompressobj()
        try:
            x = z.decompress(mv[o:o + 4096]); fed = min(o + 4096, len(d))   # the first 4 KB alone: zlib copies its whole input, and most candidates fail in a few bytes
            if not z.eof: x += z.decompress(mv[o + 4096:]); fed = len(d)
        except zlib.error: continue
        if not z.eof or CTL_MAGIC not in x: continue
        end = fed - len(z.unused_data)   # a stream's own bytes hold no other stream; unused_data is the rest of the last call's input only
        tag = 'TFXO' if x.startswith(TFXO) else 'ZLIB'; got = []; bad = []
        for c in re.finditer(re.escape(CTL_MAGIC), x):
            a = c.start(); nctl = struct.unpack_from('<I', x, a + 0x20)[0] if a + 0x708 <= len(x) else 0
            if not 0x760 <= nctl <= 0x880: continue
            ctl = x[a:a + nctl]; code = x[a + nctl:a + nctl + struct.unpack_from('<I', x, a + 0x704)[0]]
            st = glslc_stage(ctl, code); why = check(label, st, ctl, code) if st else 'no stage in the code area header'
            if why: bad.append((a, why))
            else: got.append((f'{label}#{tag}@{o:#x}#{a:#x}', st, ctl, code))
        if not got:   # control sections, but not each followed by its code area
            n = len(out); lb = f'{label}#{tag}-{o:#x}'; scan_blob(x, lb, out); out += glslc_shaders(x, lb, need=False)   # '-', not '@': not SINGLE_STAGE, a BNSH in it pairs its own
            if len(out) > n: continue
        for a, why in bad: print(f'[RED] {label} {tag}@{o:#x} @{a:#x}: {why}; left out', flush=True)   # not red(): this reader runs on every game's main, and a 4-byte magic may match by chance; a shader left out still makes the tables differ from the profile
        if not got: print(f'[RED] {label} {tag}@{o:#x}: a zlib stream with NVN control sections, none read', flush=True)
        out += got
    return out

def embedded_nx_shaders(image, label):
    """Read the NXVS, NXFS and NXCS records embedded in Digimon Story Time Stranger's main."""
    found = []
    for match in re.finditer(rb'NX(?:VS|FS|CS)', image):
        at = match.start()
        if at & 3 or image[at + 0x40:at + 0x44] != CTL_MAGIC:
            continue
        size, control_at = struct.unpack_from('<I4xI', image, at + 4)
        if control_at != 0x40 or not 0x40 <= size <= len(image) - at:
            continue
        try:
            stage, ctl, code = nx_shader_sections(image[at:at + size])
        except (ValueError, struct.error):
            continue
        found.append((f'{label}#NX@{at:#x}', stage, ctl, code))
    return found


def mvgl_nvn_shaders(path, label):
    """Wide MVGL's NXVS and NXFS members reference NVN control and code sections directly."""
    import mvgl
    with open(path, 'rb') as file:
        layout = mvgl.wide_layout(file)
        if layout is None: return None
        found = []
        try:
            for name, data in mvgl.wide_shaders(file, layout):
                try:
                    stage, ctl, code = nx_shader_sections(data)
                except (ValueError, struct.error) as e:
                    raise ValueError(f'{name}: {e}') from e
                variation, suffix = name.rsplit('_', 1) if '_' in name else (name, '')
                where = f'{label}/{variation}#var' if (stage, suffix) in (('vs', 'vp'), ('ps', 'fp')) else f'{label}/{name}'
                found.append((where, stage, ctl, code))
        except (ValueError, struct.error) as e:
            red(f'{label}: {e}')
        return found


# REDengine 3 shader cache readers (rdhs_shaders, fzlc_shaders) adapted from seedds/nxnative, commit a4c8297936b87d2b4c46b3b01efc35bdb44e44e7
# (PR #2430, "game: add The Witcher 3 and its REDengine shader cache readers"). A file that only resembles a cache is read as a plain file here (fzlc_table_fits, the RDHS footer check).
# Copyright (c) 2026 seedds
#
# Permission is hereby granted, free of charge, to any person obtaining a copy
# of this software and associated documentation files (the "Software"), to deal
# in the Software without restriction, including without limitation the rights
# to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
# copies of the Software, and to permit persons to whom the Software is
# furnished to do so, subject to the following conditions:
#
# The above copyright notice and this permission notice shall be included in all
# copies or substantial portions of the Software.
#
# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
# IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
# FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
# AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
# LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
# OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
# SOFTWARE.
RDHS, FZLC = b'RDHS', b'FZLC'

def rdhs_shaders(path, label):
    """REDengine 3's shader caches (The Witcher 3: Wild Hunt, shadernx.cache in content/content0, content/patch0 and each DLC's content/; 28,491 material shaders in the Complete Edition build, 26,209 records in 9 caches in the US base game 4.04b, 0100E67012924000).
    From +0, records {u64 hash, u8 1, u32 raw length, u32 stored length, then one zstd frame of the stored length}; each frame is one whole GLSLC output. The records end where the index
    (material and technique names with their record hashes) begins: the 16-byte footer is {u64 index offset, 'RDHS', u32 version 3}. The records must end exactly at the index"""
    zstd = zstd_mod(); out = []
    with open(path, 'rb') as f:
        size = f.seek(0, 2); f.seek(size - 16); idx, magic, ver = struct.unpack('<Q4sI', f.read(16))
        if magic != RDHS or ver != 3 or not 0 <= idx <= size - 16: red(f'{label}: footer {magic!r} version {ver}, index {idx:#x}: not a version 3 RDHS shader cache')
        f.seek(0); d = f.read(idx)
    pos = n = 0
    while pos < idx:
        where = f'{label}: record {n} at {pos:#x}'
        if pos + 17 > idx: red(f'{where}: header runs past the index at {idx:#x}')
        flag, raw, stored = struct.unpack_from('<BII', d, pos + 8)
        start, end = pos + 17, pos + 17 + stored
        if flag != 1 or stored < 4 or end > idx or d[start:start + 4] != ZSTD_MAGIC:
            red(f'{where}: flag {flag}, stored {stored}, not a zstd frame inside the records')
        try: blob = zstd.decompress(d[start:end])
        except zstd.ZstdError as e: red(f'{where}: invalid zstd frame ({e})')
        if len(blob) != raw: red(f'{where} decompresses to {len(blob)} bytes, its header says {raw}')
        got = glslc_shaders(blob, f'{label}@{pos:#x}', need=False)
        if not got: red(f'{where} holds no whole GLSLC output')
        out += got; pos = end; n += 1
    return out

def fzlc_table_fits(head, size):   # the header {'FZLC', chunk count, first chunk's offset} of a file that starts with the magic: whether its table fits the file (a file that does not is not this cache)
    if len(head) < 12: return False
    count, at = struct.unpack_from('<II', head, 4)
    return 12 + 12 * count <= at <= size

def fzlc_shaders(path, label):
    """REDengine 3's static shader cache (staticshadernx.cache in content/content0: the 619 engine shaders, lighting, post-processing and all 46 compute shaders; the DLC copies are empty 804-byte
    stubs). Header {'FZLC', u32 chunk count, u32 first chunk's offset}, then per chunk {u32 stored length, u32 raw length, u32 next chunk's offset}; each chunk is one zstd frame of at most 1 MiB.
    The GLSLC outputs run across chunk boundaries, so the chunks are joined before the outputs are read"""
    zstd = zstd_mod()
    with open(path, 'rb') as f: d = f.read()
    count, at = field(d, '<II', 4, label)
    if 12 + 12 * count > at or at > len(d): red(f'{label}: {count} chunks with data at {at:#x} in {len(d)} bytes')
    parts = []
    for i in range(count):
        stored, raw, nxt = struct.unpack_from('<3I', d, 12 + 12 * i)
        where = f'{label}: chunk {i} at {at:#x}'
        if not stored:
            if raw: red(f'{where}: {raw} decoded bytes but no stored data')
            continue
        # a chunk whose stored length equals its raw length is kept uncompressed (the DLC stubs: one 28-byte chunk, next offset 0)
        end = at + stored
        if end > len(d) or i + 1 < count and nxt != end: red(f'{where}: stored {stored}, next {nxt:#x}: inconsistent')
        p = d[at:end]
        if stored != raw:
            if not p.startswith(ZSTD_MAGIC): red(f'{where}: compressed data has no zstd frame header')
            try: p = zstd.decompress(p)
            except zstd.ZstdError as e: red(f'{where}: invalid zstd frame ({e})')
        if len(p) != raw: red(f'{where} decompresses to {len(p)} bytes, its entry says {raw}')
        parts.append(p); at = end
    return glslc_shaders(b''.join(parts), label, need=False)

def scan_file(args):
    """→ (relative path, {key: …}, pairs, extra); extra = this file's Unity type trees, or 'defer' (no type tree, scanned again in the second pass)"""
    path, rel = args[:2]
    stem, ext = os.path.splitext(path)
    if ext in ('.data', '.patch', '.debug', '.nxpc') and os.path.exists(stem + '.dict'): return rel, {}, set(), {}   # read through its Next Level Games index (nlg_shaders)
    with open(path, 'rb') as f: head = f.read(16)
    if head[:4] == b'\xc1\x83\x2a\x9e':
        import ue3
        cache = path.replace(os.sep + 'RomFS' + os.sep, os.sep + 'ue3_shader_cache' + os.sep, 1)
        if cache != path and os.path.isfile(cache):
            stamp = cache.split(os.sep + 'ue3_shader_cache' + os.sep, 1)[0] + os.sep + 'ue3_shader_cache' + os.sep + 'stamp.json'
            if not os.path.isfile(stamp) or json.load(open(stamp, encoding='utf-8')).get('format') != 2: red(f'/{rel}: UE3 package cache is incomplete or stale')
            import mmap
            with open(cache, 'rb') as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as d:
                found = ue3_shaders(d, '/' + rel)
            return rel, uniq_keys(found), var_pairs(found), {}
        try: blocks = ue3.shader_blocks(path)
        except ValueError as e: red(f'/{rel}: {str(e).removeprefix(f"{path}: ")}')
        if blocks is not None: red(f'/{rel}: UE3 shader cache has not been decoded')
    if not (len(args) > 2 and args[2][0] in (UE_LEGACY, UE_IOSTORE)) and ue_modern_pack(path):   # (an inline version 11 pak's jobs go the legacy way: uepak.inline_set) an Unreal modern pak or an IoStore container: its shaders are in the shader code archives (ue_shaders), not in the file — reading it whole finds nothing and fills the device's memory
        print(f'skipped {rel}: {os.path.getsize(path):,} bytes, an Unreal modern pak or an IoStore container (the shaders are in the shader code archives)', flush=True)
        return rel, {}, set(), {}
    found = []; trees = {}
    # The original narrow MDB1 archives (and archives for another console) keep their existing readers.
    if head[:4] == b'MDB1' and path.endswith('.nx64.mvgl') and (members := mvgl_nvn_shaders(path, '/' + rel)) is not None:
        return rel, uniq_keys(members), var_pairs(members), trees
    if len(args) > 2 and args[2][0] == eabig.JOB:   # EA BIG: EASF/chunkzip-wrapped shader archives (eabig.py), selected by their magic without reading the other assets
        try:
            with open(path, 'rb') as f:
                for name, off, n in args[2][1]:
                    f.seek(off)
                    for label, data in eabig.leaves(f.read(n), f'/{rel}/{name}', args[2][2]):
                        scan_blob(data, label, found)
                        found += glslc_shaders(data, label, need=False)
        except (ValueError, zlib.error) as e: red(f'{rel}: EA archive: {e}')
        return rel, uniq_keys(found), var_pairs(found), trees
    if LOOSE_MONO and ext in LOOSE_MONO and not (len(args) > 2):   # a loose Monolith file (.wishp, .wismt, .wismda …): HCPS archives in the file itself or in its xbc1 streams (mono_shaders)
        mono_shaders(open(path, 'rb').read(), '/' + rel, found)
        return rel, uniq_keys(found), var_pairs(found), trees
    if head[:4] == b'LCD1' and (z := lcd1_inflate(path)) is not None:   # a Lancarse LCD1 file: the GLSLC outputs in its zlib stream; a file that only starts with the same 4 bytes goes on below
        found += glslc_shaders(z, '/' + rel, need=False)
        return rel, uniq_keys(found), var_pairs(found), trees
    if head[:8] == FAFULL and (members := falcom_members(path)) is not None:   # a Falcom pack: the GLSLC outputs among its members
        with open(path, 'rb') as f:
            for nm, off, n in members: f.seek(off); found += glslc_shaders(f.read(n), f'/{rel}/{nm}')
        return rel, uniq_keys(found), var_pairs(found), trees
    if head[:4] == NLG_DICT:
        nlg_shaders(path, '/' + rel, found)
        return rel, uniq_keys(found), var_pairs(found), trees
    if head[:8] in (IDRK, PDRK):
        idrk_shaders(path, '/' + rel, found)
        return rel, uniq_keys(found), var_pairs(found), trees
    if len(args) > 2 and head[:8] == ONEPACK:   # a range of Trinity packs (trpfs_jobs)
        trinity_shaders(path, rel, args[2], found)
        return rel, uniq_keys(found), var_pairs(found), trees
    if len(args) > 2 and args[2][0] == LSPK:   # members of a Larian package (lspk_jobs)
        lspk_shaders(path, rel, args[2][1], found)
        return rel, uniq_keys(found), var_pairs(found), trees
    if len(args) > 2 and args[2][0] == MONO_ARD:   # files of a Monolith archive (ard_jobs)
        ard_shaders(path, rel, args[2][1], found)
        return rel, uniq_keys(found), var_pairs(found), trees
    if len(args) > 2 and args[2][0] == UE_IOSTORE:   # chunks of an Unreal 4.26 IoStore container (ue_legacy_jobs)
        ue_iostore_shaders(path, rel, args[2][1], found)
        return rel, uniq_keys(found), var_pairs(found), trees
    if len(args) > 2 and args[2][0] == UE_LEGACY:   # files of a legacy Unreal pak (ue_legacy_jobs)
        ue_legacy_shaders(path, rel, args[2][1], found)
        return rel, uniq_keys(found), var_pairs(found), trees
    if len(args) > 2 and head[:4] == CPK:   # entries of a CRI CPK (cpk_jobs)
        cpk_shaders(path, rel, args[2], found)
        return rel, uniq_keys(found), var_pairs(found), trees
    if len(args) > 2 and head[:4] == PKZL:   # entries of a PlatinumGames PKZ (pkz_jobs)
        pkz_shaders(path, rel, args[2], found)
        return rel, uniq_keys(found), var_pairs(found), trees
    if len(args) > 2 and head[:4] == KPKA:   # entries of an RE Engine PAK (kpka_jobs)
        kpka_shaders(path, rel, args[2], found)
        return rel, uniq_keys(found), var_pairs(found), trees
    if len(args) > 2 and head[:8] == SMASH_ARC:   # files of Super Smash Bros. Ultimate's data.arc (smash_arc_jobs)
        smash_arc_shaders(path, rel, args[2], found)
        return rel, uniq_keys(found), var_pairs(found), trees
    if len(args) > 2 and head[:4] == b'BDF3':   # entries of a FromSoftware dvdbnd archive (bdt_jobs)
        bdt_shaders(path, rel, args[2], found)
        return rel, uniq_keys(found), var_pairs(found), trees
    if len(args) > 2 and args[2][0] == FB_CAS:   # CompiledBytecode resources of a Frostbite cas file (frostbite_jobs)
        frostbite_shaders(path, rel, args[2][1], found)
        return rel, uniq_keys(found), var_pairs(found), trees
    if len(args) > 2 and args[2][0] == D3CPK:   # a sub-block range of a Diablo III package (d3cpk_jobs)
        d3cpk_shaders(path, rel, args[2][1], args[2][2], found)
        return rel, uniq_keys(found), var_pairs(found), trees
    if len(args) > 2:   # a range of LINKDATA entries (linkdata_jobs)
        linkdata_shaders(path, rel, args[2], found)
        return rel, uniq_keys(found), var_pairs(found), trees
    if head[:4] == BND2:   # a Criterion Bundle 2 (Need for Speed: Hot Pursuit Remastered's SHADERS.BNDL): GLSLC outputs in its zlib resources (bnd2_shaders)
        found += bnd2_shaders(open(path, 'rb').read(), '/' + rel)
        return rel, uniq_keys(found), var_pairs(found), trees
    if head[:3] == b'PAK':   # a Heaps PAK archive (Dead Cells): only its shader cache is read, not its 2 GB of other files (heaps_pak_files, heaps_shaders)
        with open(path, 'rb') as f:
            members = heaps_pak_files(f)
            if members is not None:
                for nm, off, n in members:
                    if nm.endswith('/' + HEAPS_CACHE):
                        f.seek(off); found += heaps_shaders(f.read(n), f'/{rel}{nm}')
                return rel, uniq_keys(found), var_pairs(found), trees
    if head[:4] == SPKG or head[:4] == b'\0\0\1\0' and path.endswith('.gz'):   # Three Houses' loose shader packages and chunked zlib files (kt_shaders)
        kt_shaders(open(path, 'rb').read(), '/' + rel, found)
        return rel, uniq_keys(found), var_pairs(found), trees
    if head[:4] == b'\0\0\2\0' and path.endswith('.gz') and (z := kt_gz(open(path, 'rb').read(), 0x20000)) is not None:   # Ultra Kaiju Monster Rancher's chunked zlib files (128 KB chunks): taken only when the whole file parses as one; anything else reads raw as before
        kt_shaders(z, '/' + rel, found)
        return rel, uniq_keys(found), var_pairs(found), trees
    if head[:4] == TGP0:   # a Sakuna TGP0 archive: the .nhshd shaders in its LZ4 stream; keyed on the magic, not the game
        for nm, d in tgp0_members(path): found += nhshd_shaders(d, f'/{rel}/{nm}')
        return rel, uniq_keys(found), var_pairs(found), trees
    if head[:8] == IGA:   # an Alchemy IGA archive (iga_members): the GLSLC outputs in its members; for every game, as seedds nxnative reads them
        import mmap
        with open(path, 'rb') as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as m:
            for nm, d in iga_members(m, '/' + rel):
                if b'\x91\x68\x86\x19' in d: found += glslc_shaders(d, f'/{rel}/{nm}', need=False)
        return rel, uniq_keys(found), var_pairs(found), trees
    if OCTANE and head[:4] == OCTZIP:   # an Octane zip (octane_members): the NVN stages in its .tfx effects (octane_shaders); other members hold no shaders. Only for a profile with shader_octane on
        for nm, m in octane_members(open(path, 'rb').read(), '/' + rel):
            if nm.lower().endswith('.tfx') and CTL_MAGIC in m: found += octane_shaders(m, f'/{rel}/{nm}')
        return rel, uniq_keys(found), var_pairs(found), trees
    if head[:4] == MTARC:   # an MT Framework archive (mtarc_members): its shader package
        mtarc_shaders(open(path, 'rb').read(), '/' + rel, found)
        return rel, uniq_keys(found), var_pairs(found), trees
    if head[:4] == SCNE:   # a Bezel Engine archive (bea_members): each entry scanned as a file of its own (the shaders are BNSH in its .bfsha entries)
        for nm, m in bea_members(open(path, 'rb').read(), '/' + rel): scan_blob(m, f'/{rel}/{nm}', found)
        return rel, uniq_keys(found), var_pairs(found), trees
    if head[:8] == GFPAK:   # a Game Freak archive (gfpak_members): each entry scanned as a file of its own (the shaders are BNSH entries)
        for nm, m in gfpak_members(open(path, 'rb').read(), '/' + rel): scan_blob(m, f'/{rel}{nm}', found)
        return rel, uniq_keys(found), var_pairs(found), trees
    if head[:4] == b'SRYK':   # a Virtuos VBF archive (FFX/X-2)
        import vbf
        with open(path, 'rb') as f:
            for entry in vbf.entries(path):
                # Compiled effects and loose GPU programs; texture and sound members carry no shader programs.
                if '.fx' in entry[0] or '/shaders/' in entry[0] or entry[0].endswith(('.vs.bin', '.ps.bin', '.fs.bin')):
                    found += phyre_shaders(vbf.read(f, entry), f'/{rel}/{entry[0]}')
        return rel, uniq_keys(found), var_pairs(found), trees
    if head[:8] == b'UnityFS\0':   # a UnityFS bundle: mapped, not read, and unpacked one node at a time (unityfs.bundle_nodes); Ori and the Will of the Wisps' 822 MB data_1.unity3d, read and unpacked whole, ran a 6 GB phone out of memory
        import mmap, unityfs
        with open(path, 'rb') as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as d:
            try: unity_shaders(d, '/' + rel, found, trees if not TREES else dict(TREES))
            except unityfs.NoTree: return rel, {}, set(), 'defer'
        return rel, uniq_keys(found), var_pairs(found), trees
    if head[:4] == FZLC and (os.path.basename(rel) == 'staticshadernx.cache' or fzlc_table_fits(head, os.path.getsize(path))):   # REDengine 3's static shader cache (fzlc_shaders); the engine's own filename is read whatever its table says, so a damaged one is named
        found += fzlc_shaders(path, '/' + rel)
        return rel, uniq_keys(found), var_pairs(found), trees
    if head[8:9] == b'\x01' or os.path.basename(rel) == 'shadernx.cache':   # require the footer even under the engine's filename, which also lets us diagnose a damaged first flag
        with open(path, 'rb') as f:
            size = f.seek(0, 2)
            if size >= 16: f.seek(size - 8)
            tail = f.read(4) if size >= 16 else b''
            if size >= 16: f.seek(size - 16); idx, _, ver = struct.unpack('<Q4sI', f.read(16))
        if tail == RDHS and (os.path.basename(rel) == 'shadernx.cache' or (ver == 3 and 0 <= idx <= size - 16)):   # another file that only ends in 'RDHS' is read as a plain file, not stopped on
            found += rdhs_shaders(path, '/' + rel)
            return rel, uniq_keys(found), var_pairs(found), trees
    if head[:4] == ZSTD_MAGIC:   # Paper Mario: The Thousand-Year Door names its zstd files .zst (8,726, its shaders among them)
        d = unzs(path)
    else:
        with open(path, 'rb') as f:
            d = f.read()
    if head[4:5] == b'\x78' and path.endswith('.gz') and (z := gust_gz(d)) is not None: d = z   # Gust's chunked zlib, before the shader prefilter
    if head[:2] == b'\x1f\x8b' and (z := gunzip(d)) is not None: d = z   # a whole-file gzip stream (gunzip), before the shader prefilter
    if head[:4] != ZSTD_MAGIC and head[4:8] in (ZSTD_MAGIC, LZ4_FRAME_MAGIC): d = unsized(d, '/' + rel)   # a size-prefixed frame (unsized): Kirby and the Forgotten Land keeps its BNSH in 7,201 .cmp files; read raw, the split found 121 of its 27,297 shaders
    if d[:4] == b'Yaz0': d = yaz0(d)
    if d[:4] == b'RYHP' or d[8:12] == GFX_MAGIC:   # a loose Phyre effect or GPU program
        found += phyre_shaders(d, '/' + rel)
        return rel, uniq_keys(found), var_pairs(found), trees
    if d[4:8] == CTL_MAGIC and (one := sized_sections(d, '/' + rel)):   # one stage in a file of its own, before the shader prefilter
        found += one
        return rel, uniq_keys(found), var_pairs(found), trees
    if d[:8] == DBX:   # whole-file DrinkBox SHADERS container (also after decompression)
        found += dbx_shaders(d, '/' + rel)
    elif d[:8] == b'UnityFS\0' or (d[8:11] == b'\0\0\0' and __import__('unityfs').is_serialized(d)):
        import unityfs
        try: unity_shaders(d, '/' + rel, found, trees if not TREES else dict(TREES))
        except unityfs.NoTree: return rel, {}, set(), 'defer'
    elif b'BNSH\0\0\0\0' not in d and b'BAHS' not in d and d[:4] not in (b'MSHD', b'GFS0') and not (d[:4] == b'SARC' and b'Yaz0' in d) and b'\x91\x68\x86\x19' not in d and MGFX not in d and NMPL not in d: return rel, {}, set(), {}   # a SARC may hold Yaz0 members
    else:
        scan_blob(d, '/' + rel, found)
        # whole GLSLC outputs in a file no other reader takes (FINAL FANTASY TACTICS - The Ivalice Chronicles: its engine's technique files, resources_nx/…/shader/*.tec, 261 outputs beside
        # main's 49). Metroid Dread's MSHD files hold GLSLC outputs too, which mshd_shaders already reads; no other profile's loose files hold any
        if not found and d[:4] != b'MSHD' and b'\x91\x68\x86\x19' in d: found += glslc_shaders(d, '/' + rel, need=False)
    return rel, uniq_keys(found), var_pairs(found), trees

def uniq_keys(found):
    uniq = {}
    for where, st, ctl, code in found:
        key = skey(ctl, code)
        if key in uniq and uniq[key][1] != st: red(f'key {key} has conflicting stages ({where} / {uniq[key][0]})')
        if key in uniq and not same_shader(uniq[key][2:4], (ctl, code)): red(f'key {key} is the same but the control section or code area differs ({where})')
        uniq.setdefault(key, (where, st, ctl, code))
    return uniq

def nso_image(path):
    import lz4.block
    d = open(path, 'rb').read()
    flags = struct.unpack_from('<I', d, 0xc)[0]; segs = [struct.unpack_from('<III', d, 0x10 + i * 0x10) for i in range(3)]; csz = struct.unpack_from('<III', d, 0x60)
    img = bytearray(segs[2][1] + segs[2][2])
    for i, (fo, mo, sz) in enumerate(segs):
        raw = d[fo:fo + csz[i]]
        img[mo:mo + sz] = lz4.block.decompress(raw, uncompressed_size=sz) if flags >> i & 1 else raw
    return bytes(img)

def romfs_sources(root, prefix=''):
    """Paths to scan, ordered by the same forward-slash labels written to the shader table."""
    paths = (os.path.join(dp, name) for dp, _, files in os.walk(root) for name in files)
    sources = ((path, prefix + os.path.relpath(path, root).replace(os.sep, '/')) for path in paths)
    # Deduplication keeps the first occurrence. Windows' native separator sorts after digits and uppercase letters, while '/' sorts before them (issue #461).
    return sorted(sources, key=lambda source: source[1])

def main():
    romfs_l, main_l, pkg, mapout, factsout = sys.argv[1:6]
    pairsout = sys.argv[6] if len(sys.argv) > 6 else None
    # Several versions (base game + update): the RomFS and main arguments are comma-separated and paired one to one; the output is their union (keys are content hashes, shaders shared by versions appear once).
    # The first version's source column is unchanged; later versions are prefixed with their workspace directory name (e.g. v327680): /v327680/Shader/…, main@v327680. They sort after the first version, so existing rows keep their package indices.
    romfs_v, main_v = romfs_l.split(','), main_l.split(',')
    if len(romfs_v) != len(main_v): red(f'{len(romfs_v)} RomFS and {len(main_v)} main: they must pair one to one')
    files, results, common = [], [], None
    ea_jobs, ea_archives = [], set()
    for i, (romfs, mainnso) in enumerate(zip(romfs_v, main_v)):
        tag = os.path.basename(os.path.dirname(os.path.abspath(romfs))) if i else ''
        version_files = romfs_sources(romfs, tag + '/' if tag else '')
        files += version_files
        img = nso_image(mainnso)
        try: ej, ep = eabig.jobs(version_files, img)
        except ValueError as e: red(f'EA archive: {e}')
        ea_jobs += ej; ea_archives.update(ep)
        if not i:
            import unityfs
            try: common = unityfs.common_strings(img)
            except ValueError: common = None   # not a Unity game
        main_label = 'main' + ('@' + tag if tag else '')
        found = []; scan_blob(img, main_label, found)
        found += gsc_shaders(img, main_label, strict=False)   # Atlus GFD records in main (Persona 5 Royal's built-in shaders, gsc_shaders); none in a main without 'HNSHV002'
        found += glslc_shaders(img, main_label, need=False)
        found += embedded_nx_shaders(img, main_label)
        found += zlib_shaders(img, main_label)
        found += raw_shaders(img, main_label, {c for _, _, c, _ in found})
        bl_path = 'Data/Shaders/Shader.dat'; bl_file = os.path.join(romfs, bl_path)
        if os.path.isfile(bl_file):
            with open(bl_file, 'rb') as f: found += bl_shader_archive(f.read(), img, '/' + (tag + '/' if tag else '') + bl_path)
        # GLSLC outputs the game compiles at run time, captured on the Mac (hle_glslc.c): <version dir>/glslc_capture, or DM_GLSLC_CAPTURE. A game needs them when main holds GLSL sources and
        # calls glslcCompile in a module it loads (Fire Emblem: Three Houses; profile_guess.py shader_sources). Captain Toad: Treasure Tracker imports it with agl's GLSL sources, but no module defines it
        cap = os.environ.get('DM_GLSLC_CAPTURE') or os.path.join(os.path.dirname(os.path.abspath(romfs)), 'glslc_capture')
        names = sorted(f for f in os.listdir(cap) if f.endswith('.glslc')) if os.path.isdir(cap) else []
        if not names and img.count(b'#version ') and 'glslcCompile' in main_imports(img) and glslc_module(os.path.dirname(os.path.abspath(mainnso))):
            print(f'[RED] main holds GLSL sources and imports glslcCompile, but there are no captured GLSLC outputs in {cap}: the shaders the game compiles at run time will have no translation', flush=True)
        for nm in names: found += glslc_shaders(open(os.path.join(cap, nm), 'rb').read(), f'/glslc_capture/{nm}')
        # Unreal Engine shader code archives decoded on the Mac (uepak.py): <version dir>/ue_shaders, or DM_UE_SHADERS; needed when the RomFS has Unreal paks
        ued = os.environ.get('DM_UE_SHADERS') or os.path.join(os.path.dirname(os.path.abspath(romfs)), 'ue_shaders')
        names = sorted(f for f in os.listdir(ued) if f.endswith('.ushaderbytecode')) if os.path.isdir(ued) else []
        if not names and uepak.unreal_paks(romfs, legacy=False): red(f'the RomFS has Unreal paks, but there are no decoded shader code archives in {ued} (the NSP script writes them)')
        for nm in names: found += ue_shaders(open(os.path.join(ued, nm), 'rb').read(), f'/ue_shaders/{nm}')
        # TT Games' archives decoded on the PC (dm/tools/tt_dat): <version dir>/tt_shaders, or DM_TT_SHADERS; needed when the RomFS has .DATNX archives
        ttd = os.environ.get('DM_TT_SHADERS') or os.path.join(os.path.dirname(os.path.abspath(romfs)), 'tt_shaders')
        names = sorted(f for f in os.listdir(ttd) if f.endswith('.ttsh')) if os.path.isdir(ttd) else []
        if not names and tt_archives(romfs):
            if os.path.isfile(os.path.join(ttd, 'failed')):   # an experimental port whose archives tt_dat could not read (decode_tt_shaders): the app captures their shaders on the device
                print(f'[RED] the TT Games archives were not decoded ({open(os.path.join(ttd, "failed"), encoding="utf-8").readline().strip()}): their shaders are left out', flush=True)
            else: red(f'the RomFS has TT Games archives (.DATNX, .pkdswitch), but there are no decoded shaders in {ttd} (the porter writes them with dm/tools/tt_dat)')
        for nm in names: found += tt_shaders(open(os.path.join(ttd, nm), 'rb').read(), f'/tt_shaders/{nm}')
        results.append(('main', {skey(c, k): (w, s, c, k) for w, s, c, k in found}, var_pairs(found), {}))
    # DLC content (DM_SPLIT_AOC: a folder holding each DLC's RomFS as <index>/, the NSP script's aoc/) can bring shaders of its own: Xenoblade Chronicles 3's Future Redeemed keeps its models,
    # maps and effects in an archive of its own (aoc/4/bf3_dlc04.ard). Scanned like a version's RomFS, under aoc/<index>/
    aoc = os.environ.get('DM_SPLIT_AOC')
    if aoc and os.path.isdir(aoc):
        files += romfs_sources(aoc, 'aoc/')
    zdicts = {k: v for r in romfs_v for k, v in zs_dicts(r).items()}   # Tears of the Kingdom's zstd dictionaries (zs_dicts)
    keys = {}
    # First pass: every file; Unity bundles carry type trees, and the Shader trees are collected on the way. Second pass: Unity serialized files without type trees are scanned again with the borrowed trees
    J = int(os.environ.get('J', '8'))
    big = [j for p, r in files for j in (linkdata_jobs(p, r) or [])]   # Three Houses' 6.9 GB DATA1.bin: one job per range of entries, not one read of the whole file
    pak_jobs, paks = kpka_jobs(files)   # Monster Hunter Rise's PAKs: the newest copy of each path, in ranges of entries
    tr_jobs, trp = trpfs_jobs(files)   # Pokémon Legends: Z-A's Trinity packs (data.trpfs and its index data.trpfd), decoded by the game's own Oodle in the Mac host
    ue_jobs, uep = ue_legacy_jobs(files)   # legacy Unreal paks: DRAGON QUEST XI S's decoded by the game's own LZ5 in the Mac host, OCTOPATH TRAVELER's zlib by uepak
    bd_jobs, bdts = bdt_jobs(files)   # Dark Souls Remastered's dvdbnd archives: the entries of each .bdt by its .bhd5 index, in ranges
    arc_jobs, arcs = smash_arc_jobs(files)   # Super Smash Bros. Ultimate's data.arc: its current files, in ranges
    pz_jobs, pkzs = pkz_jobs(files)   # Bayonetta 3's PKZ archives, Oodle Kraken decoded by the game's own decoder in the Mac host
    ar_jobs, ards = ard_jobs(files)   # Xenoblade Chronicles 3's archive (bf3.arh / bf3.ard)
    fb_jobs, fbs = frostbite_jobs(files)   # EA SPORTS FC 27's Frostbite bundles, Oodle Leviathan decoded by the game's own decoder in the Mac host
    d3_jobs, d3s = d3cpk_jobs(files)   # Diablo III's packages (zlib streams, d3cpk.py)
    cp_jobs, cpks = cpk_jobs(files)   # CRI CPK entries, decoded and scanned recursively (PlatinumGames DATs)
    ls_jobs, lspks = lspk_jobs([(p, r) for p, r in files if p not in paks])   # Divinity: Original Sin 2's Larian packages (and their footerless _N parts)
    big += fb_jobs + d3_jobs + cp_jobs + pak_jobs + tr_jobs + ue_jobs + bd_jobs + arc_jobs + pz_jobs + ar_jobs + ls_jobs + ea_jobs
    files = [(p, r) for p, r in files if not linkdata_jobs(p, r) and p not in paks and p not in trp and p not in uep and p not in bdts and p not in arcs and p not in pkzs and p not in ards and p not in cpks and p not in fbs and p not in d3s and p not in lspks and p not in ea_archives]
    with cf.ProcessPoolExecutor(J, initializer=_pool_init, initargs=(common, {}, zdicts)) as ex:
        results += list(ex.map(scan_file, big)) + list(ex.map(scan_file, files, chunksize=16))
    trees, defer = {}, []
    for rel, uniq, pr, extra in results:
        if extra == 'defer': defer.append(rel)
        elif extra: trees.update(extra)
    if defer:
        # a hash no bundle supplied takes the layout unityfs.py has for it (KNOWN_TREES); only here, so files a bundle lends a tree to keep their place in the tables (Ace Attorney's built-ins)
        import unityfs
        for k in unityfs.KNOWN_TREES: trees.setdefault(k, unityfs.known_tree(*k))
        byrel = {r: p for p, r in files}
        with cf.ProcessPoolExecutor(J, initializer=_pool_init, initargs=(common, trees, zdicts)) as ex: again = list(ex.map(scan_file, [(byrel[r], r) for r in defer]))
        for rel, uniq, pr, extra in again:
            if extra == 'defer': red(f'{rel}: Unity serialized file without type trees, and no bundle has a Shader type tree of the same hash to borrow')
        results = [r for r in results if r[3] != 'defer'] + again
    per_src = collections.Counter(); pairs = set()
    for rel, uniq, pr, _ in results:
        pairs |= pr
        for key, v in uniq.items():
            if key in keys:
                if keys[key][1] != v[1]: red(f'key {key} has conflicting stages ({v[0]} / {keys[key][0]})')
                if not same_shader(keys[key][2:4], v[2:4]): red(f'key {key} is the same but the control section or code area differs ({v[0]} / {keys[key][0]})')
                continue
            keys[key] = v; per_src[group(v[0])] += 1
    sp, cover = separable_pairs(keys); pairs |= sp
    if cover: print(f'single-stage programs: {len({v for v, _ in sp}):,} vertex shaders are paired with a cover of {len(cover)} pixel shader(s) ({" ".join(cover)})')
    os.makedirs(pkg, exist_ok=True)
    for f in os.listdir(pkg):
        if f.endswith('.bin'): os.unlink(os.path.join(pkg, f))
    recs = collections.defaultdict(list); rows = []; facts = {}; stat = collections.Counter()
    for key in sorted(keys, key=lambda k: (group(keys[k][0]), keys[k][0], k)):   # the same input gives byte-identical output
        where, st, ctl, code = keys[key]
        name = f'{st}_{group(where)}.bin'
        rec = bytearray(b'BTCDBTCD' + bytes(0x30)); struct.pack_into('<2I', rec, 0x28, len(ctl), len(code)); rec += code + ctl
        if rec.find(CTL_MAGIC) != 0x38 + len(code): red(f'key {key}: the control magic appears in the code area, dmsh_build would split the record wrongly')
        if rec.count(b'BTCDBTCD') != 1: red(f'key {key}: the record separator appears inside the record')
        rows.append((name, len(recs[name]), STAGE_NAME[st], key, where)); recs[name].append(bytes(rec)); stat[st] += 1
        if st == 'cs':
            x, y, z = struct.unpack_from('<3I', ctl, 0x748); sh = struct.unpack_from('<I', ctl, 0x754)[0]
            if not x * y * z: red(f'compute shader {key}: control +0x748 thread group is 0 ({where})')
            facts[key] = {'local': [x, y, z], 'shared': (sh + 15) // 16 * 16}
    for name, rr in recs.items():
        with open(os.path.join(pkg, name), 'wb') as f: f.write(b''.join(rr))
    with open(mapout, 'w', encoding='utf-8') as f:
        kinds = ' / '.join(k for k, hit in (('BNSH / BAHS', any('#BNSH@' in r[4] or '#BAHS@' in r[4] for r in rows)), ('Unity Shader', any('#var' in r[4] and '#BNSH@' not in r[4] and '#MSHD#' not in r[4] and '#SDF#' not in r[4] and '#HCPS@' not in r[4] and '#SLCT@' not in r[4] for r in rows)),
                                            ('MSHD', any('#MSHD#' in r[4] for r in rows)), ('DrinkBox SHADERS', any('#SHDR#' in r[4] for r in rows)), ('GLSLC', any('#GLSLC@' in r[4] for r in rows)), ('RE Engine SDF', any('#SDF#' in r[4] for r in rows)),
                                            ('MT Framework SPK', any('#MTSPK@' in r[4] for r in rows)), ('MonoGame MGFX', any('#MGFX@' in r[4] for r in rows)),
                                            ('PlatinumGames shader objects', any('#PGSO' in r[4] for r in rows)), ('Monolith SLCT', any('#HCPS@' in r[4] or '#SLCT@' in r[4] for r in rows)),
                                            ('Unreal Engine shader code archives', any('#UE' in r[4] for r in rows)), ('Octane effects', any('#OCT@' in r[4] for r in rows))) if hit)
        f.write(f'# kind: evidence  {NOTE} ({kinds} in RomFS + main) → control section + code area keys (dm/gfx/tools/shader_split.py)\n')
        f.write('# column 5 records where each key first appears; this game has no PC version to pair with\n')
        f.write('package\tindex\tstage\tdm_ctl_sha16\tsource\n')
        for r in rows: f.write('\t'.join(map(str, r)) + '\n')
    # Hand-written facts the machine code cannot give (the profile's shader_facts_manual.tsv, same row format) are merged over the generated ones, so the table stays reproducible
    manual = GAME.table('shader_facts_manual.tsv')
    if os.path.exists(manual):
        for ln in open(manual):
            if ln.strip() and not ln.startswith('#'): k, v = ln.rstrip('\n').split('\t', 1); facts[k] = {**facts.get(k, {}), **json.loads(v)}
    with open(factsout, 'w', encoding='utf-8') as f:
        f.write('# Answer table for translation queries (generated by dm/gfx/tools/shader_split.py, do not edit): key <TAB> fact JSON. This game has no PC version to pair with: only the thread group / shared memory of compute shaders (taken from the control section); other queries get the translator defaults\n')
        for k in sorted(facts): f.write(k + '\t' + json.dumps(facts[k], sort_keys=True, separators=(',', ':')) + '\n')
    if pairsout:
        with open(pairsout, 'w', encoding='utf-8') as f:
            f.write('# kind: evidence  vertex / pixel shader pairs within BNSH variations (generated by dm/gfx/tools/shader_split.py, do not edit): vertex key <TAB> pixel key\n')
            for a, b in sorted(pairs): f.write(f'{a}\t{b}\n')
    print(f'shaders: {len(rows)} (' + ', '.join(f'{STAGE_NAME[s]} {n}' for s, n in sorted(stat.items())) + '); sources ' + ', '.join(f'{g} {n}' for g, n in per_src.most_common()) + f'; compute shader answers {len(facts)} rows' + (f'; variation pairs {len(pairs)}' if pairsout else ''))

if __name__ == '__main__': main()
