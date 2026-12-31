# The save manager over adb (python -m porter saves …): the game's save between the device and the PC. The app keeps its save in internal storage, which adb cannot
# read in a release build, so the app packs it itself (nxnative/dm/android/saves_android.c) into its files folder's saves/ as <Game>_<YYYY_MM_DD_HH_MM_SS>.zip (the
# save's files under <title ID>/, a device save's under <title ID>.device/) at its next start when saves/export.txt asks. porter asks that way: it stops the app,
# writes the request, starts the app, which exports and ends at once (the game does not start), and reads saves/result.txt.
# An import pushes a .zip (an export, an emulator's, a console's save packed; a folder is packed here) into saves/ and names it in saves/import.txt; the app swaps it
# in at its next start, before the game mounts its save, after exporting the save it replaces (<…>-before-import.zip). porter starts the app for it and reads the
# outcome. An app ported before saves were zips exports folders (<name>/, <name>.device/), which are listed and pulled as they are, and cannot import a .zip.
import json, re, secrets, shlex, shutil, tempfile, time, zipfile
from pathlib import Path

from porter import datapack
from porter.adb import Adb, AdbError
from porter.upstream import BuildError, say

PREFIX = 'org.nx2a.'   # the packages ports install as (profile key package)
NAME_OK = re.compile(r'^[A-Za-z0-9][A-Za-z0-9._ +()-]{0,62}$')


def saves_folder(package): return f'{datapack.files_folder(package)}/saves'


def apps(adb):
    """The ported games installed on the device: [package]"""
    out = adb.shell(f'pm list packages {PREFIX}', check=False)
    return sorted(ln[len('package:'):].strip() for ln in out.splitlines() if ln.startswith('package:' + PREFIX))


def pick_app(adb, package=''):
    have = apps(adb)
    if package:
        if package not in have: raise BuildError(f'{package} is not installed on the device' + (f' (ported games there: {", ".join(have)})' if have else ''))
        return package
    if len(have) == 1: return have[0]
    raise BuildError('no ported game is installed on the device' if not have else f'several ported games are installed: choose one with --package ({", ".join(have)})')


def listing(adb, package):
    """The saves in the app's saves/ (.zip files, and folders of earlier versions), newest first: [{name, files, bytes, time, device}]; files: 1 for a .zip"""
    root, rows = saves_folder(package), {}
    def row(name): return rows.setdefault(name, {'files': 0, 'bytes': 0, 'device': False})
    for rel, sz in adb.remote_sizes(root).items():
        top = rel.split('/', 1)[0]
        if top.startswith('.') or ('/' not in rel and not top.lower().endswith('.zip')): continue   # hidden: an export still being packed; result.txt and the requests
        r = row(top.removesuffix('.device'))
        r['files'] += 1; r['bytes'] += sz; r['device'] |= top.endswith('.device')
    q = shlex.quote(root)
    for ln in adb.shell(f'[ -d {q} ] && cd {q} && for d in *; do case "$d" in *.zip|*.ZIP) ;; *) [ -d "$d" ] || continue;; esac; [ -e "$d" ] && stat -c "%Y %n" "$d"; done; true', check=False).splitlines():
        t, _, name = ln.partition(' ')
        if t.isdigit() and not name.startswith('.') and not name.endswith('.device'): row(name)['time'] = int(t)
    out = [dict(name=n, time=r.get('time', 0), **{k: r[k] for k in ('files', 'bytes', 'device')}) for n, r in rows.items() if 'time' in r]
    return sorted(out, key=lambda r: (r['time'], r['name']), reverse=True)


def _request(adb, package, file, lines, timeout=60):
    """Write saves/<file> with a fresh token, start the app, wait for saves/result.txt to answer that token → its KEY=VALUE pairs. The app ends after the request.
    An app ported before the save manager never answers (it starts its game instead): it is stopped and the request removed"""
    root, token = saves_folder(package), secrets.token_hex(6)
    adb.shell(f'am force-stop {package}')
    body = '\n'.join([*lines, f'request={token}', 'quit']) + '\n'
    adb.shell(f'mkdir -p {shlex.quote(root)} && printf %s {shlex.quote(body)} > {shlex.quote(root + "/" + file)}')
    try: adb.start_app(package)
    except AdbError:
        adb.shell(f'rm -f {shlex.quote(root + "/" + file)}', check=False)
        raise
    t0 = time.time()
    while time.time() - t0 < timeout:
        kv = dict(ln.split('=', 1) for ln in adb.shell(f'cat {shlex.quote(root + "/result.txt")} 2>/dev/null; true', check=False).splitlines() if '=' in ln)
        if kv.get('request') == token:
            if kv.get('result') != 'ok':
                why = kv.get('error', 'no reason given')
                raise BuildError(f'the app could not do it: {why}' + (f' (this app was ported before saves were .zip files: `python -m porter host --package {package}` updates it)' if why.startswith('no save folder') else ''))
            return kv
        time.sleep(0.5)
    adb.shell(f'am force-stop {package}; rm -f {shlex.quote(root + "/" + file)}', check=False)
    raise BuildError(f'{package} did not answer within {timeout} s: an app ported before the save manager cannot export or import (port the game again), '
                     f'else see its log, {datapack.files_folder(package)}/log.txt')


