#!/usr/bin/env python3
# A game profile's Android keys: dm/games/<id>/android.tsv (key <TAB> value, # comments), beside the profile's game.tsv. A profile without one has not been ported to Android.
# Keys (docs/ARCHITECTURE.md "Game profiles on Android"):
#   status       playable | wip (plays, but parts are missing: the game's README.md says which) | boots | experimental
#   tested       <version> <device>: what the status was checked on
#   package      the app's package name (default org.nx2a.t<title ID in lowercase>: a package name's parts start with a letter)
#   app          <N> <package> <name>: one of several games in one program, which its own menu chooses between, as an app of its own (porter port --program N); app<N>.py beside
#                this file holds the CUTS that make the program that game's (as patches.py, applied to this app only)
#   orientation  landscape (default) | any
#   requires     device features, separated by spaces: bcn (BC texture compression)
#   sysdata      system data titles the game reads from the console's firmware, 16-digit hex title IDs separated by spaces (0100000000000802: MiiModel, the Mii heads Mario Kart 8 Deluxe builds; 0100000000000811 and 0100000000000810: the shared fonts, standard and Nintendo extension; 0100000000000814, 0100000000000813 and 0100000000000812: simplified Chinese, traditional Chinese and Korean);
#                porter extracts each from the player's firmware dump (--firmware) into the data pack, and the host mounts it in place of its stand-in (the fonts: the host decodes them)
#   setting      <name>=<value>, one row each: the pause menu's defaults on first launch (overlay, rumble, docked, fps, sr: super resolution, sharpness: 0..100 by 25, opacity: 20..80 by 5, stick_zone: 1 half screen, display: 0 fit, 1 fill, 2 stretch, fps_target: 30 or 60 with env DM_FPS_CHOICE=1)
#   env          <KEY>=<VALUE>, one row each: host switches the game needs on Android (the data pack's env.txt)
#   overlay      <tablet|phone> <control> <x> <y>: moves one control of that layout (dm/android/overlay_default.tsv) to x, y as fractions of the window
#   romfs        raw (default) | zstd: zstd puts the RomFS files that compress in the data pack as packed files (porter/romfs_pack.py), which the host reads back
#   romfs_list   yes (default) | no: the data pack holds a list of every RomFS directory (porter/romfs_list.py), from which the host answers listings and lookups instead of the file system with the
#                RomFS on the SD card (porter install --romfs-at sd; not used elsewhere). A file added to the RomFS on the device by hand is not seen; mods (porter --mod) are
# Usage: android_profile.py header <id> <out.h> (android_profile.h for the host: the gamepad layouts, written only when it changes); android_profile.py list;
#   android_profile.py <id> [<key>] (the profile's keys, or one key's value); android_profile.py theme <id> (the gamepad theme pack porter puts in the APK)
# From Python: import android_profile; p = android_profile.load(<id>) (None without android.tsv); p.status, p.package, p.settings, p.env, p.overlay_table();
#   android_profile.theme(<title ID>): the theme pack's folder (dm/android/themes/themes.tsv, else the ergo pack)
import os, re, sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ANDROID = HERE.parent
sys.path.insert(0, str(ANDROID.parent / 'games'))
import game   # noqa: E402  (the profile folders, DM_GAMES_DIR included)
sys.path.insert(0, str(HERE))
import settings_registry   # noqa: E402  (nxnative/dm/settings.tsv: which switches a profile may set)

STATUS = ('playable', 'wip', 'boots', 'experimental')
SETTINGS = {'overlay': ('0', '1'), 'rumble': ('0', '1'), 'docked': ('0', '1'), 'fps': ('0', '1'), 'sr': ('0', '1'), 'stick_zone': ('0', '1'),   # the pause menu's settings (front_android.c settings_load)
            'display': ('0', '1', '2'),                                                             # Display: fit, fill, stretch (overlay_layout.h ov_fit)
            'opacity': tuple(str(v) for v in range(20, 81, 5)),                                    # the gamepad's, percent (overlay_layout.h OV_OPACITY_MIN..MAX)
            'fps_target': ('30', '60'),                                                            # the pause menu's Frame rate, where the profile has DM_FPS_CHOICE=1
            'sharpness': tuple(str(v) for v in range(0, 101, 25)),                                 # super resolution's, percent by 25
            'fps_rows': tuple(str(v) for v in range(32)), 'fps_pos': tuple('0123'), 'fps_colour': tuple('01234'),   # the frame rate counter's rows (a bit each: 1 FPS, 2 SOC, 4 BAT,
            'fps_outline': tuple('01234'), 'fps_size': tuple('0123')}                                               # 8 driver, 16 graph), corner, colour, outline and size (overlay_layout.h fpso_*)
