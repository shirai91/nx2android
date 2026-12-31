package org.nx2a;

import android.app.Activity;
import android.app.Application;
import android.app.Fragment;
import android.app.FragmentManager;
import android.content.ContentResolver;
import android.content.Intent;
import android.database.Cursor;
import android.net.Uri;
import android.os.Bundle;
import android.provider.DocumentsContract;
import android.provider.OpenableColumns;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.Enumeration;
import java.util.Map;
import java.util.TreeMap;
import java.util.zip.CRC32;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;
import java.util.zip.ZipOutputStream;

/**
 * Android's file picker for the pause menu's Export save and Import save. An activity's result reaches Java code only, and the ordinary APK has none, so
 * this class is embedded in libdmhost.so (save_picker.dex, made by devtools/make_save_picker.py) and loaded by save_picker_android.c: a fragment without a
 * view takes the result in any of the app's activities, and a new host brings it to an app installed before.
 */
public final class SavePicker extends Fragment {
    static final int EXPORT = 1, IMPORT = 2, FOLDER = 3;                              // save_picker_android.h DM_PICK_*
    static final int DONE = 0, CANCELLED = 1, FAILED = 2, NO_PICKER = 3, NOT_ZIP = 4, FOUND = 5;
    private static final String TAG = "nx2a-saves";
    private static boolean watching;
    private String path;   // the app's file: read by an export, written by an import and by a sync folder's save found there
    private String ending; // FOLDER: the game's title ID, the name of its folder there

    /** What came of a request: the file's display name, or why it failed (UTF-8). */
    static native void picked(int what, int status, byte[] text);

    private static void report(int what, int status, String text) {
        picked(what, status, (text == null ? "" : text).getBytes(StandardCharsets.UTF_8));
    }

    /** From any thread. name: the file name an export proposes (UTF-8). */
    static void open(final Activity activity, final int what, byte[] path, byte[] name) {
        final String file = new String(path, StandardCharsets.UTF_8), title = new String(name, StandardCharsets.UTF_8);
        activity.runOnUiThread(new Runnable() {
            @Override public void run() {
                try { attached(activity).start(what, file, title); }
                catch (RuntimeException e) { report(what, NO_PICKER, e.toString()); }   // no file picker on the device, or the activity is ending
            }
        });
    }

    private static SavePicker attached(Activity activity) {
        if (!watching) {
            // An activity made again after Android ended the process would look for this class in the APK and crash: the saved state leaves the fragment out
            activity.getApplication().registerActivityLifecycleCallbacks(new Application.ActivityLifecycleCallbacks() {
                @Override public void onActivitySaveInstanceState(Activity a, Bundle state) { state.remove("android:fragments"); }
                @Override public void onActivityCreated(Activity a, Bundle b) {}
                @Override public void onActivityStarted(Activity a) {}
                @Override public void onActivityResumed(Activity a) {}
                @Override public void onActivityPaused(Activity a) {}
                @Override public void onActivityStopped(Activity a) {}
                @Override public void onActivityDestroyed(Activity a) {}
            });
            watching = true;
        }
        FragmentManager manager = activity.getFragmentManager();
        SavePicker picker = (SavePicker) manager.findFragmentByTag(TAG);
        if (picker == null) {
            picker = new SavePicker();
            manager.beginTransaction().add(picker, TAG).commitAllowingStateLoss();
            manager.executePendingTransactions();
        }
        return picker;
    }

