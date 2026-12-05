"""The Android document picker stages only matching, readable cheat lists."""
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from porter import cli, pipeline


class CheatDocumentImport(unittest.TestCase):
    def test_packing_is_optional(self):
        self.assertFalse(pipeline.Options(folder=Path('/game')).cheat_import)
        self.assertTrue(cli._parser().parse_args(['port', '/game', '--cheat-import']).cheat_import)

    @unittest.skipUnless(shutil.which('javac') and shutil.which('java'), 'Java toolchain required')
    def test_staging_preserves_installed_file(self):
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            check = root / 'Check.java'
            check.write_text(r'''
package org.nx2a;
import java.nio.file.*;
import java.nio.charset.StandardCharsets;
import java.io.*;
import java.util.Arrays;
public class Check {
    static String bid = "0011223344556677";
    static File folder;
    static File stage(String name, byte[] data) throws IOException {
        return CheatImportFile.stage(folder, bid, name, new ByteArrayInputStream(data));
    }
    static void reject(String name, byte[] data) throws Exception {
        try { stage(name, data); throw new AssertionError("accepted " + name); }
        catch (IOException expected) {}
    }
    public static void main(String[] args) throws Exception {
        folder = new File(args[0], "cheats");
        byte[] content = "[Demo]\r\n04000000 00000010 00000063\r\n".getBytes(StandardCharsets.UTF_8);
        String name = bid + ".txt";
        Files.createDirectories(folder.toPath());
        Path installed = folder.toPath().resolve(name);
        Files.write(installed, new byte[]{42});
        byte[] utf8 = new byte[content.length + 3];
        utf8[0]=(byte)0xef; utf8[1]=(byte)0xbb; utf8[2]=(byte)0xbf;
        System.arraycopy(content,0,utf8,3,content.length);
        Path staged = stage(name, utf8).toPath();
        if (!Arrays.equals(Files.readAllBytes(staged), content)) throw new AssertionError();
        Files.delete(staged);
        reject("8877665544332211.txt", content);
        reject("../" + name, content);
        reject(name, "[only a heading]".getBytes(StandardCharsets.UTF_8));
        reject(name, new byte[]{(byte)0xff});
        reject(name, new byte[4*1024*1024 + 1]);
        if (!Arrays.equals(Files.readAllBytes(installed), new byte[]{42}) || folder.list().length != 1)
            throw new AssertionError("changed existing list");
    }
}
''', encoding='utf-8')
            src = pipeline.DM / 'android/java/org/nx2a/CheatImportFile.java'
            subprocess.run(['javac', '-d', root, src, check], check=True)
            subprocess.run(['java', '-cp', root, 'org.nx2a.Check', root], check=True)
