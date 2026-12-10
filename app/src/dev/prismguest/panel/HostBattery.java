// SPDX-License-Identifier: GPL-3.0-or-later
package dev.prismguest.panel;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.os.BatteryManager;
import android.os.Build;
import android.os.PowerManager;
import android.util.AtomicFile;
import android.util.Log;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;

final class HostBattery extends BroadcastReceiver {
    private static HostBattery instance;
    private final AtomicFile state;
    private final AtomicFile diagnostics;
    private final PowerManager power;
    private String previous;
    private String previousDiagnostics;

    private HostBattery(Context app) {
        power = app.getSystemService(PowerManager.class);
        diagnostics = new AtomicFile(new File(app.getFilesDir(), "host-power-state.txt"));
        state = new AtomicFile(new File(app.getFilesDir(), "host-battery-v1"));
    }

    // Keep receiving changes while the guest runs, including after the panel activity stops.
    static synchronized void start(Context context) {
        if (instance != null) return;
        Context app = context.getApplicationContext();
        HostBattery receiver = new HostBattery(app);
        IntentFilter filter = new IntentFilter(Intent.ACTION_BATTERY_CHANGED);
        filter.addAction(PowerManager.ACTION_POWER_SAVE_MODE_CHANGED);
        Intent sticky = app.registerReceiver(receiver, filter);
        if (Build.VERSION.SDK_INT >= 29 && receiver.power != null) {
            receiver.power.addThermalStatusListener(status -> receiver.recordPowerState());
        }
        receiver.recordPowerState();
        if (sticky != null) receiver.onReceive(app, sticky);
        instance = receiver;
    }

    @Override public synchronized void onReceive(Context c, Intent data) {
        recordPowerState();
        if (!Intent.ACTION_BATTERY_CHANGED.equals(data.getAction())) return;
        int level = data.getIntExtra(BatteryManager.EXTRA_LEVEL, -1);
        int scale = data.getIntExtra(BatteryManager.EXTRA_SCALE, -1);
        if (level < 0 || scale <= 0 || level > scale) return;
        int status = data.getIntExtra(BatteryManager.EXTRA_STATUS, BatteryManager.BATTERY_STATUS_UNKNOWN);
        int percent = (int)((100L * level + scale / 2L) / scale);
        String sample = percent + " " + (data.getBooleanExtra(BatteryManager.EXTRA_PRESENT, true) ? 1 : 0)
                + " " + (data.getIntExtra(BatteryManager.EXTRA_PLUGGED, 0) != 0 ? 1 : 0)
                + " " + (status == BatteryManager.BATTERY_STATUS_CHARGING ? 1 : 0)
                + " " + (status == BatteryManager.BATTERY_STATUS_FULL ? 1 : 0) + "\n";
        if (!sample.equals(previous) && write(state, sample)) previous = sample;
    }

    private synchronized void recordPowerState() {
        if (power == null) return;
        String thermal = Build.VERSION.SDK_INT >= 29 ? Integer.toString(power.getCurrentThermalStatus()) : "unknown";
        String sample = "powerSave=" + power.isPowerSaveMode() + " thermalStatus=" + thermal + "\n";
        if (!sample.equals(previousDiagnostics) && write(diagnostics, sample)) previousDiagnostics = sample;
    }

    private static boolean write(AtomicFile file, String sample) {
        FileOutputStream out = null;
        try {
            out = file.startWrite();
            out.write(sample.getBytes(StandardCharsets.US_ASCII));
            file.finishWrite(out);
            return true;
        } catch (IOException e) {
            if (out != null) file.failWrite(out);
            Log.w("PrismGuest", "Could not update power diagnostics or the guest battery reading", e);
            return false;
        }
    }
}