REQUIRES = ('bcn',)
# pacing <preset>: the profile's frame-pacing policy in one row (docs/ARCHITECTURE.md, Frame pacing; nxnative/dm/host/dm_pacing.c reads the switches).
# Each preset is env rows the data pack's env.txt gets before the profile's own env rows; a profile may not also set one of them.
PACING = {
    'adaptive': [],                                         # the default: the profile's fps_target, the governor steps between 60, 40 and 30
    'steady': ['DM_ADAPTIVE_FPS=0'],                        # the profile's fps_target, no governor steps
    'fixed60': ['DM_FPS_TARGET=60', 'DM_ADAPTIVE_FPS=0'],   # held at 60 fps
    'fixed30': ['DM_FPS_TARGET=30', 'DM_ADAPTIVE_FPS=0'],   # held at 30 fps
    'game': ['DM_FPS_TARGET=0', 'DM_ADAPTIVE_FPS=0'],       # the game's own frame limit, no governor
}
KINDS = {'stick_l': 'OV_STICK_L', 'stick_r': 'OV_STICK_R', 'button': 'OV_BUTTON', 'dpad': 'OV_DPAD', 'menu': 'OV_MENU'}
SINGLE = ('status', 'tested', 'package', 'orientation', 'requires', 'sysdata', 'romfs', 'romfs_list', 'vulkan_driver', 'pacing', 'readme_name', 'readme_image', 'readme_tag')
REPEAT = ('app', 'setting', 'env', 'overlay')


class ProfileError(Exception):
    pass


LAYOUTS = ('tablet', 'phone')
THEMES = ANDROID / 'themes'


def default_layout():   # [{'layout', 'name', 'kind', 'anchor', 'x', 'y', 'w', 'h', 'button', 'label'}]: the tablet rows, then the phone rows, in drawing order
    rows = []
    for line in (ANDROID / 'overlay_default.tsv').read_text(encoding='utf-8').splitlines():
        if not line.strip() or line.startswith('#'): continue
        c = line.split('\t')
        if len(c) != 10 or c[0] not in LAYOUTS or c[2] not in KINDS: raise ProfileError(f'overlay_default.tsv: bad row {line!r}')
        rows.append(dict(zip(('layout', 'name', 'kind', 'anchor', 'x', 'y', 'w', 'h', 'button'), c[:9]), label='' if c[9] == '~' else c[9]))
    names = [[r['name'] for r in rows if r['layout'] == lay] for lay in LAYOUTS]
    if names[0] != names[1]: raise ProfileError('overlay_default.tsv: the layouts must have the same controls in the same order (a press is kept by its control\'s index)')
    return rows


def theme(gid):
    """The gamepad's theme pack for a title ID: its folder under dm/android/themes (themes.tsv), the ergo pack for a game with no row"""
    for line in (THEMES / 'themes.tsv').read_text(encoding='utf-8').splitlines():
        c = line.split('\t')
        if len(c) >= 2 and not line.startswith('#') and c[0].upper() == str(gid).upper():
            if not (THEMES / c[1] / 'theme.tsv').is_file(): raise ProfileError(f'themes.tsv: {gid} has the pack {c[1]!r}, which has no theme.tsv')
            return THEMES / c[1]
    return THEMES / 'ergo'


