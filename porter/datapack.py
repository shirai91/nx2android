# The data pack: everything the app reads from its files folder on the device (/sdcard/Android/data/<package>/files, front_android.c), as a folder beside the APK:
#   mods/          the rewritten code modules (patch_nso.py's outputs)
#   RomFS/         the game's files (the packed version's merged RomFS)
#   aoc/<index>/   the DLC the player has
#   sysdata/<title ID>/  system data from the player's firmware dump that the game reads (android.tsv sysdata, porter --firmware; env.txt's DM_SYSDATA)
#   RomFSmods/<n>/ the player's RomFS mods (porter --mod, porter/mods.py), read before the game's RomFS (env.txt's DM_ROMFS_OVERLAY, the first mod's first)
#   shaders.dmsv   the Vulkan shaders (dm/android/tools/shader_vk.py)
#   nintendo_ext.ttf  the button-icon font, the stand-in for the Nintendo extension shared font (dm/tools/make_ext_font.py; env.txt's DM_SHARED_FONT_EXT)
#   standard.ttf   the player's font for the system's shared fonts, with --shared-font (env.txt's DM_SHARED_FONT)
#   env.txt        host switches: the game language, the DLC folder, the profile's env rows, then the port's (--fps60, --mt-replay, --no-menu-button); on the device the installer adds its
#                  DM_ROMFS row after them when the app reads its RomFS from another folder (porter/install.py, --romfs-at): that is a fact of one device, not of the pack
#   settings.txt   the pause menu's first-launch defaults (the profile's setting rows, then the port's: --touch); the installer never replaces the player's own
#   nx2a-data.json what the pack is: the game, the package, the version, the device features the profile requires (android.tsv requires), which the installer checks
# Big trees are hard links into the extraction when the volume allows, so the pack takes no extra space; the pack is rebuilt whole when anything in it changes.
import json, os, shutil, time, zlib
from pathlib import Path

from porter.upstream import settings_registry

MANIFEST = 'nx2a-data.json'
KEEP_ON_DEVICE = ('settings.txt',)          # the player's choices win over the pack's defaults
OWNED = ('mods', 'RomFS', 'aoc', 'sysdata', 'RomFSmods')            # folders the pack owns on the device: files there that the pack lacks are stale (an older version's) and removed
ROMFS = 'RomFS'
ROMFS_MODS = 'RomFSmods'
ROMFS_LIST = 'romfs.lst'                     # the list of the RomFS (porter/romfs_list.py): the installer puts it on the device only with the RomFS on the SD card (--romfs-at sd)
SPLIT_DIR = '.dm-split-'                    # hle_fs.c SPLIT_DIR: on the device, a big RomFS folder's files lie in subfolders of this name, which the host shows as the folder's own files
SPLIT_FROM, SPLIT_FILES = 4096, 1024        # folders of more files than this are split on the device, into subfolders of about this many files


def link_or_copy(src, dst):
    dst.parent.mkdir(parents=True, exist_ok=True)
    try: os.link(src, dst)
    except OSError: shutil.copy2(src, dst)


def link_tree(src, dst):   # (files, bytes)
    n = b = 0
    for root, _, files in os.walk(src):
        for f in files:
            s = Path(root) / f
            link_or_copy(s, dst / s.relative_to(src)); n += 1; b += s.stat().st_size
    return n, b


def files_folder(package): return f'/sdcard/Android/data/{package}/files'


SEEDABLE = ('RomFS', 'aoc')   # parts another port of the same game version on the device can give a new install (porter/install.py seed_from_sibling)


def part_key(d, part):
    """{'files', 'bytes', 'key'} of a pack part (RomFS, aoc): the key is a hash of its paths and sizes. Two packs of one game version have the same key for the same
    files (a RomFS is the game's own, the same in every port of that version; a packed RomFS has other sizes), which lets an install copy the part on the device
    from another port of the game instead of pushing it again. None when the part is not in the pack"""
    import hashlib
    r = Path(d) / part
    if not r.is_dir(): return None
    files = sorted((p.relative_to(r).as_posix(), p.stat().st_size) for p in r.rglob('*') if p.is_file())
    h = hashlib.sha256(''.join(f'{rel}\t{size}\n' for rel, size in files).encode('utf-8')).hexdigest()
    return {'files': len(files), 'bytes': sum(s for _, s in files), 'key': h}


