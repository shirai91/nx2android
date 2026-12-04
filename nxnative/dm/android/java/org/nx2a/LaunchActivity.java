package org.nx2a;

import android.app.Activity;
import android.content.Intent;
import android.content.pm.ActivityInfo;
import android.content.pm.PackageManager;
import android.os.Bundle;
import android.util.Log;
import android.view.DisplayCutout;
import android.view.View;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.TextView;

import java.lang.ref.WeakReference;

public final class LaunchActivity extends Activity {
    private static final String EXTRA_LAUNCH_GAME = "org.nx2a.extra.LAUNCH_GAME";
    private static final String META_GAME_ACTIVITY = "org.nx2a.game_activity";
    private static final String DEFAULT_GAME_ACTIVITY = "org.nx2a.ImportActivity";
    private static WeakReference<LaunchActivity> current = new WeakReference<>(null);
    private static DriverStore.State cachedState;
    private static String opStatus;

    private TextView driverStatus, feedback;
    private ProgressBar progress;
    private Button playButton, systemButton, defaultButton;
    private boolean launching;

    @Override protected void onCreate(Bundle state) {
        setTheme(android.R.style.Theme_Material_Light_NoActionBar);
        super.onCreate(state);
        // Ensure Android creates /sdcard/Android/data/<pkg>/files without starting NativeActivity or loading a GPU driver.
        getExternalFilesDir(null);
        if (!DriverStore.isLaunchPinned()) {
            DriverStore.cleanupStaleAsync(getApplicationContext());
        }
        if (maybeAutoLaunch(getIntent())) return;

        float d = getResources().getDisplayMetrics().density;
        int pad = (int) (16 * d + 0.5f), gap = (int) (10 * d + 0.5f);
        ScrollView scroll = new ScrollView(this);
        scroll.setOnApplyWindowInsetsListener((view, insets) -> {
            DisplayCutout c = insets.getDisplayCutout();
            int l = insets.getSystemWindowInsetLeft(), t = insets.getSystemWindowInsetTop();
            int r = insets.getSystemWindowInsetRight(), b = insets.getSystemWindowInsetBottom();
            if (c != null) {
                l = Math.max(l, c.getSafeInsetLeft()); t = Math.max(t, c.getSafeInsetTop());
                r = Math.max(r, c.getSafeInsetRight()); b = Math.max(b, c.getSafeInsetBottom());
            }
            view.setPadding(pad + l, pad + t, pad + r, pad + b);
            return insets;
        });

        LinearLayout layout = new LinearLayout(this);
        layout.setOrientation(LinearLayout.VERTICAL);
        scroll.addView(layout);

        TextView title = new TextView(this);
        CharSequence label = getApplicationInfo().loadLabel(getPackageManager());
        title.setText(label != null && label.length() > 0 ? label : "NX2A");
        title.setTextSize(20f);
        layout.addView(title);

        driverStatus = new TextView(this);
        driverStatus.setPadding(0, gap, 0, 0);
        layout.addView(driverStatus);

        TextView notice = new TextView(this);
        notice.setPadding(0, gap / 2, 0, gap);
        notice.setText("Pre-Vulkan startup and GPU driver recovery. Import and manage custom GPU drivers in Pause → Game. If a custom driver fails on launch, choose System Driver or Use Build Default here, then tap Play.");
        layout.addView(notice);

        feedback = new TextView(this);
        feedback.setPadding(0, 0, 0, gap);
        feedback.setVisibility(View.GONE);
        layout.addView(feedback);

        progress = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        progress.setIndeterminate(true);
        progress.setVisibility(View.GONE);
        layout.addView(progress);

        playButton = addButton(layout, "Play", v -> launchGame());
        systemButton = addButton(layout, "System Driver", v -> runDriverOp(
                "Switching to System GPU driver...",
                DriverStore::setSystem,
                "System GPU driver selected for next launch. Tap Play."));
        defaultButton = addButton(layout, "Use Build Default", v -> runDriverOp(
                "Restoring build default driver...",
                DriverStore::resetDefault,
                "Build default GPU driver selected for next launch. Tap Play."));

        setContentView(scroll);
        scroll.requestApplyInsets();
    }

    @Override protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        setIntent(intent);
        maybeAutoLaunch(intent);
    }

    @Override protected void onResume() {
        super.onResume();
        current = new WeakReference<>(this);
        syncUi();
    }

    @Override protected void onPause() {
        if (current.get() == this) current.clear();
        super.onPause();
    }

    @Override public void onBackPressed() {
        if (!DriverFlow.isBusy() && !launching) super.onBackPressed();
    }

    private Button addButton(LinearLayout parent, String text, View.OnClickListener listener) {
        Button b = new Button(this);
        b.setText(text);
        b.setOnClickListener(listener);
        parent.addView(b);
        return b;
    }

    private boolean maybeAutoLaunch(Intent intent) {
        return intent != null && intent.getBooleanExtra(EXTRA_LAUNCH_GAME, false)
                && !DriverFlow.isBusy() && !launching && launchGame();
    }

    private void syncUi() {
        if (driverStatus == null) return;
        boolean busy = DriverFlow.isBusy();
        if (!busy) cachedState = DriverStore.load(this);
        driverStatus.setText("Selected for next launch: " + (cachedState != null ? cachedState.summary() : "updating..."));
        boolean locked = busy || launching;
        playButton.setEnabled(!locked);
        systemButton.setEnabled(!locked);
        defaultButton.setEnabled(!locked && cachedState != null && cachedState.mode != DriverStore.Mode.DEFAULT);
        progress.setVisibility(busy ? View.VISIBLE : View.GONE);
        if (busy) getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        else getWindow().clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        if (opStatus != null && !opStatus.isEmpty()) {
            feedback.setText(opStatus);
            feedback.setVisibility(View.VISIBLE);
        } else {
            feedback.setVisibility(View.GONE);
        }
    }

    private boolean launchGame() {
        if (DriverFlow.isBusy() || launching) return false;
        launching = true;
        syncUi();
        DriverStore.pinLaunchSlot(this);
        String target = DEFAULT_GAME_ACTIVITY;
        try {
            ActivityInfo info = getPackageManager().getActivityInfo(getComponentName(), PackageManager.GET_META_DATA);
            if (info.metaData != null) {
                String name = info.metaData.getString(META_GAME_ACTIVITY);
                if (name != null && !name.isEmpty()) target = name;
            }
        } catch (PackageManager.NameNotFoundException ignored) {
        }
        try {
            startActivity(new Intent().setClassName(this, target));
            finish();
            return true;
        } catch (RuntimeException e) {
            launching = false;
            Log.e("nx2a", "[RED] Failed to launch game activity " + target, e);
            opStatus = "Cannot launch game: " + e.getMessage();
            syncUi();
            return false;
        }
    }

    private void runDriverOp(String progressText, DriverFlow.DriverOp op, String successMsg) {
        if (DriverFlow.isBusy() || launching) return;
        opStatus = progressText;
        boolean started = DriverFlow.runAsync(this, op, (ok, st, err) -> {
            opStatus = ok ? successMsg : "Action failed: " + err + "\nPrevious driver selection was kept.";
            LaunchActivity a = current.get();
            if (a != null && !a.isFinishing() && !a.isDestroyed()) a.syncUi();
        });
        if (!started) opStatus = "A GPU driver action is already in progress.";
        syncUi();
    }
}