class AndroidProfile:
    def __init__(self, g):
        self.game, self.id, self.path = g, g.id, g.dir / 'android.tsv'
        self.rows = []
        for n, line in enumerate(self.path.read_text(encoding='utf-8').splitlines(), 1):
            if not line.strip() or line.lstrip().startswith('#'): continue
            k, _, v = line.partition('\t'); k, v = k.strip(), v.strip()
            if k not in SINGLE + REPEAT: raise ProfileError(f'{self.path}:{n}: unknown key {k!r} (keys: {", ".join(SINGLE + REPEAT)})')
            if k in SINGLE and any(r[0] == k for r in self.rows): raise ProfileError(f'{self.path}:{n}: {k} given twice')
            self.rows.append((k, v))
        self.check()

    def get(self, key, default=''):
        return next((v for k, v in self.rows if k == key), default)

    def values(self, key):
        return [v for k, v in self.rows if k == key]

    @property
    def name(self): return self.game.get('name', self.id)
    @property
    def status(self): return self.get('status', 'experimental')
    @property
    def tested(self): return self.get('tested')
    @property
    def package(self): return self.get('package') or f'org.nx2a.t{self.id.lower()}'
    @property
    def apps(self):   # {N: (package, name)}: the games of one program, each an app of its own
        return {int(n): (p, name.strip()) for n, p, name in (v.split(None, 2) for v in self.values('app'))}
    def app_cuts(self, n): return self.path.with_name(f'app{n}.py')
    @property
    def landscape(self): return self.get('orientation', 'landscape') == 'landscape'
    @property
    def requires(self): return self.get('requires').split()
    @property
    def vulkan_driver(self): return self.get('vulkan_driver', 'system')   # 'turnip': the port packs Mesa's Turnip when the porter finds it (porter.toolchain.find_turnip)
    @property
    def sysdata(self): return [int(t, 16) for t in self.get('sysdata').split()]   # title IDs
    @property
    def romfs_zstd(self): return self.get('romfs', 'raw') == 'zstd'   # the data pack's RomFS compressed (porter/romfs_pack.py)

    @property
    def romfs_list(self): return self.get('romfs_list', 'yes') == 'yes'   # the data pack holds a list of the RomFS (porter/romfs_list.py)

    @property
    def settings(self):   # {'overlay': '1', ...}: the defaults the data pack's settings.txt starts with
        return dict(v.split('=', 1) for v in self.values('setting'))

    @property
    def pacing(self): return self.get('pacing', 'adaptive')
    @property
    def env(self):   # ['KEY=VALUE', ...]: the pacing preset's rows, then the profile's env rows
        return PACING.get(self.pacing, []) + self.values('env')

    def overlay_table(self):
        """The gamepad layouts: the default ones with this profile's moves (a moved control's x is a fraction of the window's width: its anchor, no offset)"""
        rows = default_layout(); by = {(r['layout'], r['name']): r for r in rows}
        for v in self.values('overlay'):
            c = v.split()
            by[c[0], c[1]].update(anchor=c[2], x='0', y=c[3])
        return rows

    def check(self):
        bad = []
        if self.status not in STATUS: bad.append(f'status {self.status!r}: one of {", ".join(STATUS)}')
        if not re.fullmatch(r'[a-z][a-z0-9_]*(\.[a-z][a-z0-9_]*)+', self.package): bad.append(f'package {self.package!r} is not a package name')
        bad += [f'app {v!r}: <N, 1 to 15> <package> <name>' for v in self.values('app') if not re.fullmatch(r'([1-9]|1[0-5])\s+[a-z][a-z0-9_]*(\.[a-z][a-z0-9_]*)+\s+\S.*', v)]
        if not bad:
            if len({p for p, _ in self.apps.values()} | {self.package}) != len(self.values('app')) + 1: bad.append('app: each needs a number and a package of its own')
            bad += [f'app {n}: no {self.app_cuts(n).name} beside android.tsv' for n in self.apps if not self.app_cuts(n).is_file()]
        if self.get('orientation', 'landscape') not in ('landscape', 'any'): bad.append('orientation: landscape or any')
        if self.get('romfs', 'raw') not in ('raw', 'zstd'): bad.append('romfs: raw or zstd')
        if self.get('romfs_list', 'yes') not in ('no', 'yes'): bad.append('romfs_list: no or yes')
        if self.vulkan_driver not in ('system', 'turnip'): bad.append('vulkan_driver: system or turnip')
        readme = [k for k in ('readme_image', 'readme_tag') if self.get(k)]
        if (readme or self.get('readme_name')) and len(readme) != 2: bad.append("readme_image and readme_tag go together (README.md's Games list and the game's own README.md, docs/gen_tables.py)")
        if self.get('readme_tag') and not re.fullmatch(r'v\d+\.\d+\.\d+', self.get('readme_tag')): bad.append(f"readme_tag {self.get('readme_tag')!r}: the nx2android version tested, v<major>.<minor>.<patch>")
        # only where the repository's docs are (a checkout, or a bundle, which carries docs/images): the AppImage's engine copy (porter/paths.py engine_copy) holds nxnative alone,
        # and refused every profile with an image there, so the AppImage stopped at start-up
        root = ANDROID.parents[2]
        if self.get('readme_image') and (root / 'docs').is_dir() and not (root / self.get('readme_image')).is_file(): bad.append(f"readme_image {self.get('readme_image')!r}: no such file in the repository")
        if self.pacing not in PACING: bad.append(f'pacing {self.pacing!r}: one of {", ".join(PACING)}')
        else:
            preset = {r.split('=', 1)[0] for r in PACING[self.pacing]}
            bad += [f'env {v!r}: pacing {self.pacing} sets {v.split("=", 1)[0]} already' for v in self.values('env') if v.split('=', 1)[0] in preset]
        bad += [f'requires {r!r}: one of {", ".join(REQUIRES)}' for r in self.requires if r not in REQUIRES]
        bad += [f'sysdata {t!r}: a 16-digit hex title ID' for t in self.get('sysdata').split() if not re.fullmatch(r'[0-9A-Fa-f]{16}', t)]
        for v in self.values('setting'):
            k, eq, val = v.partition('=')
            if not eq or k not in SETTINGS or val not in SETTINGS[k]: bad.append(f'setting {v!r}: ' + ', '.join(f'{n}={"|".join(vs)}' for n, vs in SETTINGS.items()))
        bad += [f'env {v!r}: KEY=VALUE' for v in self.values('env') if not re.fullmatch(r'[A-Z_][A-Z0-9_]*=.*', v)]
        bad += settings_registry.check_env(self.env, ('profile',), 'env ')   # a typo or a debug-only switch fails the port, not silently the game
        names = {r['name'] for r in default_layout()}
        for v in self.values('overlay'):
            c = v.split()
            if len(c) != 4 or c[0] not in LAYOUTS or c[1] not in names or not all(re.fullmatch(r'\d*\.?\d+', x) for x in c[2:]):
                bad.append(f'overlay {v!r}: <tablet|phone> <control> <x> <y>, control one of {", ".join(sorted(names))}')
        if bad: raise ProfileError(f'{self.path}: ' + '; '.join(bad))