def split_counts(d):
    """{RomFS folder in the pack ('RomFS/Model'): number of split subfolders} for the folders of the pack in d with more than SPLIT_FROM files of their own. {} for a pack
    whose host does not know split folders (its manifest has no 'split')"""
    if not (read_manifest(d) or {}).get('split'): return {}
    base, out = Path(d), {}
    for root, _, files in os.walk(base / ROMFS):
        if len(files) > SPLIT_FROM: out[Path(root).relative_to(base).as_posix()] = min(1 << (len(files) // SPLIT_FILES).bit_length(), 4096)
    return out


def split_path(rel, counts):   # where the pack's file rel lies on the device. By a hash of the name, so files added by an update leave the others where they are while the number of
    # subfolders stays; where it doubles about half of them get a new place (the installer pushes those again and removes the old ones)
    folder, _, name = rel.rpartition('/')
    n = counts.get(folder)
    return f'{folder}/{SPLIT_DIR}{zlib.crc32(name.encode("utf-8")) % n:02x}/{name}' if n else rel


def in_place(rel, counts):   # whether the device's file rel lies where split_path puts the pack's file of its name
    return split_path(unsplit(rel), counts) == rel


def unsplit(rel):   # the pack's path of a file on the device
    folder, _, name = rel.rpartition('/')
    up, _, last = folder.rpartition('/')
    return f'{up}/{name}' if up and last.startswith(SPLIT_DIR) else rel


def romfs_sizes(d):   # {path in the RomFS: size} of the pack in d, '/'-separated as the device lists them (install --romfs-at compares a folder on the device with it)
    r = Path(d) / ROMFS
    return {p.relative_to(r).as_posix(): p.stat().st_size for p in r.rglob('*') if p.is_file()} if r.is_dir() else {}


def build(dst, *, profile, version, display, patched, romfs, shaders, aoc=None, sysdata=None, romfs_mods=(), language='en-US', languages=(), package=None, env=(), settings=None, files=None, profile_h=None, progress=None):
    """Write the pack to dst (replacing it). profile: the AndroidProfile; package: the app's, when not the profile's; env: more env.txt rows, after the profile's; settings: settings.txt values over the profile's;
    languages: supported Switch language codes from the NACP when language is 'system'; files: {name in the pack: source} (fpslock.tsv, the button-icon font);
    romfs_mods: the RomFS roots of the player's mods, the first one read first (porter/mods.py);
    profile_h: sha256 of the game_profile.h the host was built with (porter host). Returns the manifest"""
    package = package or profile.package
    tmp = dst.with_name(dst.name + '.partial')
    if tmp.exists(): shutil.rmtree(tmp)
    tmp.mkdir(parents=True)
    n = b = 0
    for what, src, sub in (('the rewritten modules', patched, 'mods'), ('the RomFS', romfs, 'RomFS'), ('the DLC', aoc, 'aoc'), ('the system data', sysdata, 'sysdata'),
                           *((f'mod {i + 1}\'s RomFS files', m, f'{ROMFS_MODS}/{i}') for i, m in enumerate(romfs_mods))):
        if not src: continue
        if progress: progress(what)
        dn, db = link_tree(src, tmp / sub); n += dn; b += db
    if shaders: link_or_copy(shaders, tmp / 'shaders.dmsv'); n += 1; b += shaders.stat().st_size   # none for an OpenGL ES game
    for name, src in (files or {}).items(): shutil.copyfile(src, tmp / name); n += 1; b += Path(src).stat().st_size
    rows = [f'# Written by nx2android\'s porter for {profile.name} ({profile.id}); KEY=VALUE per line, read by the app at launch',
            f'DM_LANG={language}']
    if language == 'system' and languages:
        rows.append('DM_LANG_SUPPORTED=' + ' '.join(languages))
    if aoc: rows.append(f'DM_AOC_DIR={files_folder(package)}/aoc')
    if sysdata: rows.append(f'DM_SYSDATA={files_folder(package)}/sysdata')
    if romfs_mods: rows.append('DM_ROMFS_OVERLAY=' + ':'.join(f'{files_folder(package)}/{ROMFS_MODS}/{i}' for i in range(len(romfs_mods))))   # (hle_fs.c: the first root that has a file wins)
    rows += profile.env + list(env)
    if bad := settings_registry.check_env(rows, ('profile', 'porter'), 'env.txt '): raise ValueError('; '.join(bad))   # nxnative/dm/settings.tsv
    (tmp / 'env.txt').write_text('\n'.join(rows) + '\n', encoding='utf-8', newline='\n')
    if sets := {**profile.settings, **(settings or {})}: (tmp / 'settings.txt').write_text(''.join(f'{k}={v}\n' for k, v in sets.items()), encoding='utf-8', newline='\n')
    man = dict(title_id=profile.id, name=profile.name, package=package, version=version, display=display, language=language, requires=profile.requires,
               files=n, bytes=b, dlc=sorted(int(p.name) for p in aoc.iterdir() if p.is_dir() and p.name.isdigit()) if aoc else [],
               sysdata=sorted(p.name for p in sysdata.iterdir() if p.is_dir()) if sysdata else [], made=time.strftime('%Y-%m-%d %H:%M:%S'))
    man['split'] = 1   # this pack's host reads split folders (hle_fs.c split_next): the installer may split its big RomFS folders on the device
    if profile_h: man['profile_h'] = profile_h
    if parts := {p: k for p in SEEDABLE if (k := part_key(tmp, p))}: man['parts'] = parts   # the content keys install's seeding compares
    (tmp / MANIFEST).write_text(json.dumps(man, indent=2), encoding='utf-8')
    if dst.exists(): shutil.rmtree(dst)
    for i in range(20):   # Windows: a folder just removed can stay delete-pending while another process (an indexer, a virus scan) holds it, and the rename is refused meanwhile
        try: tmp.rename(dst); break
        except PermissionError:
            if i == 19: raise
            time.sleep(0.5)
    return man


def read_manifest(d):
    try: return json.loads((Path(d) / MANIFEST).read_text(encoding='utf-8'))
    except (OSError, ValueError): return None