def export(adb, package, dest, name=''):
    """A save from the device into dest/<name>: name, one already in saves/; none: a fresh export of the game's save. → the local .zip (a folder, and <name>.device/
    beside it, for one an earlier version of the app exported)"""
    root = saves_folder(package)
    if not name:
        say(f'{package}: stopping the app and starting it to export its save (the game does not start)')
        name = _request(adb, package, 'export.txt', ['export'])['name']
        say(f'exported on the device as saves/{name}')
    have = {r['name']: r for r in listing(adb, package)}
    if name not in have: raise BuildError(f'no save {name} on the device (there: {", ".join(have) or "none"})')
    dest = Path(dest); dest.mkdir(parents=True, exist_ok=True); r = have[name]
    def pull(rel, local, size):
        adb.run('pull', f'{root}/{rel}', local, timeout=600)
        if local.stat().st_size != size: raise BuildError(f'{rel}: {local.stat().st_size} bytes pulled, {size} on the device')
    for sub in [name] + ([name + '.device'] if r['device'] else []):
        local = dest / sub
        if local.exists(): raise BuildError(f'{local} is already there: choose another folder')
        if name.lower().endswith('.zip'): pull(sub, local, r['bytes']); continue
        sizes = adb.remote_sizes(f'{root}/{sub}')
        local.mkdir()
        for rel in sorted(sizes):   # file by file: adb pull of a folder into one that exists puts it one level down, and empty folders matter to no save
            (local / rel).parent.mkdir(parents=True, exist_ok=True)
            pull(f'{sub}/{rel}', local / rel, sizes[rel])
    say(f'{name}: {r["bytes"]:,} bytes → {dest / name}' + (f' (and the device save, {dest / (name + ".device")})' if r['device'] else ''))
    return dest / name


def _title_id(adb, package):
    """The title ID the app's data pack names, '' when it has none"""
    try: t = json.loads(adb.read_text(f'{datapack.files_folder(package)}/nx2a-data.json') or '{}').get('title_id', '')
    except (ValueError, AttributeError): return ''
    return t.upper() if isinstance(t, str) and re.fullmatch(r'[0-9A-Fa-f]{16}', t) else ''


def _zipped(src, tmp, title_id=''):
    """src as the .zip the app imports: a .zip as it is (looked through first), a save folder packed as <title ID>/, with <folder>.device beside it as <title ID>.device/.
    A folder that holds title IDs' folders (an emulator's export, unpacked) is packed with those names"""
    src = Path(src)
    if src.is_file() and src.suffix.lower() == '.zip':
        try:
            with zipfile.ZipFile(src) as z: names = z.namelist()
        except zipfile.BadZipFile as e: raise BuildError(f'{src}: {e}') from e
        for n in names:
            if n.startswith(('/', '\\')) or '..' in n.replace('\\', '/').split('/'): raise BuildError(f'{src}: {n} points outside the archive')
        if not any(not n.endswith('/') for n in names): raise BuildError(f'{src}: no files in it')
        return src
    if not src.is_dir(): raise BuildError(f'{src}: not a folder or a .zip')
    if not any(p.is_file() for p in src.rglob('*')): raise BuildError(f'{src}: no files in it')
    own = any(p.is_dir() and re.fullmatch(r'01[0-9A-Fa-f]{14}', p.name) for p in src.iterdir())
    top = '' if own or not title_id else title_id + '/'
    out, device = Path(tmp) / 'save.zip', Path(str(src) + '.device')
    with zipfile.ZipFile(out, 'w', zipfile.ZIP_DEFLATED, strict_timestamps=False) as z:
        for folder, pre in [(src, top)] + ([(device, title_id + '.device/')] if top and device.is_dir() else []):
            for p in sorted(folder.rglob('*')):
                if p.name != '.DS_Store': z.write(p, pre + p.relative_to(folder).as_posix())
    return out


def import_(adb, package, src, name=''):
    """A save .zip (or folder) from the PC as the game's save: pushed into saves/, then the app imports it at a start of its own → the device's report"""
    with tempfile.TemporaryDirectory(prefix='nx2a_save_') as tmp:
        title_id = _title_id(adb, package)
        z = _zipped(src, tmp, title_id)
        name = name or (Path(src).name if Path(src).is_dir() else Path(src).stem)
        name = re.sub(r'\.zip$', '', re.sub(r'[^A-Za-z0-9._ +()-]', '_', name), flags=re.I).lstrip('. ').removesuffix('.device')[:60].rstrip() or 'save'
        if not NAME_OK.match(name): name = 'save'
        taken = {r['name'] for r in listing(adb, package)}
        base, k = name, 2
        while name + '.zip' in taken: name, k = f'{base}-{k}', k + 1
        name += '.zip'; root = saves_folder(package)
        say(f'pushing {z.stat().st_size:,} bytes to saves/{name}')
        adb.shell(f'mkdir -p {shlex.quote(root)}')
        adb.run('push', z, f'{root}/.{name}.push', timeout=600)   # under a hidden name first: the app never lists a file half pushed
        adb.shell(f'mv {shlex.quote(f"{root}/.{name}.push")} {shlex.quote(f"{root}/{name}")}')
    say(f'{package}: stopping the app and starting it to import the save (it exports the save it replaces first, then ends)')
    kv = _request(adb, package, 'import.txt', [name])
    if kv.get('other'): say(f'[RED] {name} is a save of another title ID ({kv["other"]}, this game is {title_id or "unknown"}): if the game does not read it, import the backup')
    say(f'imported {name} ({kv.get("files", "?")} files)' + (f'; the save it replaced is saves/{kv["backup"]} on the device' if kv.get('backup') else '') + ': open the game on the device')
    return kv


def connect(adb_exe, serial=''):
    if not adb_exe: raise BuildError('adb not found: install Android platform-tools, or set its path with `porter config adb <path>`')
    adb = Adb(adb_exe, serial or None, log=say)
    try: adb.pick()
    except AdbError as e: raise BuildError(str(e)) from e
    return adb
