package org.nx2a;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.content.Intent;
import android.net.Uri;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.RadioButton;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;

import java.lang.ref.WeakReference;

final class DriverFlow {
    static final int REQUEST_DRIVER = 0x4452;
    private static final String TRUSTED_NOTICE =
            "Import GPU driver ZIPs (such as Turnip) from trusted sources only.";
    private static final String RESTART_NOTICE =
            "Changes take effect on the next app launch. Close and reopen the app to apply (the app will not restart automatically).";

    private static final Handler MAIN = new Handler(Looper.getMainLooper());
    private static WeakReference<Activity> activity = new WeakReference<>(null);
    private static boolean opBusy;
    private static boolean picking;
    private static String notice;
    private static boolean imported;
    private static String lastActiveDriver = "";

    interface DriverOp {
        DriverStore.State run(Context ctx) throws Exception;
    }

    interface OpCallback {
        void onDone(boolean ok, DriverStore.State state, String errorMessage);
    }

    private DriverFlow() {}

    static boolean isBusy() {
        return opBusy || picking;
    }

    static Intent buildPickerIntent() {
        return new Intent(Intent.ACTION_OPEN_DOCUMENT)
                .addCategory(Intent.CATEGORY_OPENABLE)
                .setType("*/*")
                .putExtra(Intent.EXTRA_MIME_TYPES, new String[]{
                        "application/zip", "application/x-zip-compressed", "application/octet-stream"
                });
    }

    static boolean runAsync(Context context, DriverOp op, OpCallback callback) {
        if (opBusy) return false;
        opBusy = true;
        Context appCtx = context.getApplicationContext();
        new Thread(() -> {
            DriverStore.State state = null;
            String error = null;
            try {
                state = op.run(appCtx);
            } catch (Exception e) {
                Log.e("nx2a", "[RED] GPU driver action failed", e);
                error = e.getMessage() != null && !e.getMessage().isEmpty() ? e.getMessage() : e.toString();
            }
            DriverStore.State finalState = state;
            String finalError = error;
            MAIN.post(() -> {
                opBusy = false;
                if (callback != null) callback.onDone(finalError == null, finalState, finalError);
            });
        }, "gpu-driver-op").start();
        return true;
    }

    static void attach(Activity a) {
        activity = new WeakReference<>(a);
        if (notice != null && !a.isFinishing() && !a.isDestroyed()) {
            String message = notice;
            boolean canManage = imported;
            notice = null;
            imported = false;
            AlertDialog.Builder dialog = new AlertDialog.Builder(a)
                    .setTitle("GPU Driver Import")
                    .setMessage(message)
                    .setPositiveButton("OK", null);
            if (canManage) {
                dialog.setNeutralButton("Manage Drivers", (d, w) -> openManage(a, lastActiveDriver));
            }
            dialog.show();
        }
    }

    static void detach(Activity a) {
        if (activity.get() == a) activity.clear();
    }

    static void openImport(Activity a, String activeDriver) {
        a.runOnUiThread(() -> {
            rememberActive(activeDriver);
            if (a.isFinishing() || a.isDestroyed()) return;
            if (!DriverStore.hasAdrenotools(a)) {
                new AlertDialog.Builder(a)
                        .setTitle("GPU Driver Import")
                        .setMessage("This APK does not include libadrenotools hooks.")
                        .setPositiveButton("OK", null)
                        .show();
                return;
            }
            if (opBusy || picking) {
                new AlertDialog.Builder(a)
                        .setTitle("GPU Driver Import")
                        .setMessage("A GPU driver action is already in progress.")
                        .setPositiveButton("OK", null)
                        .show();
                return;
            }
            picking = true;
            Toast.makeText(a, "Select a GPU driver ZIP from a trusted source.", Toast.LENGTH_SHORT).show();
            try {
                a.startActivityForResult(buildPickerIntent(), REQUEST_DRIVER);
            } catch (RuntimeException e) {
                picking = false;
                showNotice("Cannot open the file picker: " + e.getMessage(), false);
            }
        });
    }

    static void result(Activity a, int request, int result, Intent data) {
        if (request != REQUEST_DRIVER) return;
        picking = false;
        if (result != Activity.RESULT_OK || data == null || data.getData() == null) return;
        Uri uri = data.getData();
        Toast.makeText(a, "Importing GPU driver ZIP from trusted source...", Toast.LENGTH_LONG).show();
        if (!runAsync(a, ctx -> DriverStore.importZip(ctx, uri), (ok, st, err) -> {
            if (ok && st != null) {
                showNotice("Selected for next launch:\n" + st.summary()
                        + "\n\n" + RESTART_NOTICE + "\n\n" + TRUSTED_NOTICE, true);
            } else {
                showNotice("Import failed: " + err + "\n\nPrevious driver selection was kept.", false);
            }
        })) {
            showNotice("A GPU driver action is already in progress.", false);
        }
    }

