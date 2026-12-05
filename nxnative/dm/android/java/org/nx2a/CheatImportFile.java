package org.nx2a;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.regex.Pattern;

final class CheatImportFile {
    private static final int LIMIT = 4 * 1024 * 1024; // same file limit as the host reader
    private static final Pattern HEADER = Pattern.compile("(?m)^\\h*(?:\\[[^\\]\\r\\n]+\\]|\\{[^}\\r\\n]+\\})\\h*\\r?$");
    private static final Pattern WORD = Pattern.compile("(?im)^\\h*[0-9a-f]{8}(?:\\h|\\r?$)");

    static File stage(File directory, String build, String name, InputStream in) throws IOException {
        if (!build.matches("[0-9A-F]{16}") || !(build + ".txt").equalsIgnoreCase(name))
            throw new IOException("Expected " + build + ".txt for this game build.");
        if (in == null) throw new IOException("The document could not be opened.");
        ByteArrayOutputStream bytes = new ByteArrayOutputStream();
        byte[] buf = new byte[8192];
        for (int n; (n = in.read(buf)) != -1;) {
            if (n > LIMIT - bytes.size()) throw new IOException("File exceeds 4 MiB.");
            bytes.write(buf, 0, n);
        }
        byte[] data = bytes.toByteArray();
        int start = data.length >= 3 && data[0] == (byte)0xef && data[1] == (byte)0xbb && data[2] == (byte)0xbf ? 3 : 0;
        String text = StandardCharsets.UTF_8.newDecoder().decode(ByteBuffer.wrap(data, start, data.length - start)).toString();
        if (text.indexOf(0) >= 0 || !HEADER.matcher(text).find() || !WORD.matcher(text).find())
            throw new IOException("Expected a text file with named Atmosphère cheat entries.");
        Files.createDirectories(directory.toPath());
        File staged = File.createTempFile(".import-", ".tmp", directory);
        try (java.io.FileOutputStream out = new java.io.FileOutputStream(staged)) {
            out.write(data, start, data.length - start);
        } catch (IOException error) {
            staged.delete();
            throw error;
        }
        return staged;
    }
}
