package org.nx2a;

import android.app.NativeActivity;
import android.content.Intent;
import android.os.Bundle;

public class ImportActivity extends NativeActivity {
    public boolean hasDriverImport() { return DriverStore.hasAdrenotools(this); }
    public void importDriverZip(String activeDriver) { DriverFlow.openImport(this, activeDriver); }
    public void manageDrivers(String activeDriver) { DriverFlow.openManage(this, activeDriver); }
    @Override protected void onCreate(Bundle state) {
        DriverStore.pinLaunchSlot(this);
        super.onCreate(state);
    }
    @Override protected void onResume() { super.onResume(); DriverFlow.attach(this); }
    @Override protected void onPause() { DriverFlow.detach(this); super.onPause(); }
    @Override protected void onDestroy() { DriverFlow.detach(this); super.onDestroy(); }
    @Override protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        DriverFlow.result(this, request, result, data);
    }
}
