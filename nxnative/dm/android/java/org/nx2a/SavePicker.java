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
    static final int EXPORT = 1, IMPORT = 2;                              // save_picker_android.h DM_PICK_*
    static final int DONE = 0, CANCELLED = 1, FAILED = 2, NO_PICKER = 3, NOT_ZIP = 4;
    private static final String TAG = "nx2a-saves";
    private static boolean watching;
    private String path;   // the app's file: read by an export, written by an import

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
        path = file;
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
        final String file = path;
        new Thread(new Runnable() {   // the place may be on a network
            @Override public void run() {
                try {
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
