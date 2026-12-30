# The port: a game folder (NSP / XCI, or NSZ / XCZ: porter.dumps) + prod.keys + the game's profile → <App>.apk and <App>-data/ (docs/ARCHITECTURE.md "The port").
# The steps every platform shares are upstream's (porter.upstream.nsp: scan, extraction, the shader split, stage reuse, progress); the Android ones are here:
# the rewrite for DM_TARGET=android, the Vulkan shader bundle, the host built with the player's NDK, the APK, the data pack and the install.
# Work files go where upstream's NSP script puts them, <game folder>/<title ID>_build/ (extract/, aoc/, shader/, logs/ are shared with an iOS build of the same folder),
# with the Android ones in its android/ folder.
import hashlib, importlib.util, json, os, re, shlex, shutil, sys, time, traceback
from dataclasses import dataclass, field
from pathlib import Path

from porter.driver import library as driver_lib
from porter import config, datapack, dumps, fpslocker, install, mods, paths, profiles, product_cache, romfs_list, romfs_pack, toolchain
from porter.adb import NO_ADB, Adb, AdbError
from porter.paths import DM, NXNATIVE
from porter.upstream import BuildError, PROG, android_profile, game, nacp, nsp, profile_guess, say, settings_registry, trinity, uepak

PY = sys.executable
# The overlay's font (Port.ui_font)
UI_FONT = DM / 'third_party/fusion-pixel-font/fusion-pixel-12px-proportional-zh_tw.nxpf'


def ui_font_assets():   # {name under assets/: file}: the overlay's font and its license files (Port.ui_font; porter host puts them in an APK ported before them)
    d = UI_FONT.parent
    return {'font/ui.bin': UI_FONT, **{f'font/{f.relative_to(d).as_posix()}': f for f in sorted(p for p in d.rglob('*.txt'))}}
# The letters of the button-icon font (make_ext_font.py knocks them out of the icons): a bold system font of the machine that ports, never shipped in the repository
LETTER_FONTS = [f'{os.environ.get("WINDIR", "C:/Windows")}/Fonts/{f}' for f in ('ARLRDBD.TTF', 'arialbd.ttf')] + [
    '/System/Library/Fonts/Supplemental/Arial Rounded Bold.ttf', '/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf', '/usr/share/fonts/TTF/DejaVuSans-Bold.ttf',
    '/usr/share/fonts/liberation/LiberationSans-Bold.ttf', '/usr/share/fonts/noto/NotoSans-Bold.ttf']   # after DejaVu: a machine that has both keeps the font (and its cache key) it had


def build_translator(dotnet, env, logs):
    """The shader translator (dm/gfx/tools/dmsh_xlate over dm/third_party/ryujinx) built from this checkout's source with dotnet, once for every game, in
    <user dir>/tools/dmsh_xlate: (dmsh_xlate.dll, its key). Port.translator and devtools/shader_corpus.py use it"""
    src = DM / 'gfx/tools/dmsh_xlate'; ryu = DM / 'third_party/ryujinx'
    def source_key():
        files = sorted([p for root in (src, ryu) for p in root.rglob('*') if p.is_file() and
                        (p.suffix in ('.cs', '.csproj', '.props', '.targets') or p.name in ('global.json', 'NuGet.Config', 'nuget.config'))
                        and not {'bin', 'obj'} & set(p.relative_to(root).parts)])
        from porter import codekey   # C# without comments and whitespace: a comment-only change keeps the translator, and every game's shader bundle, as they are
        return nsp.fingerprint([str(p.relative_to(DM)) for p in files], [codekey.file_key(p) for p in files],
                               ('cmd', [str(dotnet), '--version']), env=env)
    key = source_key()
    out = paths.user_dir() / 'tools/dmsh_xlate'; kf = out.with_name('dmsh_xlate.key'); dll = out / 'dmsh_xlate.dll'
    if dll.is_file() and product_cache.reused(kf, key, out) is not None:
        return dll, nsp.fingerprint(key, product_cache.inventory(out))
    tmp = out.with_name('dmsh_xlate.partial'); nsp.rmtree(tmp)
    nsp.run([dotnet, 'build', src, '-c', 'Release', '-o', tmp, '-nologo', '-v', 'quiet'], logs / 'android_translator_build.log', env=env)
    if not (tmp / 'dmsh_xlate.dll').is_file(): raise BuildError(f'the translator built without dmsh_xlate.dll (see {logs / "android_translator_build.log"})')
    if source_key() != key: raise BuildError('translator inputs changed during build; port again')
    nsp.swap_in(tmp, out); product_cache.stamp(kf, key, out)
    return dll, nsp.fingerprint(key, product_cache.inventory(out))


@dataclass
class Options:
    folder: Path                       # the game's folder: the base game, its updates and DLC
    keys: Path = None                  # prod.keys
    out: Path = None                   # where the APK and the data pack go (default: the game folder)
    version: str = ''                  # v<N> to pack (default: the newest in the folder)
    language: str = ''                 # a code, a name or system (default: English)
    app_name: str = ''                 # the launcher label (default: the game's name in its control data)
    icon: Path = None                  # --icon: a picture as the app's icon instead of the game's (a collection's games all carry the collection's)
    install: bool = False              # install on the device after packing
    device: str = ''                   # adb serial
    replace_signer: bool = False       # uninstall an app of the same package signed with another key
    debug: bool = False                # a development build: debug information, debuggable, DM_CTL
    program: int = 0                   # --program N: program N of a multi-program application, its own app (title ID + N; inputs)
    experimental: bool = False         # a game not ported to Android yet: a provisional profile from upstream's survey (or a copy of its iOS profile), status experimental
    package: str = ''                  # the app's package instead of the profile's (a test install beside another build of the game)
    fps60: bool = False                # 60 fps: the profile's own frame-rate cap or patch, else the build's FPSLocker-Warehouse config (porter/fpslocker.py)
    mods: list = None                  # the player's mods (--mod, once each): code patches and RomFS files (porter/mods.py)
    aspect: str = ''                   # the picture's aspect, W:H, when a mod makes the game draw a wider scene into its 16:9 frame (DM_PRESENT_ASPECT)
    vulkan_driver: Path = None         # an arm64 Vulkan driver (Mesa's Turnip) packed in the APK and used instead of the system's (DM_VK_DRIVER, dm/android/gfx_vk_core.c)
    shared_font: Path = None           # a TrueType font packed as the system's shared fonts, instead of the device's Roboto (DM_SHARED_FONT, dm/host/hle_sdk16.c)
    pipelines: Path = None             # a starter list of pipelines (devtools/pipeline_seed.py: other devices' vk_pipelines.bin merged), packed as vk_pipelines.seed.bin
    firmware: Path = None              # the player's system content files (.nca), for the profile's sysdata titles (extract_sysdata; DM_SYSDATA, dm/host/hle_fs.c)
    mt_replay: bool = False            # multithread replay: DM_VK_MT_REPLAY=1 in env.txt (dm/android/gfx_vk_dq.c), after the profile's env rows
    touch: bool = False                # a game played by touch: the on-screen gamepad starts hidden (TOUCH_SETTINGS), so it takes none of the game's touches
    no_menu_button: bool = False       # no on-screen menu button: DM_MENU_BUTTON=0 in env.txt (dm/android/front_android.c g_menu_btn); Back opens the menu (issue #397)
    menu_button: bool = False          # --menu-button: the on-screen menu button even when the configuration says menu_button off
    settings: str = None               # --settings: the pause menu's first-launch defaults (name=value separated by spaces) instead of the configuration's settings key
    native_keyboard: bool = False      # optional Unicode Android IME (requires SDK/JDK)
    external_display: bool = False     # compile the optional external-screen activity with the Android SDK
    vercode_offset: int = 0            # added to the APK's versionCode: a rebuild of the same game version installs over a build with a higher one (version_code)
    stack_headroom: int = None         # GB more stack region (stack_headroom): a game that makes many threads with big stacks fills the 256 MB one
    alias_headroom: int = None         # GB more alias region (alias_headroom); None: ALIAS_HEADROOM for a version the profile was not brought up on, none for one it was
    romfs_at: str = None               # with install: the folder on the device the app reads the RomFS from (porter/install.py), 'app' for its files folder; None: as the device has it
    romfs_push: bool = False           # with romfs_at: push the pack's RomFS into that folder first
    jobs: int = field(default_factory=lambda: os.cpu_count() or 8)

    @classmethod
    def from_args(cls, a, **over):
        """Options from porter port's arguments (porter/cli.py): each field takes the argument of its name (a Path field as a Path), then over.
        A new option is a field here and an argument of the same name there: no list of every option to edit"""
        import dataclasses
        kw = {}
        for f in dataclasses.fields(cls):
            if f.name in over or not hasattr(a, f.name): continue
            v = getattr(a, f.name)
            if f.name in ('folder', 'keys', 'out', 'firmware') and v is not None: v = Path(v)   # the others stay as given: --vulkan-driver also takes "system"
            kw[f.name] = v
        return cls(**{**kw, **over})


# --vulkan-driver: libadrenotools and its hooks (dm/android/build.py --adrenotools, from dm/third_party/libadrenotools), which load the driver for the app
# (gfx_vk_core.c vk_init); the APK carries them beside it
ADRENOTOOLS_LIBS = ('libadrenotools.so', 'libhook_impl.so', 'libmain_hook.so', 'libfile_redirect_hook.so', 'libgsl_alloc_hook.so')


def aspect_ratio(s):
    """The picture's aspect of --aspect W:H (DM_PRESENT_ASPECT, read by gfx_vk_present.c present_aspect), None when s is not one: two numbers above 0, at most 8:1 either way"""
    m = re.fullmatch(r'\s*(\d+(?:\.\d+)?)\s*:\s*(\d+(?:\.\d+)?)\s*', s or '')
    if not m or float(m[1]) <= 0 or float(m[2]) <= 0: return None
    r = float(m[1]) / float(m[2])
    return r if 1 / 8 <= r <= 8 else None


def driver_lib_name(path):
    """The name --vulkan-driver's library gets in the APK: the package manager extracts only lib*.so from lib/<abi>/, so a driver named otherwise (Mr Purple's
    Turnip T30 is vulkan.purple.so, other Turnip builds vulkan.freedreno.so) never reached the app's library folder, and adrenotools fell back to the system's driver"""
    name = Path(path).name
    return name if name.startswith('lib') else f'lib{name}'


def app_stem(g, name):   # the file name of the APK and the data pack: the profile's iOS IPA name without .ipa (NeoTheWorldEndsWithYou)
    ipa = g.get('ipa') or nsp.ipa_name(name, g.title_id)
    return ipa[:-4] if ipa.endswith('.ipa') else ipa


# A progress line of the shader export (shader_vk.py): "progress: <step>: <done>/<total> shaders (<tail>)". The step is the name of the pass (translating, compressing),
# the tail is what the tool has to add (the batch and the time). The porter turns it into the stage's own count, so the build shows how far the export has come
SHADER_PROGRESS_RX = re.compile(r'^progress: (.+): (\d+)/(\d+) shaders(?: \((.*)\))?$')


def shader_progress(line):
    """A shader export's progress line → (step, done, total, note), or None for any other line.
    The note carries the count (the build shows the fraction of the stage, not the numbers) and the tool's own tail"""
    m = SHADER_PROGRESS_RX.match(line)
    if not m: return None
    step, done, total, tail = m.group(1), int(m.group(2)), int(m.group(3)), m.group(4)
    note = f'{done:,} of {total:,} shaders' + (f' ({tail})' if tail else '')
    return step, done, total, note


# --touch: the pause menu's first-launch defaults for a game played by touch. The gamepad's controls take every touch that goes down on them or near them (front_android.c ctl_at,
# overlay_layout.h ov_reach: about a quarter of a tablet's screen, at its sides); hidden, only the menu button does and every other touch is the game's, in both modes (hle_hid.c
# touch_on). As Unpacking's profile (setting overlay=0); the pause menu's Gamepad item shows it again, and a controller works either way
TOUCH_SETTINGS = {'overlay': '0'}

MIIMODEL_TITLE = 0x0100000000000802
FONT_TITLES = (0x0100000000000811, 0x0100000000000810, 0x0100000000000814, 0x0100000000000813, 0x0100000000000812)   # FontStandard, FontNintendoExtension, FontChineseSimplified, FontChineseTraditional, FontKorean (hle_sdk16.c font_get)
def sysdata_no_firmware(name, ids):   # the one [RED] line for a profile whose system data is not given (--firmware): what the host draws in its place
    text = f'{name} reads system data from the console\'s firmware ({", ".join(f"{t:016x}" for t in ids)}); without --firmware <your firmware dump\'s system content folder> the host\'s stand-in is used'
    if MIIMODEL_TITLE in ids: text += ' and those parts draw nothing (MiiModel: the Mii heads)'
    fonts = [t for t in ids if t in FONT_TITLES]
    if fonts: text += (f'; without the console\'s shared fonts ({", ".join(f"{t:016x}" for t in fonts)}) the host draws with its stand-ins (Android\'s own font and the generated button icons), '
                       'and a game that needs a glyph they lack can fail at start: --shared-font <ttf> is the other way (every shared font but the button icons)')
    return text

FONT_STANDARD = 0x0100000000000811   # the title every profile that crashed on Android's Roboto takes: the game looks up U+25A1 in it at start and uses the null a font without it gives

def sysdata_needs_firmware(name, ids):   # the error for a profile whose game does not start without the console's standard shared font, when neither --firmware nor --shared-font gives one
    return (f'{name} needs your console\'s firmware, so nothing was ported. At start the game reads the console\'s shared fonts '
            f'({", ".join(f"{t:016x}" for t in ids if t in FONT_TITLES)}), which come from the firmware; Android\'s own font lacks the U+25A1 glyph it looks up, '
            'so without them the game crashes at start. Set the folder of your firmware dump (its .nca files): in the app, Setup tab, Settings, Firmware folder, '
            'then Save and check; on the command line, porter config firmware <folder> once, or --firmware <folder> for this port. '
            'Or give --shared-font <ttf> with a font that has U+25A1')

VERCODE_OFFSET_MAX = 65535   # Switch versions are 65536 apart (v65536, v131072): a rebuild of one, offset by this much at most, stays below the next one's port


def version_code(ver, offset=0):
    """The APK's versionCode: the Switch version number (v196608 → 196609), so an update of the game installs over the base game's port. Android installs an APK over one
    with the same versionCode, never over a higher one (INSTALL_FAILED_VERSION_DOWNGRADE): offset (porter port --vercode-offset) lifts a rebuild above a build already on
    the device (an earlier rebuild with an offset, a port of a later version) and keeps its saves, where an uninstall deletes them"""
    if not 0 <= offset <= VERCODE_OFFSET_MAX: raise BuildError(f'the versionCode offset must be 0 to {VERCODE_OFFSET_MAX} (the next game version\'s port must stay above it): {offset}')
    return nsp.vnum(ver) + 1 + offset


ALIAS_HEADROOM, ALIAS_HEADROOM_MAX = 8 << 30, 48   # the automatic headroom (bytes); the most --alias-headroom takes (GB: a 64 GB block with Engage's 5 GB layout)
def alias_headroom_gb(gb):   # --alias-headroom checked: None (automatic) or 0 .. ALIAS_HEADROOM_MAX GB
    if gb is not None and not 0 <= gb <= ALIAS_HEADROOM_MAX: raise BuildError(f'--alias-headroom {gb}: give 0 to {ALIAS_HEADROOM_MAX} GB')
    return gb
