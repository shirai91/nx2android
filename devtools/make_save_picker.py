#!/usr/bin/env python3
# Compiles nxnative/dm/android/java/org/nx2a/SavePicker.java into nxnative/dm/android/save_picker.dex, which build.py embeds in every host (save_picker_android.c), so
# a port needs no JDK and no Android SDK. Run it after a change to the class and commit both; the .sha256 beside the dex names the source it was made from
# (tests/test_saves_zip.py compares it). Needs a JDK (JAVA_HOME or javac on PATH) and an Android SDK (ANDROID_HOME or its usual folder)
import hashlib, os, shutil, subprocess, sys, tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))
from porter import toolchain  # noqa: E402

DM = ROOT / 'nxnative/dm/android'
SOURCE, DEX = DM / 'java/org/nx2a/SavePicker.java', DM / 'save_picker.dex'


def source_hash(): return hashlib.sha256(SOURCE.read_bytes().replace(b'\r\n', b'\n')).hexdigest()


def main():
    home = os.environ.get('JAVA_HOME'); javac = str(Path(home) / 'bin/javac') if home else shutil.which('javac')
    ver = lambda p: [int(x) for x in p.parent.name.replace('android-', '').split('.') if x.isdigit()]
    jars = [p for r in toolchain._sdk_roots() for p in Path(r).glob('platforms/android-*/android.jar')]
    d8s = [p for r in toolchain._sdk_roots() for p in Path(r).glob('build-tools/*/lib/d8.jar')]
    if not javac or not jars or not d8s: sys.exit('needs a JDK (JAVA_HOME) and an Android SDK with a platform and build-tools')
    java = str(Path(javac).with_name('java')) if home else 'java'
    with tempfile.TemporaryDirectory() as t:
        t = Path(t); jar = max(jars, key=ver)
        subprocess.run([javac, '-source', '8', '-target', '8', '-nowarn', '-g:none', '-encoding', 'UTF-8', '-classpath', str(jar), '-d', str(t / 'classes'), str(SOURCE)], check=True)
        subprocess.run([java, '-cp', str(max(d8s, key=ver_tools)), 'com.android.tools.r8.D8', '--release', '--min-api', '29', '--lib', str(jar), '--output', str(t),
                        *map(str, sorted((t / 'classes').rglob('*.class')))], check=True)
        shutil.copyfile(t / 'classes.dex', DEX)
    DEX.with_suffix('.dex.sha256').write_text(source_hash() + '\n', encoding='utf-8', newline='\n')
    print(f'{DEX}: {DEX.stat().st_size} bytes')


def ver_tools(p): return [int(x) for x in p.parent.parent.name.split('.') if x.isdigit()]


if __name__ == '__main__': main()
