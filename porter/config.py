# The player's settings, kept in <user dir>/config.json: toolchain paths, prod.keys, the output folder, the device. The GUI's setup screen and `porter config` write them;
# command-line options win over them.
# A developer's own defaults go in porter.local.json at the repository's root (git-ignored, as CLAUDE.local.md): the same keys, read over config.json (a value set there
# wins, an empty one leaves config.json's), never written by porter. So one checkout ports with someone's driver, language and pause-menu defaults while the repository,
# and every pull request from it, keeps none of them. A relative path in it is taken from the repository's root
import json, os
from pathlib import Path

from porter.paths import REPO, user_dir

KEYS = {
    'keys': 'path of prod.keys',
    'firmware': "folder of the console's system content files (.nca; a firmware dump's NAND SYSTEM Contents/registered), for games that read system data",
    'ndk': 'Android NDK folder (r27c)',
    'dotnet': 'dotnet executable (.NET SDK 10)',
    'adb': 'adb executable (platform-tools)',
    'out': 'folder for the APK and data pack (empty = the game folder)',
    'device': 'adb serial of the device to install on (empty = the only one connected)',
    'language': 'game language code (empty = English)',
    'turnip': "Mesa's Turnip Vulkan driver (libvulkan_freedreno.so) for profiles with vulkan_driver turnip (empty = tools/turnip)",
    'vulkan_driver': "the driver every port packs when --vulkan-driver is not given: a .so library, or system (empty = the profile's choice)",
    'menu_button': 'on / off: the on-screen menu button (off = --no-menu-button for every port; empty = on)',
    'settings': "the pause menu's first-launch defaults for every port, name=value separated by spaces, over the profile's setting rows (overlay=0 rumble=0 labels=1)",
}
PATHS = ('keys', 'firmware', 'ndk', 'dotnet', 'adb', 'out', 'turnip', 'vulkan_driver')   # resolved from the repository's root when relative in porter.local.json


def path():
    return user_dir() / 'config.json'


def local_path():
    """porter.local.json at the repository's root; NX2A_LOCAL names another (empty: none). With NX2A_HOME (another user folder: the tests) and no NX2A_LOCAL there is none,
    so the checkout's own defaults never reach a test"""
    if (e := os.environ.get('NX2A_LOCAL')) is not None: return Path(e) if e else None
    return None if os.environ.get('NX2A_HOME') else REPO / 'porter.local.json'


def _read(p):
    try: c = json.loads(p.read_text(encoding='utf-8'))
    except (OSError, ValueError): c = {}
    return c if isinstance(c, dict) else {}


def load_own():
    """config.json alone: what the setup screen and `porter config` edit and save"""
    c = _read(path())
    return {k: str(c.get(k) or '') for k in KEYS}


def load_local():
    """porter.local.json's values that are set (relative paths made absolute from the repository's root)"""
    out = {}
    p = local_path()
    for k, v in (_read(p) if p else {}).items():
        if k not in KEYS or v in (None, ''): continue
        v = str(v)
        if k in PATHS and v != 'system' and not (v.startswith('~') or os.path.isabs(v)): v = str(REPO / v)
        out[k] = v
    return out


def load():
    """What a port uses: config.json with porter.local.json over it"""
    return {**load_own(), **load_local()}


def language_choice(configured):
    """A configured language as the GUI's language box holds it: '' for English, 'system', else the code of what a port takes as a code, a locale tag or a name
    (German, de-DE, zh-cn: nsp.language_code); one that is none of these stays as it is"""
    if configured.strip().lower() in ('', 'system'): return configured.strip().lower()
    from porter.upstream import nsp   # here, not at the top: only this needs the engine's tools
    code = nsp.language_code(configured) or configured
    return '' if code == 'en-US' else code


def settings_rows(c):
    """The settings key as a dict (name=value separated by spaces); ValueError on a word without '='"""
    out = {}
    for w in (c.get('settings') or '').split():
        k, eq, v = w.partition('=')
        if not eq or not k: raise ValueError(f'{w!r} is not name=value')
        out[k] = v
    return out


def save(c):
    p = path(); tmp = p.with_suffix('.tmp')
    tmp.write_text(json.dumps({k: c.get(k, '') for k in KEYS}, indent=2), encoding='utf-8'); tmp.replace(p)


def set_value(key, value):
    if key not in KEYS: raise KeyError(f'unknown setting {key!r}: one of {", ".join(KEYS)}')
    c = load_own(); c[key] = value; save(c)