def load(gid):
    """The Android profile of a game profile (a title ID or a folder), None when the game has no android.tsv"""
    g = game.load(gid)
    return AndroidProfile(g) if (g.dir / 'android.tsv').is_file() else None


def all_profiles():   # every game profile, with its Android profile or None
    return [(g, AndroidProfile(g) if (g.dir / 'android.tsv').is_file() else None) for g in game.all_games()]


def cfloat(s): return s + ('' if '.' in s else '.0') + 'f'


def header(p):
    """android_profile.h: the gamepad layouts as DM_AOV_TABLET and DM_AOV_PHONE (overlay_layout.h's OV_LAYOUTS), and what the profile says about itself"""
    rows = p.overlay_table() if p else default_layout()
    def table(lay):
        t = ',\n    '.join(f'{{{KINDS[r["kind"]]}, {cfloat(r["anchor"])}, {cfloat(r["x"])}, {cfloat(r["y"])}, {cfloat(r["w"])}, {cfloat(r["h"])}, '
                            f'{r["button"] if r["button"] != "-" else "0"}, "{r["label"]}", "{r["name"]}"}}' for r in rows if r['layout'] == lay)
        return t.replace(chr(10), ' ' + chr(92) + chr(10))
    src = f'dm/games/{p.id}/android.tsv and dm/android/overlay_default.tsv' if p else 'dm/android/overlay_default.tsv (the profile has no android.tsv)'
    return (f'// Generated by dm/android/tools/android_profile.py from {src}; do not edit\n#pragma once\n'
            f'#define DM_ANDROID_STATUS "{p.status if p else "none"}"\n#define DM_AOV_N {sum(r["layout"] == "tablet" for r in rows)}\n'
            f'#define DM_AOV_TABLET \\\n    {table("tablet")}\n#define DM_AOV_PHONE \\\n    {table("phone")}\n')


if __name__ == '__main__':
    a = sys.argv[1:]
    try:
        if len(a) == 3 and a[0] == 'header':
            out = Path(a[2]); g = game.load(a[1])
            text = header(AndroidProfile(g) if (g.dir / 'android.tsv').is_file() else None)
            out.parent.mkdir(parents=True, exist_ok=True)
            if not (out.exists() and out.read_text() == text):   # written only when it changes, as game.py's header: an unchanged header must not rebuild the host
                tmp = out.with_name(out.name + '.tmp'); tmp.write_text(text); tmp.replace(out)
        elif len(a) == 2 and a[0] == 'theme':
            print(theme(a[1]))
        elif a == ['list']:
            for g, p in all_profiles():
                if p: print(f'{g.id}\t{p.status}\t{p.package}\t{g.get("name", "")}')
        elif len(a) in (1, 2):
            p = load(a[0])
            if not p: sys.exit(f'{a[0]} has no android.tsv: not ported to Android')
            if len(a) == 2: print(getattr(p, a[1]) if a[1] in ('status', 'package', 'tested') else ' '.join(p.values(a[1])))
            else:
                for k, v in p.rows: print(f'{k}\t{v}')
        else:
            sys.exit('usage: android_profile.py header <id> <out.h> | list | theme <id> | <id> [<key>]')
    except ProfileError as e:
        sys.exit(f'[RED] {e}')