    private void start(int what, String file, String title) {
        path = file; ending = title;
        if (what == FOLDER) {
            startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE).addFlags(GRANT | Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION), what);
            return;
        }
        Intent intent = new Intent(what == EXPORT ? Intent.ACTION_CREATE_DOCUMENT : Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE);
        if (what == EXPORT) intent.setType("application/zip").putExtra(Intent.EXTRA_TITLE, title);
        else intent.setType("*/*").putExtra(Intent.EXTRA_MIME_TYPES,   // (network and cloud folders name a .zip's type differently)
                new String[] {"application/zip", "application/x-zip-compressed", "application/x-zip", "application/octet-stream"});
        startActivityForResult(intent, what);
    }

    @Override public void onActivityResult(final int what, int result, Intent data) {
        final Uri uri = result == Activity.RESULT_OK && data != null ? data.getData() : null;
        if (uri == null) { report(what, CANCELLED, ""); return; }
        final ContentResolver resolver = getActivity().getContentResolver();
        final String file = path, id = ending;
        new Thread(new Runnable() {   // the place may be on a network
            @Override public void run() {
                boolean[] opened = {false};
                try {
                    if (what == FOLDER) {
                        resolver.takePersistableUriPermission(uri, GRANT);
                        report(what, load(resolver, uri, id, file) ? FOUND : DONE, uri.toString());
                        return;
                    }
                    if (what == EXPORT) write(resolver, uri, new FileInputStream(file), new File(file).length(), opened);
                    else if (!read(resolver, uri, file)) { report(what, NOT_ZIP, name(resolver, uri)); return; }
                    report(what, DONE, name(resolver, uri));
                } catch (IOException | RuntimeException e) {
                    if (opened[0]) try { DocumentsContract.deleteDocument(resolver, uri); } catch (Exception gone) { }   // no half export stays; before the place was opened, the file the player chose to replace is still whole
                    report(what, FAILED, e.toString());
                }
            }
        }, "save-picker").start();
    }

    private static OutputStream output(ContentResolver resolver, Uri uri) throws IOException {
        OutputStream out;
        try { out = resolver.openOutputStream(uri, "wt"); }   // an existing file the player chose to replace is emptied first
        catch (IOException | RuntimeException e) { out = resolver.openOutputStream(uri, "w"); }   // (a provider without that mode)
        if (out == null) throw new IOException("the place cannot be written");
        return out;
    }

    /** opened[0]: set once the place is open for writing, so emptied. */
    private static void write(ContentResolver resolver, Uri uri, InputStream from, long size, boolean[] opened) throws IOException {
        byte[] buffer = new byte[1 << 16];
        try (InputStream in = from; OutputStream out = output(resolver, uri)) { opened[0] = true; copy(in, out, buffer, 0); }
        long have = 0;   // read back: a full disk or a lost network can show only now
        try (InputStream in = resolver.openInputStream(uri)) {
            if (in == null) return;
            for (int n; (n = in.read(buffer)) >= 0;) have += n;
        } catch (IOException | RuntimeException e) { return; }   // (a place that cannot be read back: the write itself reported no error)
        if (have != size) throw new IOException(have + " of " + size + " bytes were written");
    }

    private static boolean read(ContentResolver resolver, Uri uri, String file) throws IOException {
        try (InputStream in = resolver.openInputStream(uri)) {
            if (in == null) throw new IOException("the file cannot be read");
            byte[] buffer = new byte[1 << 16];
            int head = 0;
            for (int n; head < 4 && (n = in.read(buffer, head, buffer.length - head)) >= 0;) head += n;
            if (head < 4 || buffer[0] != 'P' || buffer[1] != 'K') return false;   // before a big file is copied for nothing
            try (OutputStream out = new FileOutputStream(file)) { copy(in, out, buffer, head); }
            return true;
        }
    }

    // ---- the sync folder (save_sync_android.c): <title ID>/ (and <title ID>.device/) with the save's own files, in a folder the player chose, its grant kept across starts.
    //      The app's side of it is a .zip as an export makes, which holds the same folders ----
    private static final int GRANT = Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_WRITE_URI_PERMISSION;
    private static final String DIR = DocumentsContract.Document.MIME_TYPE_DIR;

    private static final class Arriving extends IOException { Arriving(String name) { super("a sync app is still writing " + name); } }

    /** A file or folder of the sync folder. */
    private static final class Doc {
        final Uri uri; final boolean dir;
        Doc(Uri uri, boolean dir) { this.uri = uri; this.dir = dir; }
    }

    private static Uri root(Uri tree) { return DocumentsContract.buildDocumentUriUsingTree(tree, DocumentsContract.getTreeDocumentId(tree)); }

    private static TreeMap<String, Doc> list(ContentResolver resolver, Uri dir) throws IOException {
        TreeMap<String, Doc> out = new TreeMap<>();
        Uri list = DocumentsContract.buildChildDocumentsUriUsingTree(dir, DocumentsContract.getDocumentId(dir));
        try (Cursor c = resolver.query(list, new String[] {DocumentsContract.Document.COLUMN_DOCUMENT_ID, DocumentsContract.Document.COLUMN_DISPLAY_NAME,
                DocumentsContract.Document.COLUMN_MIME_TYPE}, null, null, null)) {
            if (c == null) throw new IOException("the folder cannot be listed");
            while (c.moveToNext()) {
                String n = c.getString(1);
                if (n == null || n.isEmpty() || n.indexOf('/') >= 0) throw new IOException("a file there has no usable name");
                if (out.put(n, new Doc(DocumentsContract.buildDocumentUriUsingTree(dir, c.getString(0)), DIR.equals(c.getString(2)))) != null)
                    throw new IOException("two files there are named " + n);   // (a cloud place can do that)
            }
        }
        return out;
    }

    /** The game's folder there, whatever the case of its letters; null when there is none. */
    private static String folder(TreeMap<String, Doc> top, String name) {
        if (top.containsKey(name) && top.get(name).dir) return name;
        for (String n : top.keySet()) if (n.equalsIgnoreCase(name) && top.get(n).dir) return n;
        return null;
    }

    /** What sync apps, emulators and PCs put beside a save's files (saves_android.c junk): neither read nor deleted. */
    private static boolean foreign(String name) {
        return name.equals(".DS_Store") || name.equals("Thumbs.db") || name.equals("desktop.ini") || name.equals(".nx_save_meta.bin") || name.contains(".sync-conflict-");
    }

    /** A file a sync app has not finished: Syncthing's, rclone's. */
    private static boolean arriving(String name) {
        return (name.startsWith(".syncthing.") || name.startsWith("~syncthing~")) && name.endsWith(".tmp") || name.endsWith(".partial");
    }

    private static int pack(ContentResolver resolver, Uri dir, String name, ZipOutputStream out, byte[] buffer) throws IOException {
        int files = 0;
        out.putNextEntry(new ZipEntry(name + "/")); out.closeEntry();
        for (Map.Entry<String, Doc> e : list(resolver, dir).entrySet()) {
            String n = e.getKey(); Doc d = e.getValue();
            if (foreign(n)) continue;
            if (arriving(n)) throw new Arriving(n);
            if (d.dir) { files += pack(resolver, d.uri, name + "/" + n, out, buffer); continue; }
            try (InputStream in = resolver.openInputStream(d.uri)) {
                if (in == null) throw new IOException(n + " cannot be read");
                out.putNextEntry(new ZipEntry(name + "/" + n)); copy(in, out, buffer, 0); out.closeEntry();
            }
            files++;
        }
        return files;
    }

    /** The folder's save as the .zip file; false when it has none. */
    private static boolean load(ContentResolver resolver, Uri tree, String id, String file) throws IOException {
        TreeMap<String, Doc> top = list(resolver, root(tree));
        int files = 0;
        try (ZipOutputStream out = new ZipOutputStream(new FileOutputStream(file))) {
            byte[] buffer = new byte[1 << 16];
            for (String name : new String[] {id, id + ".device"}) {
                String there = folder(top, name);
                if (there != null) files += pack(resolver, top.get(there).uri, name, out, buffer);
            }
        } catch (IOException | RuntimeException e) { new File(file).delete(); throw e; }
        if (files == 0) new File(file).delete();
        return files > 0;
    }

    /** The folder's save into file: 1, 0 when it has none, -1 failed, -2 no access, -3 a sync app is still writing it. */
    static int pull(Activity activity, byte[] tree, byte[] id, byte[] file) {
        try { return load(activity.getContentResolver(), Uri.parse(text(tree)), text(id), text(file)) ? 1 : 0; }
        catch (IOException | RuntimeException e) { return failed(e); }
    }

    private static Doc make(ContentResolver resolver, Uri dir, String name, boolean folder) throws IOException {
        // (application/octet-stream: the place adds no ending to the name)
        Uri uri = DocumentsContract.createDocument(resolver, dir, folder ? DIR : "application/octet-stream", name);
        if (uri == null) throw new IOException(name + " cannot be made");
        String got = name(resolver, uri);
        if (!name.equals(got)) {   // a name the place does not take: the save would come back with another one
            DocumentsContract.deleteDocument(resolver, uri);
            throw new IOException(name + " became " + got);
        }
        return new Doc(uri, folder);
    }

    private static boolean same(ContentResolver resolver, Uri uri, ZipEntry e, byte[] buffer) throws IOException {
        CRC32 crc = new CRC32(); long size = 0;
        try (InputStream in = resolver.openInputStream(uri)) {
            if (in == null) return false;
            for (int n; (n = in.read(buffer)) >= 0; size += n) crc.update(buffer, 0, n);
        }
        return size == e.getSize() && crc.getValue() == e.getCrc();
    }

    /** dir becomes the .zip's folder prefix: first everything new is written (a file that is the same already is left alone), then what the save no longer has goes. */
    private static void mirror(ContentResolver resolver, Uri dir, ZipFile zip, String prefix, byte[] buffer) throws IOException {
        TreeMap<String, ZipEntry> want = new TreeMap<>();   // null: a folder
        for (Enumeration<? extends ZipEntry> all = zip.entries(); all.hasMoreElements();) {
            ZipEntry e = all.nextElement(); String n = e.getName();
            if (!n.startsWith(prefix) || n.length() == prefix.length()) continue;
            n = n.substring(prefix.length()); int cut = n.indexOf('/');
            want.put(cut < 0 ? n : n.substring(0, cut), cut < 0 ? e : null);
        }
        TreeMap<String, Doc> have = list(resolver, dir);
        for (Map.Entry<String, ZipEntry> w : want.entrySet()) {
            String n = w.getKey(); ZipEntry e = w.getValue(); Doc d = have.get(n);
            if (d != null && d.dir != (e == null)) { DocumentsContract.deleteDocument(resolver, d.uri); d = null; }   // a file where the save has a folder, or the other way round
            boolean made = d == null;
            if (made) d = make(resolver, dir, n, e == null);
            if (e == null) mirror(resolver, d.uri, zip, prefix + n + "/", buffer);
            else if (made || !same(resolver, d.uri, e, buffer)) write(resolver, d.uri, zip.getInputStream(e), e.getSize(), new boolean[1]);
        }
        for (Map.Entry<String, Doc> h : have.entrySet()) if (!want.containsKey(h.getKey())) remove(resolver, h.getKey(), h.getValue());
    }

    /** A file or folder the save no longer has; false when something foreign in it keeps it. */
    private static boolean remove(ContentResolver resolver, String name, Doc d) throws IOException {
        if (foreign(name)) return false;
        boolean empty = true;
        if (d.dir) for (Map.Entry<String, Doc> e : list(resolver, d.uri).entrySet()) empty &= remove(resolver, e.getKey(), e.getValue());
        if (empty && !DocumentsContract.deleteDocument(resolver, d.uri)) throw new IOException(name + " cannot be deleted");
        return empty;
    }

    /** The .zip file's save into the folder, as loose files: 0, -1 failed, -2 no access. */
    static int push(Activity activity, byte[] tree, byte[] id, byte[] file) {
        try (ZipFile zip = new ZipFile(text(file))) {
            ContentResolver resolver = activity.getContentResolver();
            Uri top = root(Uri.parse(text(tree)));
            TreeMap<String, Doc> have = list(resolver, top);
            for (String name : new String[] {text(id), text(id) + ".device"}) {
                boolean want = false;
                for (Enumeration<? extends ZipEntry> all = zip.entries(); !want && all.hasMoreElements();) want = all.nextElement().getName().startsWith(name + "/");
                String there = folder(have, name);
                if (want) mirror(resolver, (there != null ? have.get(there) : make(resolver, top, name, true)).uri, zip, name + "/", new byte[1 << 16]);
                else if (there != null) remove(resolver, there, have.get(there));
            }
            return 0;
        } catch (IOException | RuntimeException e) { return failed(e); }
    }

    static void release(Activity activity, byte[] tree) {
        try { activity.getContentResolver().releasePersistableUriPermission(Uri.parse(text(tree)), GRANT); } catch (RuntimeException e) { }
    }

    private static int failed(Exception e) {
        android.util.Log.e("dmhost", "[saves] sync folder", e);
        return e instanceof SecurityException ? -2 : e instanceof Arriving ? -3 : -1;
    }

    private static String text(byte[] utf8) { return new String(utf8, StandardCharsets.UTF_8); }

    private static void copy(InputStream in, OutputStream out, byte[] buffer, int have) throws IOException {
        for (int n = have; n >= 0; n = in.read(buffer)) out.write(buffer, 0, n);
    }

    private static String name(ContentResolver resolver, Uri uri) {
        try (Cursor c = resolver.query(uri, new String[] {OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            if (c != null && c.moveToFirst() && c.getString(0) != null) return c.getString(0);
        } catch (RuntimeException e) { }
        return uri.getLastPathSegment();
    }
}