    static void openManage(Activity a, String activeDriver) {
        a.runOnUiThread(() -> {
            rememberActive(activeDriver);
            if (a.isFinishing() || a.isDestroyed()) return;
            if (!DriverStore.hasAdrenotools(a)) {
                new AlertDialog.Builder(a)
                        .setTitle("Manage Drivers")
                        .setMessage("This APK does not include libadrenotools hooks.")
                        .setPositiveButton("OK", null)
                        .show();
                return;
            }
            if (opBusy || picking) {
                new AlertDialog.Builder(a)
                        .setTitle("Manage Drivers")
                        .setMessage("A GPU driver action is already in progress.")
                        .setPositiveButton("OK", null)
                        .show();
                return;
            }
            showManage(a, null);
        });
    }

    private static void showManage(Activity a, String feedback) {
        if (a.isFinishing() || a.isDestroyed()) return;
        DriverStore.State st = DriverStore.load(a);
        String active = lastActiveDriver != null && !lastActiveDriver.isEmpty() ? lastActiveDriver : "Unknown";
        StringBuilder message = new StringBuilder();
        message.append("Active this launch: ").append(active)
                .append("\nSelected for next launch: ").append(st.summary())
                .append("\n\n").append(RESTART_NOTICE)
                .append("\n\n").append(TRUSTED_NOTICE);
        if (feedback != null && !feedback.isEmpty()) {
            message.append("\n\n").append(feedback);
        }

        float density = a.getResources().getDisplayMetrics().density;
        int padding = (int) (20 * density);
        LinearLayout content = new LinearLayout(a);
        content.setOrientation(LinearLayout.VERTICAL);
        content.setPadding(padding, padding / 2, padding, padding / 2);

        TextView text = new TextView(a);
        text.setText(message.toString());
        content.addView(text);

        AlertDialog shown = new AlertDialog.Builder(a)
                .setTitle("Manage Drivers")
                .setPositiveButton("Done", null)
                .create();

        RadioButton defaultBtn = addRadioRow(a, content, "Build Default", st.mode == DriverStore.Mode.DEFAULT, null);
        RadioButton systemBtn = addRadioRow(a, content, "System Driver", st.mode == DriverStore.Mode.SYSTEM, null);
        if (st.mode == DriverStore.Mode.CUSTOM) {
            Button removeBtn = new Button(a);
            removeBtn.setText("Remove");
            removeBtn.setOnClickListener(v -> new AlertDialog.Builder(a)
                    .setTitle("Remove imported driver")
                    .setMessage("Remove " + st.displayName + "?\n\nNext launch will use Build Default. "
                            + "The currently loaded driver stays active until you close and reopen the app.")
                    .setNegativeButton("Cancel", null)
                    .setPositiveButton("Remove", (d, w) -> {
                        shown.dismiss();
                        runManageAction(a, "Removing imported driver...",
                                DriverStore::resetDefault,
                                "Imported driver removed. Build Default will be used on the next app launch.");
                    })
                    .show());
            addRadioRow(a, content, st.summary(), true, removeBtn);
        }

        ScrollView scroll = new ScrollView(a);
        scroll.addView(content);
        shown.setView(scroll);
        shown.show();

        defaultBtn.setOnClickListener(v -> {
            if (st.mode == DriverStore.Mode.DEFAULT) return;
            shown.dismiss();
            runManageAction(a, "Selecting Build Default...",
                    DriverStore::resetDefault,
                    "Build Default selected for next launch.");
        });
        systemBtn.setOnClickListener(v -> {
            if (st.mode == DriverStore.Mode.SYSTEM) return;
            shown.dismiss();
            runManageAction(a, "Selecting System Driver...",
                    DriverStore::setSystem,
                    "System Driver selected for next launch.");
        });
    }

    private static RadioButton addRadioRow(Activity a, LinearLayout parent, String label, boolean checked, Button trailing) {
        LinearLayout row = new LinearLayout(a);
        RadioButton button = new RadioButton(a);
        button.setId(ViewGroup.generateViewId());
        button.setText(label);
        button.setChecked(checked);
        row.addView(button, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1));
        if (trailing != null) row.addView(trailing);
        parent.addView(row);
        return button;
    }

    private static void runManageAction(Activity a, String progressMsg, DriverOp op, String successMsg) {
        if (a.isFinishing() || a.isDestroyed()) return;
        AlertDialog progress = new AlertDialog.Builder(a)
                .setMessage(progressMsg)
                .setCancelable(false)
                .show();
        if (!runAsync(a, op, (ok, st, err) -> {
            try { if (progress.isShowing()) progress.dismiss(); } catch (IllegalArgumentException ignored) {}
            if (a.isFinishing() || a.isDestroyed()) return;
            showManage(a, ok ? successMsg : "Action failed: " + err + " Previous driver selection was kept.");
        })) {
            try { if (progress.isShowing()) progress.dismiss(); } catch (IllegalArgumentException ignored) {}
            showManage(a, "A GPU driver action is already in progress.");
        }
    }

    private static void rememberActive(String activeDriver) {
        if (activeDriver != null && !activeDriver.isEmpty()) {
            lastActiveDriver = activeDriver;
        }
    }

    private static void showNotice(String message, boolean wasImported) {
        notice = message;
        imported = wasImported;
        Activity a = activity.get();
        if (a != null) attach(a);
    }
}
