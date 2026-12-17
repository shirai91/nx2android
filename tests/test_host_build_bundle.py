"""dm/android/build.py in a player's bundle: objects another bundle version built are not linked into the new one, whatever the files' times say."""
import ast, shutil, tempfile, unittest
from pathlib import Path

BUILD = Path(__file__).resolve().parent.parent / 'nxnative/dm/android/build.py'


def production(name):   # build.py runs as a script: its function alone
    tree = ast.parse(BUILD.read_text(encoding='utf-8'))
    ns = {'shutil': shutil}
    exec(compile(ast.Module([n for n in tree.body if isinstance(n, ast.FunctionDef) and n.name == name], []), str(BUILD), 'exec'), ns)
    return ns[name]


class BundleObjects(unittest.TestCase):
    def setUp(self):
        t = tempfile.TemporaryDirectory(prefix='nx2a_bundle_'); self.addCleanup(t.cleanup)
        self.root, self.out = Path(t.name) / 'nx2android', Path(t.name) / 'host'; self.root.mkdir()
        self.drop = production('drop_other_bundle')

    def built(self):
        for f in ('obj/a.c.o', 'obj/flags.stamp', 'gen/entry.elf.S', 'libdmhost.so', 'libadrenotools.so'):
            p = self.out / f; p.parent.mkdir(parents=True, exist_ok=True); p.write_text('x', encoding='utf-8')

    def left(self): return sorted(p.name for p in self.out.rglob('*') if p.is_file())

    def test_another_version_starts_clean(self):
        (self.root / 'VERSION').write_text('v0.20.0\n', encoding='utf-8'); self.built()   # an older bundle left no stamp
        self.assertTrue(self.drop(self.root, self.out)); self.assertEqual(self.left(), ['bundle.stamp'])
        self.built(); self.assertFalse(self.drop(self.root, self.out)); self.assertIn('a.c.o', self.left())   # the same version keeps its objects
        (self.root / 'VERSION').write_text('v0.20.1\n', encoding='utf-8')
        self.assertTrue(self.drop(self.root, self.out)); self.assertEqual(self.left(), ['bundle.stamp'])

    def test_a_first_port_and_a_checkout(self):
        self.assertFalse(self.drop(self.root, self.out)); self.assertFalse(self.out.exists())   # a checkout has no VERSION: the file times decide
        (self.root / 'VERSION').write_text('v0.20.0\n', encoding='utf-8')
        self.assertTrue(self.drop(self.root, self.out)); self.assertEqual(self.left(), ['bundle.stamp'])


if __name__ == '__main__': unittest.main()
