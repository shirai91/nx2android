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
    private String ending; // FOLDER: how the name of this game's file ends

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
        final String file = path, suffix = ending;
        new Thread(new Runnable() {   // the place may be on a network
            @Override public void run() {
                try {
                    if (what == FOLDER) {
                        resolver.takePersistableUriPermission(uri, GRANT);
                        report(what, load(resolver, uri, suffix, file) ? FOUND : DONE, uri.toString());
                        return;
                    }
                    if (what == EXPORT) write(resolver, uri, file);
                    else if (!read(resolver, uri, file)) { report(what, NOT_ZIP, name(resolver, uri)); return; }
                    report(what, DONE, name(resolver, uri));
                } catch (IOException | RuntimeException e) {
                    if (what == EXPORT) try { DocumentsContract.deleteDocument(resolver, uri); } catch (Exception gone) { }   // no half export stays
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

    private static void write(ContentResolver resolver, Uri uri, String file) throws IOException {
        byte[] buffer = new byte[1 << 16];
        try (InputStream in = new FileInputStream(file); OutputStream out = output(resolver, uri)) { copy(in, out, buffer, 0); }
        long size = new File(file).length(), have = 0;   // read back: a full disk or a lost network can show only now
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

    // ---- the sync folder (save_sync_android.c): one .zip for each game in a folder the player chose, its grant kept across starts ----
    private static final int GRANT = Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_WRITE_URI_PERMISSION;

    /** The file in the folder whose name ends with suffix, null when there is none. */
    private static Uri find(ContentResolver resolver, Uri tree, String suffix) throws IOException {
        Uri list = DocumentsContract.buildChildDocumentsUriUsingTree(tree, DocumentsContract.getTreeDocumentId(tree)), found = null;
        String best = null;
        try (Cursor c = resolver.query(list, new String[] {DocumentsContract.Document.COLUMN_DOCUMENT_ID, DocumentsContract.Document.COLUMN_DISPLAY_NAME}, null, null, null)) {
            if (c == null) throw new IOException("the folder cannot be listed");
            while (c.moveToNext()) {   // (more than one: always the same one)
                String n = c.getString(1);
                if (n == null || !n.endsWith(suffix) || (best != null && best.compareTo(n) <= 0)) continue;
                best = n; found = DocumentsContract.buildDocumentUriUsingTree(tree, c.getString(0));
            }
        }
        return found;
    }

    private static boolean load(ContentResolver resolver, Uri tree, String suffix, String file) throws IOException {
        Uri doc = find(resolver, tree, suffix);
        if (doc == null) return false;
        try (InputStream in = resolver.openInputStream(doc); OutputStream out = new FileOutputStream(file)) {
            if (in == null) throw new IOException("the file cannot be read");
            copy(in, out, new byte[1 << 16], 0);
        }
        return true;
    }

    /** The folder's file into file: 1, 0 when it has none, -1 failed, -2 no access. */
    static int pull(Activity activity, byte[] tree, byte[] suffix, byte[] file) {
        try { return load(activity.getContentResolver(), Uri.parse(text(tree)), text(suffix), text(file)) ? 1 : 0; }
        catch (IOException | RuntimeException e) { return failed(e); }
    }

    /** file into the folder, over the game's file there or as name: 0, -1 failed, -2 no access. */
    static int push(Activity activity, byte[] tree, byte[] suffix, byte[] file, byte[] name) {
        try {
            ContentResolver resolver = activity.getContentResolver();
            Uri folder = Uri.parse(text(tree)), doc = find(resolver, folder, text(suffix));
            if (doc == null) doc = DocumentsContract.createDocument(resolver,
                    DocumentsContract.buildDocumentUriUsingTree(folder, DocumentsContract.getTreeDocumentId(folder)), "application/zip", text(name));
            if (doc == null) throw new IOException("the file cannot be made");
            write(resolver, doc, text(file));
            return 0;
        } catch (IOException | RuntimeException e) { return failed(e); }
    }

    static void release(Activity activity, byte[] tree) {
        try { activity.getContentResolver().releasePersistableUriPermission(Uri.parse(text(tree)), GRANT); } catch (RuntimeException e) { }
    }

    private static int failed(Exception e) {
        android.util.Log.e("dmhost", "[saves] sync folder", e);
        return e instanceof SecurityException ? -2 : -1;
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