ALIAS_HINT = ('if it still crashes after "[RED] [mem] AllocateAddressRegion … refused" (0x1803), port again with a larger --alias-headroom '
              '(the Port tab\'s Extra address space)')


def alias_headroom(tsv, gb=None):
    """A profile's guest block for a game whose profile declares virtual address memory (a sys_resource row, not 0): mem_alias and mem_reserve grow by gb GB (None: ALIAS_HEADROOM,
    which a derived profile gets; the player's --alias-headroom, for any port), so the heap (the rest of the block, hle_svc.c mem_init) stays as it is. Such a game takes its
    memory as address regions in the alias region, and how it does depends on its build: the profile's alias region was sized for the tested build. Donkey Kong Country Returns HD on the Y700 (GitHub issue #26): update 1.1.0 reserves about 1.8 GB of regions, up to
    +2.75 GB of the 4.375 GB alias region; its base game v0 (main 8ac516e8…) first hands pool − used to a StandardAllocator as one 3.14 GB region, which 1.1.0 does not, and then
    reserves Unity's regions above it. In the 4.375 GB region it was refused (0x1803) a few seconds in and crashed at main+0x829630; with 1 GB more it crashed in the opening movie at
    +5.37 GB. Unity frees regions and makes new ones higher up, so the highest address keeps rising above the bytes reserved (4.8 GB): +6.26 GB after the movie, +7.01 GB in 1-1,
    and below +7.25 GB from there to 22 minutes of play with 8 GB more, at 60 fps. A profile without the row (the host then reports 32 MB) is older than the key, and its games set
    a heap; it is left as it is. The Android host reserves the block with MAP_NORESERVE, so the address space costs no memory (Xenoblade Chronicles 3 runs in a 64 GB alias region).
    → (old alias, new alias), or None when the profile is left as it is (gb 0 too)"""
    add = ALIAS_HEADROOM if gb is None else gb << 30
    lines = tsv.read_text(encoding='utf-8').splitlines()
    rows = {l.split('\t', 1)[0]: i for i, l in enumerate(lines) if '\t' in l and not l.startswith('#')}
    val = lambda k, d=None: int(lines[rows[k]].split('\t')[1], 0) if k in rows else d
    if not add or not val('sys_resource', 0) or 'mem_alias' not in rows or 'mem_reserve' not in rows: return None
    alias, reserve = val('mem_alias'), val('mem_reserve')
    lines[rows['mem_alias']], lines[rows['mem_reserve']] = f'mem_alias\t{alias + add:#x}', f'mem_reserve\t{reserve + add:#x}'
    lines.insert(min(rows['mem_alias'], rows['mem_reserve']), f'# porter: {add >> 30} GB more alias region than the tested build\'s ({alias:#x}), and the block with it, for this build\'s address regions')
    tsv.write_text('\n'.join(lines) + '\n', encoding='utf-8')
    return alias, alias + add


STACK_HEADROOM_MAX = 8
def stack_headroom_gb(gb):   # --stack-headroom checked: None or 0 .. STACK_HEADROOM_MAX GB
    if gb is not None and not 0 <= gb <= STACK_HEADROOM_MAX: raise BuildError(f'--stack-headroom {gb}: give 0 to {STACK_HEADROOM_MAX} GB')
    return gb


def stack_headroom(tsv, gb):
    """A profile's guest block with a bigger stack region: mem_stack and mem_reserve grow by gb GB, so the heap (the rest of the block, hle_svc.c mem_init) stays as it is. The SDK maps
    every thread's stack at a random free address in the stack region (nn::os::detail::StackGuardManager::MapAtRandomAddress) and aborts, without a message, when it finds none:
    Dungeon Village 2 (Kairosoft, Unity) makes 8 MB stacks and filled the default 256 MB with its 41st thread, 1.3 s in. The Android host reserves the block with MAP_NORESERVE, so it
    costs no memory. → (old stack, new stack), or None when the profile is left as it is (gb 0 or None too)"""
    return grow_stack(tsv, (gb or 0) << 30, 'for a game with many threads')


UNITY_STACK = 2 << 30
def unity_stack(tsv, markers):
    """A provisional profile of a Unity game (markers: profile_guess.facts_of main_markers) gets the 2 GB stack region Horizon gives a 39-bit process. Its thread pool makes workers with 8 and
    16 MB stacks in bursts, and in 256 MB the SDK finds no gap for one by chance: FINAL FANTASY VI aborted now and then while loading a save, and three
    older profiles have the region for the same abort. The survey's guess (dm/games/profile_guess.py) keeps 256 MB, for the 5 GB block an iPhone can reserve.
    → (old stack, new stack), or None when the profile is left as it is"""
    if not markers & {'Unity', 'Unity IL2CPP'}: return None
    m = re.search(r'^mem_stack\t(\S+)', tsv.read_text(encoding='utf-8'), re.M)
    return grow_stack(tsv, max(0, UNITY_STACK - (int(m.group(1), 0) if m else 0x10000000)), 'as Horizon has, for Unity\'s bursts of threads with 8 and 16 MB stacks')


def grow_stack(tsv, add, why):   # mem_stack and mem_reserve + add bytes, with a comment that says why
    lines = tsv.read_text(encoding='utf-8').splitlines()
    rows = {l.split('\t', 1)[0]: i for i, l in enumerate(lines) if '\t' in l and not l.startswith('#')}
    if not add or 'mem_reserve' not in rows: return None
    stack, reserve = (int(lines[rows['mem_stack']].split('\t')[1], 0) if 'mem_stack' in rows else 0x10000000), int(lines[rows['mem_reserve']].split('\t')[1], 0)
    lines[rows['mem_reserve']] = f'mem_reserve\t{reserve + add:#x}'
    if 'mem_stack' in rows: lines[rows['mem_stack']] = f'mem_stack\t{stack + add:#x}'
    else: lines.insert(rows['mem_reserve'] + 1, f'mem_stack\t{stack + add:#x}')
    lines.insert(rows['mem_reserve'], f'# porter: {add / 2**30:g} GB more stack region than the default ({stack:#x}), and the block with it, {why}')
    tsv.write_text('\n'.join(lines) + '\n', encoding='utf-8')
    return stack, stack + add


def registered_patches():
    """{build ID: (the file, [the reason of each patch])} of the files the rewriter loads (patch_nso.py "Registered patches": dm/tools/sdk_patches.py and the profiles' patches.py;
    CUTS and OBS by their reasons, FRAME_STEP as its stubs)"""
    out = {}
    for n, p in enumerate([DM / 'tools/sdk_patches.py'] + sorted((DM / 'games').glob('*/patches.py'))):
        spec = importlib.util.spec_from_file_location(f'porter_patches_{n}', p); m = importlib.util.module_from_spec(spec); spec.loader.exec_module(m)
        rel = p.relative_to(DM.parent).as_posix()
        for kind in ('CUTS', 'OBS', 'FRAME_STEP'):
            for bid, v in getattr(m, kind, {}).items(): out.setdefault(bid, (rel, []))[1].extend(['frame step stubs'] if kind == 'FRAME_STEP' else [x[3] for x in v])
    return out


def profile_fps60(title_id, build):
    """The code cuts that take a build of the game's main from 30 to 60 fps, applied with --fps60 only: FPS60 = {build ID: [(offset, original bytes, new bytes, reason)]} of the
    repository profile's patches.py, applied after its CUTS (the original bytes are those the CUTS left); [] without any"""
    p = DM / 'games' / title_id / 'patches.py'
    if not p.is_file(): return []
    spec = importlib.util.spec_from_file_location('porter_fps60', p); m = importlib.util.module_from_spec(spec); spec.loader.exec_module(m)
    return getattr(m, 'FPS60', {}).get(build, [])


def lost_patches(builds, exefs, mods, table=None):
    """The modules of a derived port whose build has no registered patch while the profile's tested builds of it have some: the rewriter applies a module's patches by its build ID
    only, so the module runs without them. Unpacking's base game v0 ships sdk 2d369d99… (no cuts until GitHub issue #26) where update 2.01's sdk 357efc19… has the node-area and
    1 GB alignment cuts, without which Unity's camera target got no address region and the title was white. → ['<module> build … is not the tested …: …'], one per module"""
    table = registered_patches() if table is None else table
    out = []
    for m in mods:
        if not (exefs / m).is_file(): continue
        bid, tested = nsp.build_id(exefs / m), sorted({b[m] for b in builds.values() if b.get(m)})
        lost = [(t, *table[t]) for t in tested if t in table]
        if bid in tested or bid in table or not lost: continue
        why = '; '.join(f'{f}: ' + ', '.join(dict.fromkeys(r.split(':')[0] for r in rs)) for _, f, rs in lost)
        out.append(f'{m} build {bid[:8]}… is not the tested {", ".join(t[:8] + "…" for t in tested)} and has none of its {sum(len(rs) for _, _, rs in lost)} registered patches ({why})')
    return out


def inspect(folder, keys=None):
    """What a game folder holds, without extracting anything: the GUI's game card and `porter inspect`. folder: the game's folder, or one dump file (a merged NSP / XCI carries the base
    game, update and DLC in one file). keys: prod.keys (default: the configured one), which reads the title ID of a dump with neither a ticket nor a [title ID] tag (an untagged cartridge
    dump) from its NCA headers"""
    p = Path(folder).expanduser().resolve()
    app, fam = nsp.scan_nsps(p if p.is_dir() else p.parent, dumps.EXTS, keys or config.load().get('keys'), only=None if p.is_dir() else p)
    g, ap = profiles.by_title(app)
    files = [fam['base'], *(p for _, p in fam['updates']), *(p for _, _, p in fam['dlc'])]
    info = dict(title_id=f'{app:016X}', base=fam['base'].name, updates=[{'version': f'v{v}' if v is not None else None, 'file': p.name} for v, p in fam['updates']],
                dlc=[{'title_id': f'{t:016X}', 'file': p.name} for t, _, p in fam['dlc']], profile=None, android=None, versions=[], pack=None, supported=False, reason='',
                compressed=[p.name for p in files if dumps.compressed(p)])   # NSZ / XCZ: decompressed during the port into the build folder's tmp/, deleted once extracted
    info['experimental'] = not (g and ap)   # a port can still be tried: porter port --experimental
    if not g:
        info['reason'] = f'no game profile for {app:016X}: this game is not supported yet (an experimental port surveys it and guesses a profile; it may not start)'
        return info
    builds = g.builds()
    have = nsp.nsp_versions(fam, builds)
    pack = max(have, key=nsp.vnum)
    info.update(profile=g.id, name=g.get('name', g.id), versions=sorted(have, key=nsp.vnum), pack=pack,
                registered={v: b.get('display', '') for v, b in builds.items()}, derived=pack not in builds)
    if not ap:
        info['reason'] = f'{g.get("name", g.id)} has a game profile (iOS) but is not ported to Android yet (an experimental port tries it with that profile)'
        return info
    info.update(android=profiles.entry(g, ap).as_dict(), supported=True)
    if ap.status == 'wip': info['reason'] = f'{g.get("name", g.id)} is a work in progress: it plays, but parts of it are missing (its page, nxnative/dm/games/{g.id}/README.md, says which)'
    if pack not in builds:
        info['reason'] = (info['reason'] + '; ' if info['reason'] else '') + f'{pack} is not a version the profile was brought up on ({", ".join(builds)}): it is packed from a derived profile, without that version\'s fixes'
    return info


def check_settings(rows, where):
    """The pause menu defaults against the table a profile's setting rows are checked with, and the player's own; BuildError names every wrong one"""
    known = {**android_profile.SETTINGS, **android_profile.PLAYER_SETTINGS}
    values = lambda k: known[k][0] + (f' to {known[k][-1]}' if len(known[k]) > 9 else ''.join(f' or {v}' for v in known[k][1:]))
    bad = [f'{k}={v} ({k} takes {values(k)})' if k in known else f'{k}={v} (there is no setting {k!r}; known: {", ".join(known)})' for k, v in rows.items() if v not in known.get(k, ())]
    if bad: raise BuildError(f'{where}: ' + '; '.join(bad))


def pick_language(asked, configured, have):
    """The game language to pack: asked (--language), else configured (config.json, porter.local.json), else English; have: the game's languages.
    A language asked for that the game lacks stops the port; the configured one is a wish for every port, so a game without it is ported in English (logged)"""
    lang_in = asked or configured
    if lang_in and lang_in.strip().lower() == 'system': return 'system'
    want = nsp.language_code(lang_in) if lang_in else 'en-US'
    if not want: raise BuildError(f'unknown game language {lang_in!r}')
    try: return nsp.game_language(want, bool(lang_in), have)
    except BuildError:
        if asked: raise
        lang = nsp.game_language('en-US', False, have)
        say(f'the game has no {want} (the configured language {lang_in!r}); its languages: {nsp.language_list(have)}: falling back to {lang}')
        return lang


