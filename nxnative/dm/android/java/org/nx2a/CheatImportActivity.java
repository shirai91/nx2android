package org.nx2a;

import android.app.AlertDialog;
import android.app.NativeActivity;
import android.content.ActivityNotFoundException;
import android.content.Intent;
import android.database.Cursor;
import android.net.Uri;
import android.provider.OpenableColumns;
import android.widget.Toast;

import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/** Optional on-device file picker. The native Cheats tab owns the list and its switches. */
public class CheatImportActivity extends NativeActivity {
    static { System.loadLibrary("dmhost"); }
    private static native String cheatBuild();
    private static native String cheatDirectory();
    private static native void importFinished();
    private static final int PICK_CHEAT = 0x4349;
    private final ExecutorService reader = Executors.newSingleThreadExecutor();
    private boolean picking;

    public void pickCheatFile() {
        runOnUiThread(() -> {
            if (picking) return;
            if (cheatBuild().isEmpty() || cheatDirectory().isEmpty()) {
                message("Wait for the game to load first.");
                return;
            }
            Intent open = new Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*");
            try {
                startActivityForResult(open, PICK_CHEAT);
                picking = true;
            } catch (ActivityNotFoundException error) {
                message("No document picker is available.");
            }
        });
    }

    @Override protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (request != PICK_CHEAT) return;
        if (result != RESULT_OK || data == null || data.getData() == null) {
            picking = false;
            return;
        }
        Uri uri = data.getData();
        String build = cheatBuild();
        File folder = new File(cheatDirectory());
        reader.execute(() -> {
            try {
                String name;
                try (Cursor names = getContentResolver().query(uri, new String[]{OpenableColumns.DISPLAY_NAME}, null, null, null)) {
                    name = names != null && names.moveToFirst() ? names.getString(0) : null;
                }
                try (InputStream in = getContentResolver().openInputStream(uri)) {
                    File staged = CheatImportFile.stage(folder, build, name, in);
                    runOnUiThread(() -> offer(staged, new File(folder, build + ".txt")));
                }
            } catch (IOException | RuntimeException error) {
                runOnUiThread(() -> { picking = false; message("Import failed: " + error.getMessage()); });
            }
        });
    }

    private void offer(File staged, File target) {
        if (isFinishing() || isDestroyed()) {
            staged.delete();
            return;
        }
        if (!target.exists()) {
            install(staged, target);
            return;
        }
        AlertDialog prompt = new AlertDialog.Builder(this)
            .setMessage("Replace the cheat list for " + target.getName() + "? The new list will start off.")
            .setNegativeButton("Cancel", null)
            .setPositiveButton("Replace", (dialog, which) -> install(staged, target)).create();
        prompt.setOnDismissListener(dialog -> { staged.delete(); picking = false; });
        prompt.show();
    }

    private void install(File staged, File target) {
        try {
            Files.move(staged.toPath(), target.toPath(), StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
            importFinished();
            message("Imported. Open Cheat list to choose entries.");
        } catch (IOException error) {
            message("Import failed: " + error.getMessage());
        } finally {
            picking = false;
            staged.delete();
        }
    }

    private void message(String text) { Toast.makeText(this, text, Toast.LENGTH_LONG).show(); }
    @Override protected void onDestroy() { reader.shutdownNow(); super.onDestroy(); }
}