class Port:
    def __init__(self, opts):
        self.o = opts
        self.cfg = config.load()
        self.cfg_settings = {}   # the configuration's pause menu defaults (settings), read in _run
        self.result = {}
        self.unpacked = {}   # NSZ / XCZ → its NSP in <build folder>/tmp/dumps/, while the port needs it

    # ---- the whole port ----
    def run(self):
        try: return self._run()
        except (BuildError, KeyboardInterrupt): raise
        except Exception:   # a bug: the whole traceback goes into the build folder's logs, which a bug report zips (the GUI shows only its last line; issue #161 had just "KeyError: 6")
            work = getattr(self, 'work', None)
            if work:
                try:
                    (work / 'logs').mkdir(parents=True, exist_ok=True)
                    (work / 'logs' / 'crash.log').write_text(traceback.format_exc(), encoding='utf-8')
                    say(f'[RED] porter stopped on an error it does not expect; the traceback is in {work / "logs" / "crash.log"} (add it to a bug report)')
                except OSError: pass
            raise

    def _run(self):
        o = self.o
        o.folder = Path(o.folder).expanduser().resolve()
        if o.folder.is_file():   # one dump selected instead of a folder: the build folder goes beside it, and only it is scanned (a merged dump carries everything)
            o.dump, o.folder = o.folder, o.folder.parent
        elif not o.folder.is_dir(): raise BuildError(f'not a folder: {o.folder}')
        version_code('v0', o.vercode_offset); alias_headroom_gb(o.alias_headroom); stack_headroom_gb(o.stack_headroom)   # an offset or headroom out of range fails now, not after the shaders
        # the configured defaults (config.json, porter.local.json) where the command line gave none
        if not o.vulkan_driver and (d := self.cfg.get('vulkan_driver')): o.vulkan_driver = d; say(f'Vulkan driver from the configuration (vulkan_driver): {d}')
        if not o.no_menu_button and not o.menu_button and self.cfg.get('menu_button', '').lower() == 'off': o.no_menu_button = True; say('no on-screen menu button (configuration menu_button off)')
        try: self.cfg_settings = config.settings_rows({'settings': o.settings} if o.settings is not None else self.cfg)
        except ValueError as e: raise BuildError(f'{"--settings" if o.settings is not None else "configuration settings"}: {e}')
        check_settings(self.cfg_settings, '--settings' if o.settings is not None else 'configuration settings')
        if self.cfg_settings: say(('pause menu defaults (--settings): ' if o.settings is not None else 'pause menu defaults from the configuration (settings): ') + ' '.join(f'{k}={v}' for k, v in self.cfg_settings.items()))
        self.driver_system = str(o.vulkan_driver) == 'system'   # --vulkan-driver system: the device's driver even when the profile asks for Turnip
        if self.driver_system: o.vulkan_driver = None
        if o.vulkan_driver:   # a .so, or a driver's folder with its meta.json (porter/driver.py library)
            o.vulkan_driver, about = driver_lib(o.vulkan_driver); say(f'Vulkan driver: {about}')
        if o.pipelines:   # the prewarm reads it beside the device's own record (gfx_vk_exec_pipelines.inc prewarm_start): checked here, so a wrong file fails the port, not the boot
            o.pipelines = Path(o.pipelines).expanduser().resolve()
            head = o.pipelines.read_bytes()[:8] if o.pipelines.is_file() else b''
            if len(head) < 8 or head[:4] not in (b'PPE1', b'PPE2', b'PPE3', b'PPE4'): raise BuildError(f'--pipelines: not a pipeline record (vk_pipelines.bin, devtools/pipeline_seed.py): {o.pipelines}')
        if o.icon:   # checked before the long stages
            o.icon = Path(o.icon).expanduser().resolve()
            try:
                from PIL import Image
                with Image.open(o.icon) as im: im.verify()
            except ImportError: raise BuildError('--icon needs Pillow (pip install pillow)')
            except (OSError, SyntaxError) as e: raise BuildError(f'--icon: not a picture: {o.icon} ({e})')
        if o.shared_font:
            o.shared_font = Path(o.shared_font).expanduser().resolve()
            if not o.shared_font.is_file() or o.shared_font.suffix.lower() != '.ttf': raise BuildError(f'--shared-font: not a .ttf font: {o.shared_font}')
        o.mods = [str(m) for m in o.mods or [] if str(m).strip()]
        for m in o.mods:   # a missing mod fails now, not after the extraction (its contents are read in user_mods)
            if not Path(m.rsplit(mods.SPLIT, 1)[0] if mods.SPLIT in m else m).expanduser().exists(): raise BuildError(f'--mod: no such file or folder: {m}')
        if o.aspect and not aspect_ratio(o.aspect): raise BuildError(f'--aspect {o.aspect}: give the picture\'s width:height, such as 21:9')
        if fw := o.firmware or self.cfg.get('firmware'):
            o.firmware = Path(fw).expanduser().resolve()
            if not o.firmware.is_dir(): raise BuildError(f'--firmware: not a folder: {o.firmware}')
        keys = o.keys or self.cfg.get('keys')
        if not keys: raise BuildError('no prod.keys: give -k / --keys, or set it once with `porter config keys <path>`')
        o.keys = Path(keys).expanduser().resolve()
        try: self.tools = toolchain.require(self.cfg, str(o.keys), adb=o.install)
        except toolchain.ToolError as e: raise BuildError(str(e)) from e
        o.out = Path(o.out or self.cfg.get('out') or o.folder).expanduser().resolve()
        # the chosen dotnet first on PATH, in this process too: Windows finds a program by the parent's PATH, not the one passed to the child (upstream runs `dotnet` by name)
        os.environ['PATH'] = os.pathsep.join([str(self.tools['dotnet'].parent), os.environ.get('PATH', '')])
        os.environ['DOTNET_ROOT'] = str(toolchain.dotnet_root(self.tools['dotnet']))   # where nx_extract.exe's apphost looks for the runtime (else the system's, which may lack .NET 10)
        # PYTHONUTF8: the engine's tools write their tables with open() and no encoding, which is the ANSI code page on Windows (shader_split.py's "→" failed)
        self.env = dict(os.environ, J=str(o.jobs), PYTHONIOENCODING='utf-8', PYTHONUTF8='1', DOTNET_CLI_TELEMETRY_OPTOUT='1')

        try:
            self.inputs()
            PROG.plan(1 + len(self.versions) + bool(self.fam['dlc']) + bool(o.firmware and self.ap.sysdata) + bool(o.fps60) + bool(o.mods) + 6 + bool(o.install))   # nx_extract, the versions, the DLC, the system data, 60 fps, mods, rewrite / split / Vulkan shaders / host / APK / data, install (unpack adds its own)
            self.extract()
        finally: self.drop_unpacked()   # a failed run leaves no decompressed dumps behind either
        self.check_graphics()
        self.fps_unlock()
        self.user_mods()
        self.rewrite()
        self.pull_captures()
        self.shaders()
        self.host()
        self.apk()
        self.data()
        if o.install: self.install()
        nsp.rmtree(self.work / 'tmp')
        self.result.update(title_id=self.g.id, name=self.app_name, package=self.package, version=self.pkg_ver, display=self.display, language=self.lang,
                           status=self.ap.status, derived=bool(self.derived), installed=bool(o.install))
        say(f'done: {self.result["apk"]} and {self.result["data"]}')
        if self.derived: say(f'[RED] {self.derived}: the port is built from a derived profile and may not run as the profile\'s tested version does'
                             + (f'; {self.derived_mem}' if self.derived_mem else ''))
        for x in self.lost: say(f'[RED] {x}')
        return self.result

    # ---- inputs: the folder's games and versions, the profile, the version to pack ----
    def inputs(self):
        o = self.o
        say(f'game folder: {o.folder}')
        self.app, self.fam = nsp.scan_nsps(o.folder, dumps.EXTS, o.keys, only=getattr(o, 'dump', None))
        # --program N: program N of a multi-program application (Piczle Lines DX Bundle: its launcher, program 0, starts games 1 and 2 with oe::ExecuteProgram, and the host runs one
        # program), ported as an app of its own: the profile, work folder and package are title ID + N's, and nx_extract takes that program's NCA
        nsp.PROGRAM = getattr(o, 'program', 0) or 0
        if nsp.PROGRAM:
            if not 0 < nsp.PROGRAM < 16: raise BuildError(f'--program {nsp.PROGRAM}: a program index is 1 to 15')
            self.app += nsp.PROGRAM; say(f'program {nsp.PROGRAM} of the application: title ID {self.app:016X}')
        tid = f'{self.app:016X}'
        self.work = o.folder / f'{tid}_build'
        g, ap = profiles.by_title(self.app)
        self.provisional = False
        if not (g and ap):
            what = f'no game profile for {tid}' if not g else f'{g.get("name", g.id)} ({g.id}) has a game profile but is not ported to Android yet (no android.tsv in {g.dir})'
            if not o.experimental: raise BuildError(f'{what}: --experimental tries it anyway (profiles: `porter profiles`)')
            g, ap = self.experimental_profile(g, tid)
        self.g, self.ap = g, ap
        self.package = o.package or ap.package
        if not re.fullmatch(r'[a-z][a-z0-9_]*(\.[a-z][a-z0-9_]*)+', self.package): raise BuildError(f'not a package name: {self.package}')
        say(f'game profile: {g.id} {g.get("name", "")} (Android: {ap.status}' + (f', tested on {ap.tested}' if ap.tested else '') + ')')
        if FONT_STANDARD in ap.sysdata and not o.firmware and not o.shared_font:   # fails now, not after the extraction: the port would not start
            raise BuildError(sysdata_needs_firmware(g.get('name', g.id), ap.sysdata))
        if ap.vulkan_driver == 'turnip' and not o.vulkan_driver and not self.driver_system:   # android.tsv vulkan_driver turnip: the driver the profile was tested with
            lib = toolchain.find_turnip(self.cfg)
            if lib: o.vulkan_driver = lib.resolve(); say(f"the profile asks for Mesa's Turnip driver (vulkan_driver turnip): {lib} is packed (--vulkan-driver system: the device's driver)")
            else: say("[RED] the profile asks for Mesa's Turnip driver (vulkan_driver turnip), and none was found: the device's own driver is used. "
                      "Give one with --vulkan-driver <libvulkan_freedreno.so>, or porter config turnip <path>")
        builds, need = g.builds(), g.words('shader_versions')
        have = nsp.nsp_versions(self.fam, builds)
        self.derived, self.derived_mem, self.lost = '', '', []
        if self.provisional:   # the version the survey saw
            self.pkg_ver = o.version or g.get('package')
            if self.pkg_ver not in builds: raise BuildError(f'the version to pack must be one the provisional profile registers: {", ".join(builds)}')
        else:
            self.pkg_ver = o.version or max(have, key=nsp.vnum)
            if self.pkg_ver not in have: raise BuildError(f'the version to pack ({self.pkg_ver}) is not in the folder, which holds {", ".join(sorted(have, key=nsp.vnum))}')
            if self.pkg_ver not in builds: self.derived = f'{self.pkg_ver} is not a version game profile {g.id} registers ({", ".join(f"{v} {b["display"]}" for v, b in builds.items())})'
            elif not all(v in have for v in need): self.derived = f'the folder has no {", ".join(v for v in need if v not in have)}, whose files the profile\'s shader tables were made from'
            if self.derived: say(f'{self.derived}: packing {self.pkg_ver} from a profile derived from it')
        self.versions = [self.pkg_ver] if self.derived else need + ([self.pkg_ver] if self.pkg_ver not in need else [])
        self.have = have
        self.check_space()
        self.aw = self.work / 'android'; self.logs = self.work / 'logs'
        for d in (self.aw, self.logs, self.work / 'tmp'): d.mkdir(parents=True, exist_ok=True)
        # DM_GAME picks the profile for every tool; WORK keeps their temporary folders inside the build folder (the shader translator writes thousands of files)
        self.env.update(DM_GAME=g.id, DM_ROOT=str(self.work), WORK=str(self.work / 'tmp'))

    def check_space(self):
        """Stop before extracting when the game folder's drive cannot hold the port: a build folder takes about 1 to 2 times the game files (NEO 7.0 GB of 6.8,
        Viractal 2.7 of 1.4), less what an earlier port left there, plus a margin; an NSZ / XCZ counts as decompressed, and once more for its NSP while it is extracted.
        One dump selected instead of a folder: only it counts — the other dumps in its folder are not being ported"""
        dump = getattr(self.o, 'dump', None)
        files = [dump] if dump is not None else [f for f in self.o.folder.iterdir() if f.is_file() and f.suffix.lower()[1:] in dumps.EXTS]
        game, temp = sum(dumps.size(f) for f in files), sum(dumps.size(f) for f in files if dumps.compressed(f))
        built = sum(f.stat().st_size for f in self.work.rglob('*') if f.is_file()) if self.work.is_dir() else 0
        need, free = max(0, 2 * game + temp - built) + 2**30, shutil.disk_usage(self.o.folder).free
        if free < need: raise BuildError(f'not enough disk space on {self.o.folder.anchor}: the port needs about {need / 2**30:.1f} GB more, {free / 2**30:.1f} GB is free')

    def use_profile_dir(self, pdir, first):   # every tool finds the game's profile in pdir (game.py DM_GAMES_DIR; first: before dm/games)
        dirs = [str(pdir)] + [d for d in os.environ.get('DM_GAMES_DIR', '').split(os.pathsep) if d and d != str(pdir)]
        self.env['DM_GAMES_DIR'] = os.environ['DM_GAMES_DIR'] = os.pathsep.join(dirs)
        if first: self.env['DM_GAMES_FIRST'] = os.environ['DM_GAMES_FIRST'] = '1'

    def experimental_profile(self, g, tid):
        """A profile for a game not ported to Android, in <build folder>/profile/<id>/ (outside the repository): upstream's survey and provisional profile when the game has
        none (scripts/build_ipa_from_nsp.py survey / write_profile, dm/games/profile_guess.py), or a copy of its iOS profile; plus an android.tsv with status experimental.
        A game brought up this way gets its profile into dm/games by hand (docs/ARCHITECTURE.md "Adding a game")"""
        pdir = self.work / 'profile'; d = pdir / tid
        if g is None:
            if (d / 'game.tsv').is_file():
                nsp.require_64bit(self.o.folder / f'{tid}_survey/extract/ExeFS', f'{tid}')   # a provisional profile an older porter wrote for a 32-bit game (issue #161)
                say(f'no game profile for {tid}: reusing the provisional profile from the last run ({d}; delete it to survey again)')
            else:
                ups = [p for _, p in sorted(self.fam['updates'], key=lambda u: u[0] or 0)[-1:]]   # the survey reads the base game and the newest update
                m = self.unpack([self.fam['base'], *ups])
                fam = dict(self.fam, base=m[self.fam['base']], updates=[(v, m.get(p, p)) for v, p in self.fam['updates']])
                facts = nsp.survey(self.o.folder, self.app, fam, self.o.keys, NXNATIVE, PY, self.env)
                facts['survey'] = f'<NSP folder>/{tid}_survey/survey.md'
                nsp.write_profile(d, self.app, facts)
                if grown := unity_stack(d / 'game.tsv', facts['F'].get('main_markers', set())): say(f'Unity: stack region mem_stack {grown[0]:#x} → {grown[1]:#x}')
            self.provisional = True
            say('[RED] provisional game profile: values guessed from the survey, the game may not start')
        elif not (d / 'game.tsv').is_file() or (g.dir / 'game.tsv').stat().st_mtime > (d / 'game.tsv').stat().st_mtime:   # the iOS profile as it is now
            nsp.rmtree(d); shutil.copytree(g.dir, d, ignore=shutil.ignore_patterns('patches.py', '__pycache__'))   # patches.py stays in dm/games, where patch_nso.py finds it
        if not (d / 'android.tsv').is_file():
            (d / 'android.tsv').write_text(f'# Written by porter for an experimental port: the game has not been brought up on Android\nstatus\texperimental\n'
                                          f'package\torg.nx2a.t{tid.lower()}\norientation\tlandscape\n', encoding='utf-8')
        self.use_profile_dir(pdir, first=True)
        g = game.load(tid)
        return g, android_profile.AndroidProfile(g)

    # ---- extract: nx_extract, each version the shaders come from, the DLC ----
    def extract(self):
        o, g = self.o, self.g
        picks = nsp.pick_nsps(self.fam, self.have, self.versions)
        ex = self.work / 'extract'; ex.mkdir(parents=True, exist_ok=True)
        need = sum(dumps.size(p) * (2 if dumps.compressed(p) else 1) for p in {p for b, u in picks.values() for p in (b, u) if p}) / 2**30 + 6
        if nsp.free_gb(self.work) < need and not all((ex / v).exists() for v in self.versions): raise BuildError(f'less than {need:.0f} GB free on the volume of {self.work}')
        # NSZ / XCZ: only what a stage will read is decompressed, all in one stage before nx_extract runs (a version nsp.extract reuses reads nothing)
        fresh = lambda v: (ex / v / 'ExeFS/main').exists() and (ex / v / 'RomFS' / g.get('romfs_marker')).exists()   # nsp.extract's reuse test
        zdlc = [p for _, _, p in self.fam['dlc'] if dumps.compressed(p)]
        # extract_aoc keys its reuse on the names, sizes and times of the NSPs it reads, decompressed ones here: with NSZ / XCZ DLC, porter keys it on those files instead
        dkey = nsp.fingerprint(sorted((t, p.name, p.stat().st_size, p.stat().st_mtime_ns) for t, _, p in self.fam['dlc']),
                               ('files', [NXNATIVE / 'dm/tools/nx_extract' / f for f in ('Program.cs', 'nx_extract.csproj')]))
        dkf = self.work / 'aoc.dumps.key'
        dlc_reused = bool(zdlc) and (self.work / 'aoc').is_dir() and nsp.reused(dkf, dkey) is not None
        m = self.unpack([p for v in self.versions if not fresh(v) for p in picks[v] if p] + ([] if dlc_reused else zdlc)
                        + ([self.fam['base']] if not dlc_reused and self.fam['base'] in zdlc else []))   # the merged dump is its DLC's source: extract_aoc compares its paths against the base's, so the base is decompressed too — even when every version's extraction is reused
        picks = {v: tuple(m.get(p, p) if p else None for p in bu) for v, bu in picks.items()}
        PROG.stage('build nx_extract')
        nx = nsp.build_nx_extract(NXNATIVE, self.work, self.logs, self.env)
        PROG.end()
        self.dirs = {ver: nsp.extract(nx, o.keys, ex, ver, *picks[ver], None, self.logs, g) for ver in self.versions}
        for d in self.dirs.values(): nsp.require_64bit(d / 'ExeFS', f'{g.get("name", g.id)} ({g.id})')
        bad = [] if self.derived else [f'{v}: {x}' for v in self.versions for x in nsp.build_mismatch(self.dirs[v], v, g)]
        if bad and self.provisional: raise BuildError(f'not the builds the provisional profile registers: {"; ".join(bad)}')
        if bad:
            self.derived = f'not the builds game profile {g.id} registers: {"; ".join(bad)}'
            say(f'{self.derived}: packing {self.pkg_ver} from a profile derived from it')
            self.versions, self.dirs = [self.pkg_ver], {self.pkg_ver: self.dirs[self.pkg_ver]}
        self.game = self.dirs[self.pkg_ver]
        nsp.rmtree(self.work / 'profile-mem')   # an earlier run's --alias-headroom copy (mem_profile)
        if self.derived:   # the derived profile (android.tsv included) goes into the build folder, and every tool takes it first
            pdir = self.work / 'profile-derived'   # not profile/: an experimental port's copy there is the profile it derives from
            disp = nsp.derive_profile(g, pdir / g.id, self.pkg_ver, self.game, g.words('modules'))
            # automatic headroom only for another build: a registered one, derived because the folder lacks a shader version, keeps the layout it was tested with
            other = self.pkg_ver not in g.builds() or bool(nsp.build_mismatch(self.game, self.pkg_ver, g))
            gb = self.o.alias_headroom if self.o.alias_headroom is not None else (ALIAS_HEADROOM >> 30 if other else 0)
            if grown := alias_headroom(pdir / g.id / 'game.tsv', gb):
                self.derived_mem = f'its alias region has {gb} GB of headroom over the tested build\'s (mem_alias {grown[0]:#x} → {grown[1]:#x}); {ALIAS_HINT}'
                say(f'derived game profile: {self.derived_mem}' + ('' if self.o.alias_headroom is None else ' (--alias-headroom)'))
            if grown := stack_headroom(pdir / g.id / 'game.tsv', self.o.stack_headroom): say(f'stack region: mem_stack {grown[0]:#x} → {grown[1]:#x} (+{self.o.stack_headroom} GB, --stack-headroom)')
            self.use_profile_dir(pdir, first=True)
            self.g = game.load(g.id); self.ap = android_profile.AndroidProfile(self.g)
            say(f'derived game profile for {self.pkg_ver} ({disp}): {self.g.dir}')
            self.lost = [f'{x}: the port may fail where they are needed; register them for this build (dm/tools/nso_fnmap.py carries addresses over) or port a version the '
                         f'profile registers' for x in lost_patches(g.builds(), self.game / 'ExeFS', g.words('modules'))]
            for x in self.lost: say(f'[RED] {x}')
        else: self.mem_profile()
        if dlc_reused:
            PROG.stage('extract DLC'); self.aoc = self.work / 'aoc'; PROG.end(f'{len(self.fam["dlc"])} DLC, reused (inputs unchanged)')
        else:
            self.aoc = nsp.extract_aoc(nx, o.keys, NXNATIVE, self.work, self.app,
                                       dict(self.fam, base=m.get(self.fam['base'], self.fam['base']),   # with compressed DLC, extract_aoc tells a merged dump from a DLC NSP by comparing its paths against the base's: hand it the decompressed ones
                                           dlc=[(t, v, m.get(p, p)) for t, v, p in self.fam['dlc']]), self.logs)
            if zdlc: dkf.write_text(f'{dkey}\n')
            else: nsp.rmtree(dkf)
        self.sysdata = self.extract_sysdata(nx)
        self.drop_unpacked()   # everything that reads them has run, and the shader stages that follow need the room
        self.base = next((self.dirs[v] for v in self.versions if picks[v][1] is None), self.dirs[self.versions[0]])
        self.app_name = o.app_name or nacp.name(self.base / 'control.nacp') or self.g.get('name', self.g.id)
        self.display = nacp.version(self.game / 'control.nacp') or nacp.version(self.base / 'control.nacp') or '1.0'
        self.languages = nacp.languages(self.game / 'control.nacp') or nacp.languages(self.base / 'control.nacp')
        self.lang = pick_language(o.language, self.cfg.get('language'), self.languages)
        say(f'app: {self.app_name} {self.display} ({self.package}), game language {self.lang}')

    def mem_profile(self):
        """The player's --alias-headroom on a version the profile was brought up on (or a provisional or experimental profile): a copy of the profile in
        <build folder>/profile-mem/ with the bigger guest block, which every tool takes first. patches.py stays in dm/games, where patch_nso.py finds it. extract() removes
        an earlier run's copy before it, so the build folder keeps none without the option"""
        pdir = self.work / 'profile-mem'
        if not self.o.alias_headroom and not self.o.stack_headroom: return
        d = pdir / self.g.id; shutil.copytree(self.g.dir, d, ignore=shutil.ignore_patterns('patches.py', '__pycache__'))
        grown = alias_headroom(d / 'game.tsv', self.o.alias_headroom) if self.o.alias_headroom else None
        stack = stack_headroom(d / 'game.tsv', self.o.stack_headroom)
        if self.o.alias_headroom and not grown:
            say(f'--alias-headroom {self.o.alias_headroom}: {self.g.get("name", self.g.id)} declares no virtual address memory (sys_resource): its layout stays as it is')
        if not grown and not stack: nsp.rmtree(pdir); return
        self.use_profile_dir(pdir, first=True)
        self.g = game.load(self.g.id); self.ap = android_profile.AndroidProfile(self.g)
        if grown: say(f'alias region: mem_alias {grown[0]:#x} → {grown[1]:#x} (+{self.o.alias_headroom} GB, --alias-headroom): {self.g.dir}')
        if stack: say(f'stack region: mem_stack {stack[0]:#x} → {stack[1]:#x} (+{self.o.stack_headroom} GB, --stack-headroom): {self.g.dir}')

    # ---- NSZ / XCZ: decompressed for the stages that read the game files (porter.dumps) into <build folder>/tmp/dumps/, deleted once extracted ----
    def unpack(self, paths):
        """paths' NSZ / XCZ → NSP, in one stage (a file decompressed earlier in this run is kept); returns {path: the file to read}"""
        todo = [p for p in dict.fromkeys(paths) if dumps.compressed(p) and p not in self.unpacked]
        if todo:
            d = self.work / 'tmp/dumps'; d.mkdir(parents=True, exist_ok=True)
            sizes = {p: dumps.size(p) for p in todo}; total, n = sum(sizes.values()), [0]
            if nsp.free_gb(d) < total / 2**30 + 1: raise BuildError(f'decompressing {", ".join(p.name for p in todo)} needs {total / 2**30:.1f} GB on the volume of {d}, which has {nsp.free_gb(d):.1f} GB free')
            PROG.add(1); PROG.stage('decompress NSZ / XCZ', unit='B', total=total)
            def done(k): n[0] += k; PROG.set(done=n[0])
            for p in todo:
                say(f'decompressing {p.name} ({sizes[p] / 2**30:.2f} GB) → {d}')
                self.unpacked[p] = dumps.decompress(p, d / dumps.unpacked_name(p), done)
            PROG.end(f'{len(todo)} file{"s" if len(todo) > 1 else ""}, {nsp.amount(total, "B")}, NCAs checked against their SHA-256 (not in ticketless dumps, whose NCA headers were rewritten)')
        return {p: self.unpacked.get(p, p) for p in paths}

    def drop_unpacked(self):
        if getattr(self, 'work', None): nsp.rmtree(self.work / 'tmp/dumps')
        self.unpacked = {}

    def extract_sysdata(self, nx):
        """The profile's system data titles (android.tsv sysdata), each a RomFS from the player's firmware dump (--firmware) into <work>/sysdata/<title ID>, which the
        data pack carries and the host mounts (DM_SYSDATA, dm/host/hle_fs.c). Firmware content is never shipped with the tool: without a dump the host's stand-in is used
        (MiiModel: Mii heads that draw nothing), and the port says so. Returns the folder, or None"""
        ids = self.ap.sysdata
        out = self.work / 'sysdata'; nsp.rmtree(out)
        if not ids: return None
        need = ', '.join(f'{t:016x}' for t in ids)
        if not self.o.firmware:
            say(f'[RED] {sysdata_no_firmware(self.g.get("name", self.g.id), ids)}')
            return None
        PROG.stage('extract system data')
        for t in ids:
            nsp.run([nx, self.o.keys, '--sysdata', self.o.firmware, f'{t:016x}', out / f'{t:016x}'], self.logs / 'sysdata.log', env=self.env)
        PROG.end(f'{need} from {self.o.firmware}')
        return out

    def check_graphics(self):
        """Check graphics support and device requirements for shader preparation before rewriting or compiling."""
        src = profile_guess.build_sources(self.game / 'ExeFS', self.game / 'RomFS', self.g.words('modules'))
        gfx = src['graphics'][0]
        # OpenGL ES: the device's own GL driver runs it (dm/android/gl_android.c); no shaders to translate, the game compiles its GLSL ES at run time
        self.gl = gfx == 'gl'
        if self.gl: say(f"{self.app_name} renders with OpenGL ({src['graphics'][1]}): the Android host hands its GL calls to the device's OpenGL ES driver"); return
        if gfx != 'nvn': raise BuildError(f'{self.app_name} renders with {gfx} ({src["graphics"][1]}): the Android host replays NVN or OpenGL ES only so far')
        import ue3
        self.ue3_packages = {}
        for v in self.versions:
            try: self.ue3_packages[v] = list(ue3.packages(self.dirs[v] / 'RomFS'))
            except ValueError as e: raise BuildError(f'{v}: invalid UE3 package: {e}') from e
        self.ue3_why = 'UE3 packages need the game decoder' if any(self.ue3_packages.values()) else ''
        # Game Freak's GFPAKs and Trinity packs with Oodle entries: the game's own decoder, in the Mac host this repository builds when the port runs on a Mac (mac_oodle, no
        # device needed) and on the Android device otherwise (device_oodle); PKZ packs still need the Mac host, on any machine
        self.oodle_why = src['oodle_packs'][1] if src['oodle_packs'][0] and any(k in src['oodle_packs'][1] for k in ('GFPAK', 'Trinity', 'Frostbite')) else ''
        # The Mac host runs the game's own arm64 code natively and is built with the Xcode command-line tools, so it is taken only where both can run: an Intel Mac, or a Mac
        # without the tools (the app ships no toolchain and the Setup tab does not check for one), keeps the device route and its adb requirement, which works there today
        mac_host = sys.platform == 'darwin' and nsp.apple_silicon() and bool(shutil.which('xcrun'))
        self.oodle_mac = bool(self.oodle_why) and mac_host
        if 'Frostbite' in self.oodle_why and not self.oodle_mac:   # its shaders are single resources deep in the bundles: only the split itself knows which, so there is no device job for them yet
            raise BuildError(f"{self.app_name}'s shaders ({self.oodle_why}) are decoded by the game's own code in the Mac host: port it on a Mac with Apple silicon and the Xcode command-line tools")
        if self.oodle_why and sys.platform == 'darwin' and not self.oodle_mac:
            say('the Mac host cannot be built here (it needs a Mac with Apple silicon and the Xcode command-line tools): the shaders are decoded on the Android device, '
                'so this port needs adb')
        # Unreal paks (version 11) and IoStore containers: their shader code archives are decoded with the game's own Oodle too (device_ue)
        self.ue_why = src['ue_decode'][1] if src['ue_decode'][0] else ''
        # Legacy Unreal paks with LZ5 blocks (DRAGON QUEST XI S): the files decoded by the game's own LZ5 on the device (device_ue_legacy), for a profile that opts in (ue_legacy_decode device),
        # and for a provisional profile, which nobody had the chance to opt in: Grand Theft Auto: Vice City – The Definitive Edition's version 11 paks (Oodle, shaders inline) were refused
        uld = self.g.get('ue_legacy_decode', '')
        if uld not in ('', 'device'): raise BuildError(f'{self.g.id}: ue_legacy_decode must be device or absent: {uld}')
        self.uel_why = src['ue_legacy'][1] if src['ue_legacy'][0] and (uld == 'device' or getattr(self, 'provisional', False)) else ''
        uel_cached = self.uel_why and all(self.uel_stamp_ok(rom, dst) for _, rom, dst in self.uel_roots())
        # Already decoded UE archives need no device: rebuilding an APK's keyboard or host must also work after the player disconnects adb.
        ue_cached = self.ue_why and all((self.dirs[v] / 'ue_shaders/stamp').is_file() and
                                      (self.dirs[v] / 'ue_shaders/stamp').read_text() == nsp.ue_stamp(self.dirs[v]) for v in self.versions)
        self.glslc_why = src['glslc_capture'][1] if src['glslc_capture'][0] else ''
        capture_needed = self.glslc_why and self.glslc_todo()[1]
        # No device connected, and only the Unreal archives need one: a Mac with Apple silicon answers device_ue's jobs in its Mac host (mac_oodle_job). With a device the device
        # does it, which is quicker: the Mac host needs the modules rewritten once more in its own layout (Rune Factory: Guardians of Azuma, 80 MB of code: 6 minutes)
        self.ue_mac = False
        if self.ue_why and not ue_cached and mac_host:
            try: Adb(self.tools['adb'], self.o.device or self.cfg.get('device'), log=say).pick()
            except (AdbError, KeyError): self.ue_mac = True
        why = ('' if self.oodle_mac else self.oodle_why) or ('' if ue_cached or self.ue_mac else self.ue_why) or ('' if uel_cached else self.uel_why) or (self.glslc_why if capture_needed else '')
        if why:
            if not self.tools.get('adb'):   # adb is optional for a port that does not install (toolchain.require): this one needs it
                raise BuildError(f"{self.app_name}'s shaders need preparation ({why}): the port runs the game's own code on the Android "
                                 f'device, so it needs adb and the device even without installing. {NO_ADB}; then connect the device (USB debugging on) and port again')
            try: Adb(self.tools['adb'], self.o.device or self.cfg.get('device'), log=say).pick()
            except (AdbError, KeyError) as e: raise BuildError(f"{self.app_name}'s shaders need preparation ({why}): the port runs the game's own code on "
                                                               f'the Android device, so connect it (adb) and port again ({e})') from e

        for k in (() if self.uel_why else ('ue_legacy',)) + (() if self.ue_why else ('ue_decode',)) + (() if self.oodle_why else ('oodle_packs',)):
            if src[k][0]: raise BuildError(f'{self.app_name} needs a step that boots the game in the Mac host ({src[k][1]}), which the Android port cannot run yet')

    # ---- shaders compiled by the game's GLSLC at boot, captured on the Android device ----
    GLSLC_SECS = 60
    GLSLC_SMALL = 16 << 20   # Preserve main's small-file startup RomFS staging.

    def glslc_todo(self):
        want = nsp.glslc_wanted(self.g)
        todo = []
        for v in self.versions:
            got = nsp.glslc_done(self.dirs[v] / 'glslc_capture')
            if not (got >= want if want else got): todo.append(v)
        if todo and todo != [self.pkg_ver]:
            missing = ', '.join(v for v in todo if v != self.pkg_ver)
            raise BuildError(f'the run-time shader capture runs the packed version {self.pkg_ver}\'s code; {missing} needs a capture of its own')
        return want, todo

    def device_glslc(self):
        """Reuse the upstream GLSLC capture format/completion checks, running the game's compiler in the Android headless host.
        Only validated output replaces a capture. Temporary device storage and fresh saves are private to this run; installed games are untouched."""
        import shlex
        import tempfile
        import uuid
        want, todo = self.glslc_todo()
        # A profile's glslc_capture_route (game.tsv): seconds, DM_KEYS steps and optional DM_KBD text in separate columns, for a game that compiles after interactive setup
        # (Crash Team Racing Nitro-Fueled compiles its two run-time programs only once its title screen has had a button press). Without one the boot presses no keys;
        # the run keeps its own save and temporary storage, so whatever the presses choose is thrown away with them
        secs, keys, keyboard = self.GLSLC_SECS, '', ''
        route = self.g.get('glslc_capture_route', '')
        if route:
            duration, _, steps = route.partition('	')
            keys, _, keyboard = steps.partition('	')
            if not duration.isdecimal() or int(duration) < 1 or not keys:
                raise BuildError(f'{self.g.id}: glslc_capture_route needs seconds, DM_KEYS and optional keyboard text in separate columns')
            secs = int(duration)
        for v in self.versions:
            if v in todo: continue
            cached = self.dirs[v] / 'glslc_capture'; valid = nsp.glslc_done(cached)
            for p in cached.glob('*.glslc'):
                if p.name not in valid: nsp.rmtree(p)   # shader_split reads every GLSLC file, including incomplete extras
        if not todo: return
        PROG.add(1); PROG.stage('GLSLC capture', step='building the headless Android host')
        adb = Adb(self.tools['adb'], self.o.device or self.cfg.get('device'), log=say); adb.pick()
        host = self.aw / ('host-glslc-debug' if self.o.debug else 'host-glslc')
        nsp.run([PY, DM / 'android/build.py', '--game', self.g.id, '--ndk', self.tools['ndk'], '--out', host, '--exe', '--gfx', 'null', '--jobs', str(self.o.jobs)]
                + ([] if self.o.debug else ['--release']), self.logs / 'android_glslc_host.log', env=self.env)
        dev = '/data/local/tmp/nx2a-glslc-' + uuid.uuid4().hex
        d = self.dirs[self.pkg_ver]
        staging = Path(tempfile.mkdtemp(prefix='.glslc-', dir=d))
        cap, backup, dst = staging / 'capture', staging / 'previous', d / 'glslc_capture'
        log = self.logs / 'android_glslc.log'
        log.write_text('Android shader capture started; complete device log not retrieved.\n', encoding='utf-8')
        aoc_dir = getattr(self, 'aoc', None)
        if not (aoc_dir and aoc_dir.is_dir()): aoc_dir = None
        # A profile's glslc_full_files (game.tsv): RomFS files the boot reads before it compiles its shaders, pushed whole although large.
        # Crash Team Racing Nitro-Fueled mounts archives/update.pak over the base packs; zero-filled, its newer render passes never load
        # and the older ones in the base packs crash in CSunOcclusionQueryRenderPass::activate
        full = set(self.g.words('glslc_full_files', ''))
        def stage_tree(src_root, dst_root, keep=frozenset()):
            dst_root.mkdir()
            big_files = []
            for src in sorted(src_root.rglob('*')):
                if not src.is_file(): continue
                rel = src.relative_to(src_root)
                size = src.stat().st_size
                if size > self.GLSLC_SMALL and src.suffix.lower() not in ('.nro', '.nrr') and rel.as_posix() not in keep:
                    big_files.append((rel.as_posix(), size)); continue
                dest = dst_root / rel; dest.parent.mkdir(parents=True, exist_ok=True)
                try: os.link(src, dest)
                except OSError: shutil.copyfile(src, dest)
            return big_files
        try:
            dirs = f'{dev}/mods {dev}/RomFS {dev}/save {dev}/temp {dev}/capture' + (f' {dev}/aoc' if aoc_dir else '')
            adb.shell(f'mkdir -p {dirs}', retries=1)
            PROG.set(step='copying the game for its compiler')
            adb.push_file(host / 'dmhost', f'{dev}/dmhost')
            adb.push_tree(self.patched, f'{dev}/mods')
            small = staging / 'romfs'
            big = stage_tree(d / 'RomFS', small, full)
            if any(small.iterdir()): adb.push_tree(small, f'{dev}/RomFS')
            aoc_small = staging / 'aoc' if aoc_dir else None
            aoc_big = stage_tree(aoc_dir, aoc_small) if aoc_dir else []
            if aoc_small and any(aoc_small.iterdir()): adb.push_tree(aoc_small, f'{dev}/aoc')
            adb.push_file(self.g.table('shader_map.tsv'), f'{dev}/shader_map.tsv')
            sparse_roots = [(f'{dev}/RomFS', big)]
            if aoc_dir: sparse_roots.append((f'{dev}/aoc', aoc_big))
            for remote_root, files in sparse_roots:
                for start in range(0, len(files), 50):
                    adb.shell('; '.join(f'mkdir -p {shlex.quote(os.path.dirname(f"{remote_root}/{rel}"))}; '
                                        f'truncate -s {size} {shlex.quote(f"{remote_root}/{rel}")}'
                                        for rel, size in files[start:start + 50]), retries=1)
            # No live save data, shader bundle or installed application environment enters this boot.
            env_pairs = [('ROOT', '.'), ('ROMFS', 'RomFS')]
            if aoc_dir: env_pairs.append(('AOC_DIR', 'aoc'))
            env_pairs += [('SAVE', 'save'), ('TEMP', 'temp'), ('GLSLC_CAPTURE', 'capture'), ('NVN_SHMAP', 'shader_map.tsv')]
            env = {f'DM_{key}': f'{dev}/{value}' for key, value in env_pairs}
            if route:   # only a profile's glslc_capture_route presses keys or types text
                env['DM_KEYS'] = keys
                if keyboard: env['DM_KBD'] = keyboard
            command = ' '.join(f'{k}={shlex.quote(v)}' for k, v in env.items())
            PROG.set(step='capturing run-time shaders')
            say(f'booting {self.app_name} on the Android device to capture its run-time shaders (up to {secs} seconds)')
            # Main stops early once the profile's outputs exist. Keep that behavior inside
            # the device-side timeout, which also bounds an adb disconnect or a stuck host.
            complete = ' && '.join(f'[ -s {shlex.quote("capture/" + name)} ]' for name in sorted(want or ())) or 'false'
            wait_script = ("trap 'exit 124' HUP INT TERM; "
                           './dmhost mods > run.log 2>&1 & p=$!; '
                           'trap \'kill "$p" 2>/dev/null; sleep 1; kill -9 "$p" 2>/dev/null; wait "$p" 2>/dev/null\' EXIT; '
                           f'while kill -0 "$p" 2>/dev/null; do if {complete}; then sleep 1; exit 0; fi; sleep 0.25; done; wait "$p"')
            # Never retry a guest execution after a transport error.
            try:
                result = adb.shell(f'cd {dev} && chmod 755 dmhost && {command} timeout -k 5 {secs} sh -c {shlex.quote(wait_script)}; '
                                   'echo "NX2A_GLSLC_EXIT=$?"', timeout=secs + 30, retries=1)
            except BaseException:
                # A transient transport failure can recover before cleanup; save its diagnostic log without retrying the guest or replacing the original error.
                try: adb.run('pull', f'{dev}/run.log', str(log), timeout=15, retries=1)
                except (AdbError, OSError): pass
                raise
            adb.run('pull', f'{dev}/run.log', str(log), retries=1)
            adb.run('pull', f'{dev}/capture', str(cap), retries=1)
            got = nsp.glslc_done(cap)
            if not got or (want and not got >= want):
                PROG.end(ok=False)
                raise BuildError(f'captured only {len(got)} run-time shaders' + (f', the profile needs {len(want)}' if want else '') + f' (host output: {log})')
            status = re.search(r'NX2A_GLSLC_EXIT=(\d+)', result)
            if not status: raise BuildError(f'Android shader capture returned no exit status (host output: {log})')
            if int(status[1]) not in (0, 124): say(f'[RED] shader capture host exited with {status[1]}; captured outputs are complete, but game startup needs investigation ({log})')
            # A malformed extra output must not reach shader_split even when all required files are complete.
            for p in cap.iterdir():
                if p.name not in got: nsp.rmtree(p)
            if dst.exists(): dst.rename(backup)
            try: cap.rename(dst)
            except BaseException:
                if backup.exists(): backup.rename(dst)
                raise
            nsp.rmtree(backup)
            PROG.end(f'{len(got)} run-time shader outputs')
        finally:
            try: adb.shell(f'rm -rf {dev}', check=False, timeout=15, retries=1)
            except AdbError: say(f'[RED] could not remove the temporary capture directory {dev}; its guest run has a device-side deadline')
            if backup.exists(): say(f'[RED] previous shader captures preserved at {backup}')
            else: nsp.rmtree(staging)

    # ---- the game's own Oodle decoder on the device, for the shader split (Pokémon Legends: Arceus's GFPAKs, Pokémon Legends: Z-A's Trinity packs) ----
    ODEV = '/data/local/tmp/nx2a-oodle'   # dmhost, the rewritten modules and the job, removed afterwards
    def device_oodle(self):
        """The Mac host's Oodle tool mode runs in the Android host as well (dm/host/hle_oodle.c DM_OODLE_JOB): the host built as an executable (build.py --exe) runs on the device
        with the rewritten modules and decodes with the game's own OodleLZ_Decompress, the same ARM64 code the Switch runs. Every Oodle entry of the GFPAKs and of the Trinity packs goes
        in one job file (1.6 GB for Pokémon Legends: Arceus, 4.4 GB for Pokémon Legends: Z-A's 223,018 files), pushed and decoded there in one run; only the entries that hold a BNSH
        shader come back (DM_OODLE_JOB_BNSH), written as the split's decoded folder (shader_split.py gfpak_decoded, trpfs_decoded). Streaming the entries through an adb forward
        instead reset the connection whenever both directions were busy.
        → the split's environment"""
        import mmap
        import struct
        PROG.set(step="the game's Oodle entries in a job file")
        tmp = self.work / 'tmp/oodle'; nsp.rmtree(tmp); tmp.mkdir(parents=True)
        recs, job = [], tmp / 'job.bin'   # recs: (label, archive size, entry index) of each record, in order; a Trinity file's index is (pack offset, index in the pack)
        with open(job, 'wb') as jf:
            jf.write(b'DMOJ' + struct.pack('<I', 0))
            for v in self.versions:
                rom = self.dirs[v] / 'RomFS'
                for p in sorted(rom.rglob('*.gfpak')):
                    d = p.read_bytes()
                    if d[:8] != b'GFLXPACK': continue
                    n, _, fo = struct.unpack_from('<IIQ', d, 0x10); label = '/' + p.relative_to(rom).as_posix()
                    for i in range(n):
                        ct, usz, csz, off = struct.unpack_from('<2xHII4xQ', d, fo + 0x18 * i)
                        if ct == 3: jf.write(struct.pack('<II', csz, usz) + d[off:off + csz]); recs.append((label, len(d), i))
                for p in sorted(rom.rglob('*.trpfs')):
                    if (packs := trinity.packs(str(p))) is None: continue
                    label = '/' + p.relative_to(rom).as_posix()
                    with open(p, 'rb') as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as d:
                        for off, _, _ in packs:
                            for k, _, comp, n, st, sz in trinity.pack_files(d, off):
                                if comp == 3: jf.write(struct.pack('<II', sz, n)); jf.write(d[st:st + sz]); recs.append((label, len(d), (off, k)))
            jf.seek(4); jf.write(struct.pack('<I', len(recs)))
        PROG.set(step=f"the game's Oodle decoder on the device: {len(recs):,} entries, {job.stat().st_size / 2**30:.1f} GB")
        self.device_oodle_job(job, tmp / 'job.out', bnsh=True)
        # Index result ranges, not their payloads: read_bytes + entry slices + joins held several copies of the decoded shaders in RAM.
        # Check every record before writing a decoded archive; a short last payload used to be silently accepted by a bytes slice.
        by = {}   # label → (archive size, {index: (offset in job.out, length)})
        with (tmp / 'job.out').open('rb') as result:
            total = os.fstat(result.fileno()).st_size; head = result.read(8)
            if len(head) != 8 or head[:4] != b'DMOR' or struct.unpack_from('<I', head, 4)[0] != len(recs):
                raise BuildError("the game's Oodle decoder on the device answered for other entries than it was given")
            for label, size, i in recs:
                word = result.read(4)
                if len(word) != 4: raise BuildError(f"the game's Oodle decoder on the device returned a truncated result for {label} entry {i}")
                n = struct.unpack('<I', word)[0]
                ent = by.setdefault(label, (size, {}))[1]
                if n == 0xffffffff: continue
                if n == 0: raise BuildError(f"the game's Oodle decoder on the device failed on {label} entry {i}")
                off = result.tell()
                if n > total - off: raise BuildError(f"the game's Oodle decoder on the device returned a truncated result for {label} entry {i}")
                ent[i] = (off, n); result.seek(n, os.SEEK_CUR)
            dec = tmp / 'decoded'; dec.mkdir()
            for label, (size, ent) in by.items():
                trpfs = label.endswith('.trpfs')
                with (dec / (label.lstrip('/').replace('/', '__') + '.dec')).open('wb') as out:
                    out.write((b'DTPD' if trpfs else b'DGFD') + struct.pack('<QI', size, len(ent)))
                    for i, (off, n) in sorted(ent.items()):
                        out.write(struct.pack('<QII', *i, n) if trpfs else struct.pack('<II', i, n))
                        result.seek(off)
                        while n:
                            chunk = result.read(min(n, 1 << 20))
                            if not chunk: raise BuildError(f"the game's Oodle decoder on the device returned a truncated result for {label} entry {i}")
                            out.write(chunk); n -= len(chunk)
        nsp.rmtree(tmp / 'job.out')
        say(f"shaders in Oodle-compressed archives ({self.oodle_why}): {len(recs):,} entries decoded by the game's own decoder on the device, "
            f"{sum(len(e) for _, e in by.values()):,} of them hold shaders")
        return {'DM_GFPAK_DECODED': str(dec)}
    # ---- legacy Unreal paks (version 4) with LZ5 blocks, decoded by the game's own LZ5 on the device (DRAGON QUEST XI S; the Mac serves the split through its host, DM_OODLE_SERVE) ----
    UEL_JOB = 1 << 30   # compressed bytes per job: the device holds one job and its output at a time
    def uel_roots(self):
        """(label, pak root, output dir) for each tree device_ue_legacy decodes: each version's RomFS into <version dir>/ue_legacy, and the DLC (aoc/<index>/: DRAGON QUEST XI S's
        PresentItem_0N.pak are LZ5 too) into <id>_build/aoc_ue_legacy, outside aoc/ so the decoded files are neither pushed to the device nor scanned as DLC content (shader_split.py ue_legacy_decoded)"""
        roots = [(v, self.dirs[v] / 'RomFS', self.dirs[v] / 'ue_legacy') for v in self.versions]
        aoc = getattr(self, 'aoc', None)
        if aoc and aoc.is_dir(): roots.append(('DLC', aoc, self.work / 'aoc_ue_legacy'))
        return roots
    @staticmethod
    def uel_stamp(root):
        return ''.join(f'{p.relative_to(root).as_posix()}\t{p.stat().st_size}\n' for p in sorted(root.rglob('*.pak')))
    def uel_stamp_ok(self, root, dst):
        st = dst / 'stamp'
        return st.is_file() and st.read_text(encoding='utf-8') == self.uel_stamp(root)
    def device_ue_legacy(self):
        """DRAGON QUEST XI S keeps its shaders inline in the cooked packages of four version 4 paks whose files are LZ5 2.0 blocks (13.8 GB, 24 GB decoded), and only the game's own
        LZ5_decompress_safe decodes them. Every LZ5 file goes to the device in grouped jobs (hle_oodle.c ue_group_job, "DMOG": one group per file, its blocks as records) of about UEL_JOB bytes;
        the host decodes each file and sends back only the ones that can hold a shader record (ue_has_shader). They land in <version dir>/ue_legacy/<pak path with / as __>.dec, which
        shader_split.py ue_legacy_decoded reads; an LZ5 file not there holds no shader record"""
        import struct
        todo = [(v, rom, dst) for v, rom, dst in self.uel_roots() if not self.uel_stamp_ok(rom, dst)]
        if not todo: return
        PROG.add(1); PROG.stage('UE legacy decode', step='the files only the game decodes (LZ5, Oodle)')
        tmp = self.work / 'tmp/uel'; kept_all = files_all = 0
        for v, rom, dst in todo:
            out = dst.with_name(dst.name + '.partial'); nsp.rmtree(out); out.mkdir(parents=True)
            inline = uepak.inline_paks(str(rom))
            for pp in sorted(rom.rglob('*.pak')):
                with open(pp, 'rb') as f: ver = uepak.pak_version(f)
                if ver != 4 and str(pp) not in inline: continue
                pk = uepak.Pak(str(pp), uepak.file_key(str(pp))); rel = pp.relative_to(rom).as_posix()   # file_key: encrypted files, open index (Security Breach)
                # The files only the game decodes: LZ5 in DRAGON QUEST XI S's version 4 paks, Oodle in an inline version 11 pak (Five Nights at Freddy's: Security Breach, uepak
                # _inline_candidate); for version 4 legacy_shader_entries is every file, for an inline version 11 pak the cooked packages and the global shader cache
                ents = {n: e for n, e in pk.legacy_shader_entries() if e['method'] and e['method'] not in uepak.ZLIB}
                names = sorted(ents)
                if not names: pk.f.close(); continue
                kept, df = 0, open(out / (rel.replace('/', '__') + '.dec'), 'wb')   # written as the files come back, the count last
                df.write(b'DULD' + struct.pack('<QI', pp.stat().st_size, 0))
                with pk.f, df:
                    i = 0
                    while i < len(names):
                        nsp.rmtree(tmp); tmp.mkdir(parents=True); job, jout, size, batch = tmp / 'job.bin', tmp / 'job.out', 0, []
                        with open(job, 'wb') as jf:
                            jf.write(b'DMOG' + struct.pack('<I', 0))
                            while i < len(names) and (not batch or size < self.UEL_JOB):
                                e = ents[names[i]]; left = e['raw']
                                if e['encrypted'] and not pk.key: raise BuildError(f'{rel}: {names[i]} is encrypted in the pak')
                                jf.write(struct.pack('<I', len(e['blocks'])))
                                for s0, n in e['blocks']:
                                    k = min(left, e['block_size']); left -= k
                                    jf.write(struct.pack('<II', n, k) + pk.read_at(e['off'] + s0, n, e['encrypted'])); size += n
                                batch.append(names[i]); i += 1
                            jf.seek(4); jf.write(struct.pack('<I', len(batch)))
                        PROG.set(step=f'{v}: {rel}: {i:,} of {len(names):,} files on the device')
                        self.device_oodle_job(job, jout)
                        with open(jout, 'rb') as r:
                            if r.read(4) != b'DMOR' or struct.unpack('<I', r.read(4))[0] != len(batch): raise BuildError("the game's LZ5 decoder on the device answered for other files than it was given")
                            for nm in batch:
                                n = struct.unpack('<I', r.read(4))[0]
                                if n == 0xffffffff: continue
                                if n != ents[nm]['raw']: raise BuildError(f"the game's LZ5 decoder on the device failed on {rel}#{nm} (see {self.logs / 'android_oodle_job.log'})")
                                b = r.read(n)
                                if len(b) != n: raise BuildError(f"the game's LZ5 decoder on the device returned a truncated result for {rel}#{nm}")
                                e = nm.encode('utf-8'); df.write(struct.pack('<H', len(e)) + e + struct.pack('<I', n)); df.write(b); kept += 1
                        nsp.rmtree(jout)
                    df.seek(12); df.write(struct.pack('<I', kept))
                say(f'{v}: {rel}: {len(names):,} files decoded on the device, {kept:,} can hold shaders')
                kept_all += kept; files_all += len(names)
            (out / 'stamp').write_text(self.uel_stamp(rom), encoding='utf-8')
            nsp.swap_in(out, dst)
        nsp.rmtree(tmp)
        PROG.end(f'{files_all:,} files decoded on the device, {kept_all:,} can hold shaders')

    def device_oodle_job(self, job, out, bnsh=False):
        """One Oodle job file (hle_oodle.c: "DMOJ" records) decoded on the device into out ("DMOR"); the job file is removed. The host as an executable and the rewritten modules
        go to the device once a port (device_oodle_end removes them). bnsh: only the entries that hold a BNSH shader come back (DM_OODLE_JOB_BNSH)"""
        if getattr(self, 'ue_mac', False) and not bnsh and Path(job).open('rb').read(4) == b'DMOJ': return self.mac_oodle_job(job, out)
        adb = getattr(self, 'oodle_adb', None)
        if not adb:
            adb = Adb(self.tools['adb'], self.o.device or self.cfg.get('device'), log=say); adb.pick()
            host = self.aw / ('host-debug' if self.o.debug else 'host')   # the host stage's own folder: its objects serve both
            PROG.set(step="building the host as a tool for the game's Oodle decoder")
            nsp.run([PY, DM / 'android/build.py', '--game', self.g.id, '--ndk', self.tools['ndk'], '--out', host, '--exe', '--jobs', str(self.o.jobs)] + ([] if self.o.debug else ['--release']),
                    self.logs / 'android_oodle_host.log', env=self.env)
            adb.shell(f'rm -rf {self.ODEV}; mkdir -p {self.ODEV}/mods', check=False)
            adb.push_file(host / 'dmhost', f'{self.ODEV}/dmhost'); adb.push_tree(self.patched, f'{self.ODEV}/mods')
            self.oodle_adb = adb
        adb.push_file(job, f'{self.ODEV}/job.bin'); nsp.rmtree(job)
        # (the device's timeout ends the decoder before adb gives up, so no decoder is left running and holding memory on the device)
        r = adb.shell(f'chmod 755 {self.ODEV}/dmhost; cd {self.ODEV} && rm -f job.bin.out && DM_OODLE_JOB={self.ODEV}/job.bin{" DM_OODLE_JOB_BNSH=1" if bnsh else ""} timeout 3300 ./dmhost mods '
                      f'> job.log 2>&1; echo "exit $?"; grep -a -e DM_OODLE_JOB -e RED -e FATAL -e CRASH job.log | tail -8', timeout=3600)   # FATAL/CRASH: why it ended (#670)
        (self.logs / 'android_oodle_job.log').write_text(r, encoding='utf-8')
        if 'exit 0' not in r: raise BuildError(f"the game's Oodle decoder on the device failed (see {self.logs / 'android_oodle_job.log'})")
        adb.run('pull', f'{self.ODEV}/job.bin.out', str(out), timeout=1800)
        adb.shell(f'rm -f {self.ODEV}/job.bin {self.ODEV}/job.bin.out', check=False)

    def mac_oodle_job(self, job, out):
        """device_oodle_job's answer from the Mac host (uepak.OodleHost, one process a port, ended by device_oodle_end): the same "DMOR" file, so device_ue's rounds do not care
        where the decoder ran. A stream the decoder refuses is written with no bytes, as the device does; a host that ended stops the port"""
        import struct
        if not getattr(self, 'oodle_host', None):
            PROG.set(step="building the Mac host for the game's Oodle decoder")
            e = self.mac_oodle(); self.oodle_host = uepak.OodleHost(e['DM_OODLE_HOST'], e['DM_OODLE_MODULES'], self.env)
        with open(job, 'rb') as f, open(out, 'wb') as o:
            n = struct.unpack('<4sI', f.read(8))[1]; o.write(b'DMOR' + struct.pack('<I', n))
            for _ in range(n):
                cl, rl = struct.unpack('<II', f.read(8)); comp = f.read(cl)
                try: b = self.oodle_host(comp, rl)
                except ValueError as e:
                    if self.oodle_host.ended: raise BuildError(f"the game's Oodle decoder in the Mac host failed: {e}") from e
                    b = b''
                o.write(struct.pack('<I', len(b)) + b)
        nsp.rmtree(job)

    # ---- Unreal Engine shader code archives decoded with the game's own Oodle on the device or in the Mac host (the Mac does it in decode_ue_shaders) ----
    UE_ROUNDS = 4
    def device_ue(self):
        """Unreal Engine keeps its shaders in shader code archives that only the game's own Oodle decodes: in its paks (version 11; each shader Oodle-compressed, Octopath Traveler 0), or
        in IoStore containers (Unreal Engine 5.6, FINAL FANTASY RESONANCE: shader libraries whose shader groups are Oodle-compressed as wholes, 5,919 groups in 64 KB container blocks
        that are stored). uepak.job reads both through a decoder it calls one stream at a time; on the Mac that is the host over a pipe (OodleHost), which adb cannot carry (its stdin is
        not binary-safe on Windows, and a forward reset when both directions were busy). Here it runs in rounds instead: uepak.job runs with a decoder that answers from the
        streams decoded so far and notes the others (answering zeros, so a stream that depends on one noted is noted only in a later round, with its real bytes, and a read that
        fails on the zeros ends the round); the noted ones go to the device as one job (device_oodle_job), and the next round runs. A round that notes nothing has decoded everything;
        its per-shader Oodle job (paks) goes to the device as well (a Mac with Apple silicon answers both in the Mac host: mac_oodle_job), and the decoded archives land in <version dir>/ue_shaders, where the split reads them, with the NSP script's stamp"""
        import hashlib
        import struct
        todo = {v: self.dirs[v] for v in self.versions if not ((self.dirs[v] / 'ue_shaders/stamp').exists() and (self.dirs[v] / 'ue_shaders/stamp').read_text() == nsp.ue_stamp(self.dirs[v]))}
        if not todo: return
        PROG.add(1); PROG.stage('UE shader decode', step='the shader code archives')
        tmp = self.work / 'tmp/ue'; total = 0
        for v, d in todo.items():
            cache, jd = {}, tmp / f'job_{v}'
            for rnd in range(self.UE_ROUNDS):
                want = {}
                def dec(comp, n):
                    k = (hashlib.sha1(comp).digest(), n)
                    if k in cache: return cache[k]
                    want.setdefault(k, bytes(comp)); return bytes(n)
                nsp.rmtree(jd); PROG.set(step=f'{v}: the shader code archives (round {rnd + 1})')
                try: listing, n = uepak.job(str(d / 'RomFS'), str(d / 'ExeFS/main'), str(jd), decode=dec)
                except (ValueError, struct.error, IndexError) as e:
                    if not want: raise BuildError(f'{v}: the Unreal shader code archives do not read: {e}') from e
                if not want: break
                job, out = tmp / 'round.job', tmp / 'round.out'
                with open(job, 'wb') as f:
                    f.write(b'DMOJ' + struct.pack('<I', len(want)))
                    for (_, raw), comp in want.items(): f.write(struct.pack('<II', len(comp), raw) + comp)
                PROG.set(step=f"{v}: {len(want):,} Oodle streams with the game's decoder (round {rnd + 1})")
                self.device_oodle_job(job, out)
                b = out.read_bytes(); nsp.rmtree(out)
                if b[:4] != b'DMOR' or struct.unpack_from('<I', b, 4)[0] != len(want): raise BuildError("the game's Oodle decoder on the device answered for other streams than it was given")
                o, got = 8, 0
                for k in want:
                    ln = struct.unpack_from('<I', b, o)[0]; o += 4
                    if ln == k[1]: cache[k] = b[o:o + ln]; got += 1   # a stream decoded from zeros fails (0) and is asked for again with its real bytes
                    o += ln if ln != 0xffffffff else 0
                say(f'{v}: round {rnd + 1}: {got:,} of {len(want):,} Oodle streams decoded')
                if not got: raise BuildError(f"{v}: the game's Oodle decoder on the device decoded none of {len(want):,} streams (see {self.logs / 'android_oodle_job.log'})")
            else: raise BuildError(f'{v}: the Unreal shader code archives still need Oodle streams after {self.UE_ROUNDS} rounds')
            if not listing: raise BuildError(f'the RomFS has Unreal paks, but none under {d / "RomFS"} holds a shader code archive: where the shaders are has to be found first')
            if n:   # Oodle-compressed shaders in the paks' archives (Octopath Traveler 0): uepak.job's own job file
                PROG.set(step=f"{v}: {n:,} shaders with the game's decoder")
                self.device_oodle_job(jd / 'oodle.job', jd / 'oodle.job.out')   # (finish reads job.json and the output only)
            out = d / 'ue_shaders.partial'; nsp.rmtree(out)
            uepak.finish(str(jd), str(out)); (out / 'stamp').write_text(nsp.ue_stamp(d))
            nsp.swap_in(out, d / 'ue_shaders'); nsp.rmtree(jd)
            say(f'{v}: ' + '; '.join(f'{x["name"]} {x["shaders"]:,} shaders' + (f' ({x["compression"]})' if x.get('compression') else '') for x in listing))
            total += n + sum(x['shaders'] for x in listing if x['compression'] == 'IoStore, decoded')
        nsp.rmtree(tmp)
        PROG.end(f'{total:,} shaders decoded')
    def device_oodle_end(self):
        if getattr(self, 'oodle_host', None): self.oodle_host.close(); self.oodle_host = None
        adb = getattr(self, 'oodle_adb', None)
        if not adb: return
        self.oodle_adb = None
        try: adb.shell(f'rm -rf {self.ODEV}', check=False)
        except AdbError as e: say(f'the Oodle decoder left on the device ({e}): {self.ODEV}')

    def mac_oodle(self):
        """The game's own Oodle decoder in the Mac host (hle_oodle.c DM_OODLE_SERVE over a pipe), so a port on macOS needs no device: the split gives each Oodle entry of a
        GFPAK / Trinity file to this process while it scans the pack. DM_OODLE_HOST is the host built for this profile; DM_OODLE_MODULES the modules patched for it (not the
        Android build's patched_<version>: its layout and TLS stubs are the device's, and the Mac host refuses them). Both are built once into the build folder and reused."""
        hd = self.aw / 'mac-host'; hd.mkdir(parents=True, exist_ok=True)
        host = nsp.build_mac_host(NXNATIVE, hd / 'dmhost', self.env, self.logs, self.g)
        mods = self.aw / f'patched_{self.pkg_ver}-mac'   # beside the Android build's patched_<version>: the rewrite's reuse key does not include the target
        nsp.rewrite(PY, NXNATIVE, self.game / 'ExeFS', mods, self.env, self.logs, self.g)   # no DM_TARGET: the Mac host loads the iOS layout
        say(f'the game\'s own Oodle decoder runs in the Mac host ({host}): no device is needed for this port')
        return {'DM_OODLE_HOST': str(host), 'DM_OODLE_MODULES': str(mods)}

    def device_ue3(self):
        """Decode indexed UE3 package regions in bounded jobs, publishing only complete output."""
        import struct, zlib
        def digest(path):
            h = hashlib.sha256()
            with open(path, 'rb') as f:
                for b in iter(lambda: f.read(1 << 20), b''): h.update(b)
            return h.hexdigest()
        for v, packages in self.ue3_packages.items():
            if not packages: continue
            root = self.dirs[v] / 'RomFS'
            dest = self.dirs[v] / 'ue3_shader_cache'
            inputs = [(p.relative_to(root).as_posix(), digest(p), n) for p, (n, _, _) in packages]
            key = nsp.fingerprint('ue3-wide-cache-v2', inputs,
                                  ('files', [Path(__file__), DM / 'gfx/tools/ue3.py', DM / 'android/build.py'] + sorted((DM / 'host').glob('*.c')) + sorted(self.patched.glob('*.patched.bin'))))
            stamp = dest / 'stamp.json'
            if stamp.is_file():
                saved = json.loads(stamp.read_text(encoding='utf-8'))
                if saved.get('format') == 2 and saved['key'] == key and [r for r, _ in saved['files']] == [r for r, _, _ in inputs] and all((dest / r).is_file() and digest(dest / r) == h for r, h in saved['files']): continue
            if not self.tools.get('adb'): raise BuildError(f'UE3 package decoding needs adb and an Android device: {NO_ADB}')
            out = dest.with_name(dest.name + '.partial')
            nsp.rmtree(out); out.mkdir(parents=True)
            tmp = self.work / 'tmp/ue3'; nsp.rmtree(tmp); tmp.mkdir(parents=True)
            pending, total = [], 0
            def flush():
                nonlocal pending, total
                if not pending: return
                job, result = tmp / 'job.bin', tmp / 'job.out'
                with job.open('wb') as f:
                    f.write(b'DMOJ' + struct.pack('<I', len(pending)))
                    for target, data, raw in pending: f.write(struct.pack('<II', len(data), raw) + data)
                self.device_oodle_job(job, result)
                with result.open('rb') as f:
                    if f.read(8) != b'DMOR' + struct.pack('<I', len(pending)): raise BuildError('UE3 decoder returned the wrong record count')
                    for target, _, raw in pending:
                        word = f.read(4)
                        if len(word) != 4 or struct.unpack('<I', word)[0] != raw: raise BuildError(f'UE3 decoder failed for {target}')
                        data = f.read(raw)
                        if len(data) != raw: raise BuildError(f'UE3 decoder returned a short block for {target}')
                        with target.open('ab') as dst: dst.write(data)
                    if f.read(1): raise BuildError('UE3 decoder returned trailing bytes')
                result.unlink(); pending, total = [], 0
            for path, (size, prefix, blocks) in packages:
                target = out / path.relative_to(root)
                target.parent.mkdir(parents=True, exist_ok=True)
                with path.open('rb') as src:
                    with target.open('wb') as dst: dst.write(src.read(prefix))
                    for off, stored, raw in blocks:
                        src.seek(off); data = src.read(stored)
                        if len(data) != stored: raise BuildError(f'{path}: short UE3 block')
                        if stored == raw:
                            flush()
                            with target.open('ab') as dst: dst.write(data)
                        elif len(data) >= 2 and data[0] & 15 == 8 and data[0] >> 4 <= 7 and int.from_bytes(data[:2], 'big') % 31 == 0:
                            flush()
                            decoded = zlib.decompress(data)
                            if len(decoded) != raw: raise BuildError(f'{path}: UE3 zlib block size mismatch')
                            with target.open('ab') as dst: dst.write(decoded)
                        else:
                            if data[0] not in (0x8c, 0xcc): raise BuildError(f'{path}: unsupported UE3 compression header {data[:2].hex()}')
                            if raw > 16 << 20 or stored > 16 << 20: raise BuildError(f'{path}: UE3 block exceeds the 16 MiB job limit')
                            if total + raw > 16 << 20: flush()
                            pending.append((target, data, raw)); total += raw
            flush()
            for r, _, size in inputs:
                if (out / r).stat().st_size != size: raise BuildError(f'{r}: UE3 cache size mismatch')
            files = [(r, digest(out / r)) for r, _, _ in inputs]
            (out / 'stamp.json').write_text(json.dumps({'format': 2, 'key': key, 'files': files}), encoding='utf-8')
            nsp.swap_in(out, dest); nsp.rmtree(tmp)
            say(f'{v}: decoded {len(files):,} UE3 packages')

    # ---- 60 fps (--fps60): the profile's own cap (fps_target: frame-step stubs or hle_fpslock.c's rows) or code cuts (FPS60 in its patches.py), else the community's FPSLocker config of the build ----
    def fps_unlock(self):
        self.fps_env, self.fps_files = [], {}
        self.env.pop('DM_PATCHES_EXTRA', None)
        if not self.o.fps60: return
        PROG.stage('60 fps', step='the game profile')
        if self.g.get('fps_ceiling', '0') != '0':   # a game that runs at 60 on the Switch, held at 30 by default: the ceiling lifted (android/gfx_vk_present.c dm_fps_ceiling)
            self.fps_env = ['DM_FPS_CEILING=0']; PROG.end('the game profile\'s 30 fps ceiling lifted (fps_ceiling)'); return
        if self.g.get('fps_target', '0') != '0':
            self.fps_env = ['DM_FPS_TARGET=60']; PROG.end('the game profile\'s own frame-rate cap (fps_target), at 60'); return
        img, bid = fpslocker.nso_image(self.game / 'ExeFS/main')
        d = self.aw / 'fpslock'; d.mkdir(exist_ok=True)
        cuts = profile_fps60(self.g.id, bid)
        if cuts:   # the profile's own code bytes for 60 (FPS60 in its patches.py): the rewriter's cuts, as an FPSLocker config's below. The game itself then asks for 60 and one vsync a frame
            (d / 'patches.py').write_text(fpslocker.cuts_file(bid, cuts, f'the game profile\'s FPS60 table (dm/games/{self.g.id}/patches.py)'), encoding='utf-8', newline='\n')
            self.env['DM_PATCHES_EXTRA'] = str(d / 'patches.py')
            PROG.end(f'the game profile\'s own 60 fps patch, {len(cuts)} code cut(s)'); return
        src = fpslocker.url(self.g.id, bid); cache = d / f'{bid[:16].upper()}.yaml'
        PROG.set(step='fetching the FPSLocker-Warehouse config')
        try: text = fpslocker.fetch(self.g.id, bid)
        except OSError as e:
            if not cache.is_file(): say(f'[RED] 60 fps: {src} could not be fetched ({e}): no FPSLocker config applied; built-in profile patches are unaffected'); PROG.end('external config not fetched; built-in patches unaffected'); return
            text = cache.read_text(encoding='utf-8'); say(f'[RED] 60 fps: {src} could not be fetched ({e}): using the copy fetched before')
        if text is None:
            nsp.rmtree(cache); say(f'60 fps: FPSLocker-Warehouse has no config for main build {bid[:16].upper()}: no FPSLocker config applied; built-in profile patches are unaffected'); PROG.end('no external config for this build; built-in patches unaffected'); return
        cache.write_text(text, encoding='utf-8')
        try: tsv, cuts = fpslocker.convert(text, img, bid, src)
        except fpslocker.Refused as e: say(f'[RED] 60 fps: {src} cannot be applied ({e}): no FPSLocker config applied; built-in profile patches are unaffected'); PROG.end('external config not applicable; built-in patches unaffected'); return
        (d / 'fpslock.tsv').write_text(tsv, encoding='utf-8', newline='\n')
        if cuts:   # code bytes: the rewriter's cuts, applied before it rewrites main (patch_nso.py DM_PATCHES_EXTRA; part of the rewrite's reuse key)
            (d / 'patches.py').write_text(fpslocker.patches_py(bid, cuts, src), encoding='utf-8', newline='\n'); self.env['DM_PATCHES_EXTRA'] = str(d / 'patches.py')
        # FPSLocker paces the presents for its target itself, whatever interval the game asks for, so its configs leave the game's interval alone: presents follow the display (present_interval display)
        self.fps_env = ['DM_FPS_TARGET=60', f'DM_FPS_LOCKS={datapack.files_folder(self.package)}/fpslock.tsv', 'DM_PRESENT_INTERVAL=display']
        self.fps_files = {'fpslock.tsv': d / 'fpslock.tsv'}
        n = tsv.count('\n') - 3
        say(f'60 fps: FPSLocker-Warehouse config {src}, by masagrator and contributors: {n} memory write(s)' + (f', {len(cuts)} code cut(s)' if cuts else ''))
        PROG.end(f'{n} memory write(s)' + (f', {len(cuts)} code cut(s)' if cuts else ''))

    # ---- the player's mods (--mod): code patches as the rewriter's cuts, RomFS files as a layer over the game's (porter/mods.py) ----
    def user_mods(self):
        self.mod_romfs = []
        if not self.o.mods: return
        PROG.stage('mods', step=f'{len(self.o.mods)} mod(s)')
        extra = self.env.get('DM_PATCHES_EXTRA', '')
        r = mods.prepare(self.o.mods, self.game / 'ExeFS', self.g.words('modules'), self.g.id, self.aw / 'usermods', extra)
        if r.patches: self.env['DM_PATCHES_EXTRA'] = os.pathsep.join(filter(None, (extra, str(r.patches))))   # after the 60 fps config's (part of the rewrite's reuse key)
        self.mod_romfs = r.romfs; self.result['mods'] = r.summary
        PROG.end('; '.join(s.removeprefix('mod ') for s in r.summary))

    # ---- rewrite: patch_nso.py for the Android host's thread slots ----
    def rewrite(self):
        self.patched = self.aw / f'patched_{self.pkg_ver}'   # beside, not over, an iOS build's patched_<version>: the rewrite's reuse key does not include the target
        nsp.rewrite(PY, NXNATIVE, self.game / 'ExeFS', self.patched, dict(self.env, DM_TARGET='android'), self.logs, self.g)
        if self.derived or self.provisional:   # the keys that need the rewritten modules (upstream's provisional steps)
            nsp.provisional_prep(PY, NXNATIVE, self.env, self.logs, self.g)
            self.g = nsp.refine_after_rewrite(self.g, self.game, self.patched)
            if self.provisional and profile_guess.heap_check_needed(self.game / 'ExeFS') and not nsp.heap_checked(self.g):
                say('[RED] no heap check: it boots the game in the Mac host; the provisional profile keeps its guessed heap keys')

    # ---- shaders: upstream's split, then SPIR-V for the Vulkan backend ----
    def shaders(self):
        if getattr(self, 'gl', False):   # an OpenGL ES game: the driver compiles its shaders on the device
            self.dmsv = None
            for st in ('shader split', 'Vulkan shaders'): PROG.stage(st); PROG.end('none: the game renders with OpenGL ES')
            return
        sv = self.versions
        pkg = self.work / 'shader' / 'pkg'
        try:
            if getattr(self, 'ue3_why', ''): self.device_ue3()
            if getattr(self, 'glslc_why', ''): self.device_glslc()
            if getattr(self, 'uel_why', ''): self.device_ue_legacy()   # legacy Unreal paks with LZ5 blocks (ue_legacy_decode device), decoded on the device into <version dir>/ue_legacy
            if getattr(self, "ue_why", ""): self.device_ue()   # Unreal's shader code archives, decoded on the device into <version dir>/ue_shaders before the split reads them
            if any(nsp.tt_archives(self.dirs[v]) for v in sv):   # TT Games' archives (.DATNX, .pkdswitch), decoded on this computer into <version dir>/tt_shaders (dm/tools/tt_dat)
                PROG.add(1); PROG.stage('TT archive shaders', step='decoding the archives')
                n = nsp.decode_tt_shaders(NXNATIVE, [self.dirs[v] for v in sv], self.work, self.env, self.logs, bool(self.provisional))
                PROG.end(f'{n} version(s) decoded' if n else 'reused (archives unchanged)')
            nsp.split_shaders(PY, NXNATIVE, [self.dirs[v] / 'RomFS' for v in sv], [self.dirs[v] / 'ExeFS/main' for v in sv], pkg, self.env, self.logs, self.g, bool(self.derived or self.provisional),
                               oodle=((self.mac_oodle if getattr(self, 'oodle_mac', False) else self.device_oodle) if getattr(self, 'oodle_why', '') else None),   # Oodle-compressed archives: the game's own decoder, in the Mac host on a Mac and on the device otherwise
                               aoc=self.aoc)   # DLC with shaders of its own (Xenoblade Chronicles 3's archives)
        finally: self.device_oodle_end()
        self.dmsv = self.aw / 'shaders.dmsv'; kf = self.aw / 'shaders.dmsv.key'; cap = self.aw / 'captured_shaders'
        PROG.stage('Vulkan shaders', step='building the translator')
        xlate, xkey = self.translator()
        PROG.set(step='checking the inputs')
        def input_key():
            return nsp.fingerprint(nsp.package_key(pkg), ('files', [DM / 'android/tools' / name for name in ('shader_vk.py', 'dmsv.py', 'shader_products.py', 'spv_module.py', 'spv_builder.py', 'spv_half.py', 'spv_precise.py', 'spv_texture_offsets.py')] + nsp.tool_files(NXNATIVE)),
                                   ('files', nsp.profile_files(self.g)), xkey, product_cache.inventory(Path(xlate).parent),
                                   next((v.split('=', 1)[1] for v in reversed(self.ap.env) if v.startswith('DM_SHADER_CBUF_BOUNDS=')), '0'),
                                   ('files', sorted(cap.glob('*.bin'))))
        key = input_key()
        published_report = Path(str(self.dmsv) + '.report.json')
        if (note := product_cache.reused(kf, key, self.dmsv, companions=(published_report,))) is not None:
            PROG.end(f'{note}, reused (inputs unchanged)'); return
        tmp = self.dmsv.with_name('shaders.dmsv.partial'); nsp.rmtree(tmp)
        report = Path(str(tmp) + '.report.json'); nsp.rmtree(report)
        def line(s):
            if p := shader_progress(s): PROG.set(step=p[0], done=p[1], total=p[2], note=p[3])   # the export's own count: the stage shows how far it has come
            elif m := re.match(r'(translating|compressing) (\d+) shaders', s): PROG.set(step=f'{m.group(1)} {int(m.group(2)):,} shaders')   # compressing: the bundle's SPIR-V (dmsv.py)
            elif s.startswith('[RED] '): say(s)
        nsp.run([PY, DM / 'android/tools/shader_vk.py', pkg, tmp, '--jobs', str(self.o.jobs), '--dotnet', self.tools['dotnet'], '--xlate', xlate, '--capture', cap, '--report', report],
                self.logs / 'android_shaders.log', env=self.env, on_line=line)
        import shader_products
        try:
            count, expected, complete = shader_products.check_bundle(tmp, json.loads(report.read_text(encoding='utf-8')))
            if input_key() != key: raise ValueError('shader inputs changed during export; port again')
        except (OSError, ValueError, TypeError, KeyError) as e:
            raise BuildError(f'invalid shader export: {e} (see {self.logs / "android_shaders.log"})') from e
        if count == 0: raise BuildError(f'no shader translated (see {self.logs / "android_shaders.log"})')
        note = f'{count:,} of {expected:,} shaders, {tmp.stat().st_size / 2**20:,.0f} MB'
        # Unsupported shaders are deterministic for these inputs; retain their report on reuse.
        if not complete:
            note += f', {expected - count:,} failed (see shaders.dmsv.report.json)'
            say('[RED] ' + note)
        nsp.swap_in(tmp, self.dmsv)
        report.replace(published_report)
        product_cache.stamp(kf, key, self.dmsv, note, complete=complete, companions=(published_report,))
        PROG.end(note)
        for d in (self.work / 'tmp').glob('shvk_*'): nsp.rmtree(d)   # the translator's work folders

    def pull_captures(self):
        """Shaders whose code no game file holds: the app saves each one the bundle lacks on the device (gfx_vk_shader.c vk_shader_missing), and they are
        pulled here into <build folder>/android/captured_shaders, kept from port to port, for shader_vk.py to translate into the bundle (Xenoblade Chronicles 3: effect and model shaders).
        Whenever adb can reach the device, also for a port that does not install (the GUI ports first and installs with its own button, issue #512). A device that cannot be
        reached leaves the captures already pulled, and a port without --install needs no device, so it does not mention one that is not connected"""
        if not self.tools.get('adb'): return   # optional for a port that does not install (toolchain.require)
        adb = Adb(self.tools['adb'], self.o.device or self.cfg.get('device'), log=say)
        try:
            adb.pick()
            got = adb.pull_new(f'{datapack.files_folder(self.package)}/captured_shaders', self.aw / 'captured_shaders', pattern=lambda n: re.fullmatch(r'[0-9a-f]{16}\.bin', n))
        except AdbError as e:
            if self.o.install or 'no device connected' not in str(e): say(f'shaders captured on the device not pulled ({e})')
            return
        if got: say(f'{len(got)} shader(s) missing from the bundle, captured on the device: {" ".join(n[:16] for n in got)}')

    def translator(self):
        """The shader translator (dm/gfx/tools/dmsh_xlate over dm/third_party/ryujinx) built from the repository's source with the player's .NET SDK, once for every game,
        in <user dir>/tools/dmsh_xlate: (dmsh_xlate.dll, the source's key). Not the iOS chain's prebuilt dm/gfx/tools/dmsh_xlate_bin, which only a Mac can rebuild
        (its lock fingerprints Apple's Metal compiler): Android takes a translator fix as soon as it is in the source"""
        return build_translator(self.tools['dotnet'], self.env, self.logs)

    # ---- host: the Android host built for this profile with the player's NDK ----
    def host(self):
        PROG.stage('host', step=f'NDK {self.tools["ndk"].name}')
        out = self.aw / ('host-debug' if self.o.debug else 'host')
        nsp.run([PY, DM / 'android/build.py', '--game', self.g.id, '--ndk', self.tools['ndk'], '--out', out, '--lib', '--jobs', str(self.o.jobs)] + ([] if self.o.debug else ['--release'])
                + (['--adrenotools'] if self.o.vulkan_driver else []), self.logs / 'android_host.log', env=self.env)
        self.so = out / 'libdmhost.so'
        if not self.so.is_file(): raise BuildError(f'build.py made no {self.so}')
        ph = out / 'gen' / self.g.id / 'game_profile.h'   # the profile the host was built from, for the data pack (porter host compares it with its checkout's)
        self.profile_h = hashlib.sha256(ph.read_bytes()).hexdigest() if ph.is_file() else None
        PROG.end(f'{self.so.stat().st_size / 2**20:.1f} MB')

    # ---- apk: the host as a NativeActivity app, signed with the player's key ----
    def apk(self):
        PROG.stage('APK')
        stem = app_stem(self.g, self.app_name)
        self.apk_path = self.o.out / f'{stem}.apk'; self.o.out.mkdir(parents=True, exist_ok=True)
        icon = self.icon()
        code = version_code(self.pkg_ver, self.o.vercode_offset)
        if self.o.vercode_offset: say(f'versionCode {code} ({self.pkg_ver} + 1 + offset {self.o.vercode_offset})')
        external = self.external_activity() if self.o.external_display or self.o.native_keyboard else []
        driver = self.o.vulkan_driver
        if driver and driver.name != driver_lib_name(driver):   # packed under a lib*.so name (driver_lib_name), copied beside the host library
            driver = self.so.parent / driver_lib_name(driver); shutil.copyfile(self.o.vulkan_driver, driver)
            say(f'--vulkan-driver: {self.o.vulkan_driver.name} is packed as {driver.name} (Android extracts only lib*.so libraries)')
        nsp.run([PY, DM / 'android/apk/mkapk.py', self.so, self.apk_path, paths.signing_key(), '--package', self.package, '--label', self.app_name, '--lib', 'dmhost',
                 '--version-code', str(code), '--version-name', self.display]
                + (['--landscape'] if self.ap.landscape else []) + icon + self.theme() + self.ui_font() + external + ([] if self.o.debug else ['--release'])
                + (['--game-mode-performance'] if getattr(self, 'gl', None) is False else [])   # only NVN implements the mode's pacing policy; GL keeps OEM interventions
                + (['--wake-lock'] if self.local_play() else [])   # WAKE_LOCK only in a port with local play (the Wi-Fi lock, lan_android.c)
                + [a for f in ([driver] + [self.so.parent / n for n in ADRENOTOOLS_LIBS] if driver else []) for a in ('--extra-so', str(f))],
                self.logs / 'android_apk.log', env=self.env)
        self.result['apk'] = str(self.apk_path)
        PROG.end(f'{self.apk_path.name}, {self.apk_path.stat().st_size / 2**20:.1f} MB')

    def local_play(self):
        """Whether the port has local play over the LAN: DM_LAN as the profile's env rows set it (the last row wins), else settings.tsv's default"""
        v = settings_registry.load()['DM_LAN'].default
        for r in self.ap.env:
            k, eq, x = r.partition('=')
            if eq and k == 'DM_LAN': v = x
        return v == '1'

    def external_activity(self):
        javac = shutil.which('javac')
        roots = toolchain._sdk_roots()
        platforms = [p for root in roots for p in (root / 'platforms').glob('android-*/android.jar')]
        d8s = [p for root in roots for p in (root / 'build-tools').glob('*/d8' + ('.bat' if os.name == 'nt' else ''))]
        def version(p): return tuple(int(x) for x in re.findall(r'\d+', p.parent.name))
        if not javac or not platforms or not d8s:
            raise BuildError('--external-display / --native-keyboard needs javac and an Android SDK with a platform and build-tools (set ANDROID_HOME)')
        platform, d8 = max(platforms, key=version), max(d8s, key=version)
        out = self.aw / 'external-activity'; classes, dex = out / 'classes', out / 'dex'
        shutil.rmtree(out, ignore_errors=True); classes.mkdir(parents=True); dex.mkdir()
        sources = sorted((DM / 'android/java/org/nx2a').glob('*.java'))
        nsp.run([javac, '-source', '8', '-target', '8', '-classpath', platform, '-d', classes, *sources], self.logs / 'android_external_java.log', env=self.env)
        nsp.run([d8, '--min-api', '29', '--lib', platform, '--output', dex, *sorted(classes.rglob('*.class'))], self.logs / 'android_external_dex.log', env=self.env)
        activity = 'KeyboardExternalActivity' if self.o.native_keyboard else 'ExternalActivity'
        return ['--dex', dex / 'classes.dex', '--activity', 'org.nx2a.' + activity if self.o.external_display else 'org.nx2a.GameActivity']

    def theme(self):
        """The on-screen gamepad's theme: only the game's own pack goes in the APK (dm/android/themes/themes.tsv maps title IDs to packs; a game with no row
        gets the ergo pack), as assets/overlay/ (theme.tsv and an atlas per layout), which the app reads at its first frame (dm/android/overlay_theme.c)"""
        pack = android_profile.theme(self.g.id)
        files = [pack / 'theme.tsv'] + [pack / f'{lay}.png' for lay in android_profile.LAYOUTS]
        missing = [f.name for f in files if not f.is_file()]
        if missing: say(f'[RED] the gamepad theme {pack.name} has no {", ".join(missing)}: the app draws its gamepad without a theme'); return []
        self.result['theme'] = pack.name; say(f'gamepad theme: {pack.name}')
        return [a for f in files for a in ('--asset', f'overlay/{f.name}={f}')]

    def ui_font(self):
        """The overlay's font (dm/android/overlay_theme.c dm_overlay_font) and, as its license asks, the license files beside it, as assets/font/"""
        return [a for n, f in ui_font_assets().items() for a in ('--asset', f'{n}={f}')]

    def icon(self):
        """mkapk's icon arguments: the game's icon (nx_extract saves the control data's English one as icon.jpg) as a 256 px PNG, and an adaptive icon's layers
        (Android 8+ launchers draw a plain icon small on a white disc): the icon fills the 72 dp the launcher's mask shows, over a blurred copy that fills
        the 108 dp layer. --icon's picture takes the place of the game's, cut to its middle square. [] without Pillow or an icon"""
        src = self.o.icon or next((d / 'icon.jpg' for d in (self.game, self.base) if (d / 'icon.jpg').exists()), None)
        if not src: say('[RED] no game icon in the extraction: the app gets the system\'s default icon'); return []
        try: from PIL import Image, ImageFilter
        except ImportError: say('[RED] no Pillow (pip install pillow): the app gets the system\'s default icon'); return []
        art = Image.open(src).convert('RGB'); side = min(art.size); left, top = (art.width - side) // 2, (art.height - side) // 2
        art = art.crop((left, top, left + side, top + side)); plain, fg, bg = self.aw / 'icon.png', self.aw / 'icon_fg.png', self.aw / 'icon_bg.png'
        art.resize((256, 256), Image.LANCZOS).save(plain)
        layer, shown = 432, 288   # 108 dp and 72 dp at 4 px per dp
        art.resize((layer, layer), Image.LANCZOS).filter(ImageFilter.GaussianBlur(24)).save(bg)
        top = Image.new('RGBA', (layer, layer)); top.paste(art.resize((shown, shown), Image.LANCZOS), ((layer - shown) // 2,) * 2); top.save(fg)
        return ['--icon', plain, '--icon-fg', fg, '--icon-bg', bg]

    # ---- data: the files the app reads from its files folder ----
    def data(self):
        PROG.stage('data pack', step='button-icon font')
        font_env, font_files = self.button_font()
        if self.o.shared_font:   # the host serves it for every shared-font type but the button icons (hle_sdk16.c font_get)
            font_env, font_files = font_env + [f'DM_SHARED_FONT={datapack.files_folder(self.package)}/standard.ttf'], {**font_files, 'standard.ttf': self.o.shared_font}
        dst = self.o.out / f'{app_stem(self.g, self.app_name)}-data'
        romfs, zenv = self.game / 'RomFS', []
        if self.ap.romfs_zstd and romfs.is_dir():   # android.tsv romfs zstd: packed copies of the files that compress, made once into the build folder; the rest stay links to the extraction
            PROG.set(step='compressing the RomFS', done=0, total=1, unit='B')
            nf, npk, raw, out = romfs_pack.pack_tree(romfs, self.aw / 'romfs_zstd' / self.pkg_ver, self.o.jobs, progress=lambda d, t: PROG.set(step='compressing the RomFS', done=d, total=t, unit='B'))
            say(f'RomFS compressed: {npk:,} of {nf:,} files packed, {raw / 2**30:.1f} GB → {out / 2**30:.1f} GB on the device')
            romfs, zenv = self.aw / 'romfs_zstd' / self.pkg_ver, ['DM_ROMFS_ZSTD=1']
        list_files = {}
        if self.ap.romfs_list and (self.game / 'RomFS').is_dir():   # unless android.tsv has romfs_list no: made from the extraction, so a packed file is listed with its original size
            lst = self.aw / datapack.ROMFS_LIST; PROG.set(step='listing the RomFS')
            if romfs_list.write(self.game / 'RomFS', lst): list_files = {datapack.ROMFS_LIST: lst}   # no env.txt row: the installer adds it, only for a RomFS on the SD card (install.py)
            else: say('[RED] no RomFS list: a file name in the RomFS has a tab or a line break; with the RomFS on the SD card the app reads the directories from the file system')
        man = datapack.build(dst, profile=self.ap, version=self.pkg_ver, display=self.display, patched=self.patched, romfs=romfs, shaders=self.dmsv,
                             aoc=self.aoc, sysdata=self.sysdata, romfs_mods=getattr(self, 'mod_romfs', []), language=self.lang, languages=self.languages, package=self.package,
                             env=self.fps_env + font_env + zenv + (['DM_VK_MT_REPLAY=1'] if self.o.mt_replay else [])
                             + (['DM_MENU_BUTTON=0'] if self.o.no_menu_button else []) + ([f'DM_PRESENT_ASPECT={self.o.aspect}'] if self.o.aspect else [])
                             + ([f'DM_VK_DRIVER={driver_lib_name(self.o.vulkan_driver)}'] if self.o.vulkan_driver else []), settings={**self.cfg_settings, **(TOUCH_SETTINGS if self.o.touch else {})} or None,
                             files={**self.fps_files, **font_files, **list_files, **({'vk_pipelines.seed.bin': self.o.pipelines} if self.o.pipelines else {})}, profile_h=getattr(self, 'profile_h', None),
                             progress=lambda what: PROG.set(step=f'linking {what}'))
        self.data_path = dst; self.result['data'] = str(dst)
        PROG.end(f'{man["files"]:,} files, {man["bytes"] / 2**30:.1f} GB')

    def button_font(self):
        """The stand-in for the system's Nintendo extension shared font: the controller-button icons in game text (U+E0E0 = A; Super Mario Bros. Wonder's menus showed '?' without it), which
        the host serves for shared-font type 5 (hle_sdk16.c, DM_SHARED_FONT_EXT). make_ext_font.py draws it, as the Mac and iOS builds do, made again when the tool or the letters change.
        Returns (env.txt rows, pack files); none without fontTools or a letter font, and the icons draw as '?'"""
        letters = next((Path(p) for p in LETTER_FONTS if Path(p).is_file()), None)
        try: import fontTools   # noqa: F401 (make_ext_font.py runs with this Python)
        except ImportError: letters, why = None, 'no fontTools (pip install fonttools)'
        else: why = 'no bold system font for the letters'
        if not letters: say(f'[RED] {why}: the button icons in the game\'s text draw as "?"'); return [], {}
        d = self.aw / 'font'; ttf, kf = d / 'nintendo_ext.ttf', d / 'nintendo_ext.key'
        key = nsp.fingerprint(('files', [DM / 'tools/make_ext_font.py', letters]))
        if not (ttf.is_file() and nsp.reused(kf, key) is not None):
            nsp.rmtree(kf); d.mkdir(parents=True, exist_ok=True)
            nsp.run([PY, DM / 'tools/make_ext_font.py', ttf, letters], self.logs / 'make_ext_font.log', env=self.env)
            kf.write_text(f'{key}\n')
        return [f'DM_SHARED_FONT_EXT={datapack.files_folder(self.package)}/nintendo_ext.ttf'], {'nintendo_ext.ttf': ttf}

    # ---- install (optional) ----
    def install(self):
        install.install(self.apk_path, self.data_path, self.tools['adb'], self.o.device or self.cfg.get('device'), replace_signer=self.o.replace_signer,
                        romfs_at=self.o.romfs_at, romfs_push=self.o.romfs_push)


def emit_result(r):   # the last JSON event of a port (the GUI's done screen); a summary line in the other modes
    if PROG.mode == 'json': PROG._json({'ev': 'result', **r})
