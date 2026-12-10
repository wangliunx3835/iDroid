// SPDX-License-Identifier: GPL-3.0-or-later

package dev.prismguest.panel;

import android.app.Activity;
import android.os.Bundle;
import android.view.KeyEvent;
import android.view.WindowManager;
import android.window.BackEvent;
import android.window.OnBackAnimationCallback;
import android.window.OnBackInvokedDispatcher;

/**
 * The iPhone that runs on this device: boots it (Kernel) and shows its screen, on the whole
 * of this one's, with its sound. The Android volume keys are the phone's volume keys; there
 * is no side button (iOS is set not to lock: tools/fwprep/data.go).
 */
public final class MainActivity extends Activity {
    private PanelLink link;
    private AudioLink sound;
    private PanelView panel;
    private HomeReady homeReady;
    private android.os.FileObserver gpuFaultObserver;
    private android.app.AlertDialog gpuFaultDialog;
    private int startGeneration;
    private boolean faultDismissed;
    private boolean recovering;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        if (Setup.needed(this)) {  // a device not set up yet: the guide first
            startActivity(new android.content.Intent(this, SetupActivity.class));
            finish();
            return;
        }
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);

        panel = new PanelView(this);
        link = new PanelLink(panel);
        panel.setLink(link);
        homeReady = new HomeReady(this, panel);
        setContentView(panel);
        ImmersiveWindow.configure(getWindow());
        if (android.os.Build.VERSION.SDK_INT >= 34) followBackGestures();
        else if (android.os.Build.VERSION.SDK_INT >= 33) takeBack();
        if (savedInstanceState == null) Installer.handle(this, getIntent());  // IPA files (InstallActivity)
        UpdateCheck.onLaunch(this);  // a newer release on GitHub: offered in a dialog
    }

    @Override
    protected void onNewIntent(android.content.Intent intent) {
        super.onNewIntent(intent);
        Installer.handle(this, intent);
    }

    /** A back with no gesture to follow: nothing on iOS; with no iOS on the panel, out of the app. */
    private void backWithoutGesture() {
        if (!panel.showsIos()) moveTaskToBack(true);
    }

    /**
     * Android's back gesture from the left edge is iOS's, as it happens: the system tells how
     * the finger moves from the moment it takes the gesture, and the panel's finger moves with
     * it (PanelView.backStart). One from the right edge (iOS has none there) and a back with
     * no gesture (the button, which gets onBackInvoked alone) are backWithoutGesture: nothing,
     * or with no iOS on the panel, out of the app.
     */
    @android.annotation.TargetApi(34)
    private void followBackGestures() {
        getOnBackInvokedDispatcher().registerOnBackInvokedCallback(OnBackInvokedDispatcher.PRIORITY_DEFAULT,
                new OnBackAnimationCallback() {
                    private boolean following;  // a gesture under way, which iOS takes

                    @Override
                    public void onBackStarted(BackEvent e) {
                        // iOS has no back from the right edge: that one ends in backWithoutGesture.
                        following = e.getSwipeEdge() != BackEvent.EDGE_RIGHT && panel.backStart(e.getTouchX(), e.getTouchY());
                    }

                    @Override
                    public void onBackProgressed(BackEvent e) {
                        if (following) panel.backMove(e.getTouchX(), e.getTouchY());
                    }

                    @Override
                    public void onBackCancelled() {
                        if (following) panel.backEnd(false);
                        following = false;
                    }

                    @Override
                    public void onBackInvoked() {
                        boolean wasFollowing = following;
                        following = false;
                        if (wasFollowing) panel.backEnd(true);
                        else backWithoutGesture();
                    }
                });
    }

    /** Android 13: back is a callback, with nothing of the gesture before its end. */
    @android.annotation.TargetApi(33)
    private void takeBack() {
        getOnBackInvokedDispatcher().registerOnBackInvokedCallback(OnBackInvokedDispatcher.PRIORITY_DEFAULT,
                this::backWithoutGesture);
    }

    @Override
    public boolean dispatchKeyEvent(KeyEvent e) {
        if (panel == null) return super.dispatchKeyEvent(e);
        // Before Android 13 back is a key (from 13 on, onCreate's callback has it), with nothing
        // of the gesture before its end.
        if (e.getKeyCode() == KeyEvent.KEYCODE_BACK) {
            if (e.getAction() == KeyEvent.ACTION_UP && !e.isCanceled()) backWithoutGesture();
            return true;
        }
        int usage;
        switch (e.getKeyCode()) {
            case KeyEvent.KEYCODE_VOLUME_UP: usage = PanelLink.USAGE_VOLUME_UP; break;
            case KeyEvent.KEYCODE_VOLUME_DOWN: usage = PanelLink.USAGE_VOLUME_DOWN; break;
            default: return super.dispatchKeyEvent(e);
        }
        if (e.getRepeatCount() == 0 && (e.getAction() == KeyEvent.ACTION_DOWN || e.getAction() == KeyEvent.ACTION_UP))
            link.key(usage, e.getAction() == KeyEvent.ACTION_DOWN);
        return true;
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus && panel != null) ImmersiveWindow.hideBars(getWindow());
    }

    @Override
    protected void onStart() {
        super.onStart();
        if (panel == null) return; // The launcher handed this start to SetupActivity.
        startGuest(false);
        link.start();
        sound = new AudioLink();
        sound.start();
    }

    private void startGuest(boolean recover) {
        final int generation = ++startGeneration;
        final android.content.Context app = getApplicationContext();
        new Thread(() -> {
            boolean first = Setup.firstBoot(app);
            Kernel.State state = Kernel.boot(app, recover);
            runOnUiThread(() -> {
                if (generation != startGeneration) return;
                recovering = false;
                homeReady.start();
                if (state == Kernel.State.FAILED)
                    panel.setStatus(getString(R.string.status_failed), getString(R.string.status_failed_detail));
                else if (first)
                    panel.setStatus(getString(R.string.status_first_boot), getString(R.string.status_first_boot_detail));
                if (Gpu.isK60Ultra()) watchGpu(generation);
            });
        }, "boot").start();
    }

    @SuppressWarnings("deprecation")
    private void watchGpu(int generation) {
        if (gpuFaultObserver != null) gpuFaultObserver.stopWatching();
        gpuFaultObserver = new android.os.FileObserver(getFilesDir().getPath(), android.os.FileObserver.CLOSE_WRITE) {
            @Override public void onEvent(int event, String name) {
                if (Gpu.DEVICE_LOST_FILE.equals(name)) runOnUiThread(() -> showGpuLoss(generation));
            }
        };
        gpuFaultObserver.startWatching();
        showGpuLoss(generation);  // loss while stopped, or before registration
    }

    private void showGpuLoss(int generation) {
        if (generation != startGeneration || isFinishing() || isDestroyed() || recovering || faultDismissed
                || gpuFaultDialog != null || !new java.io.File(getFilesDir(), Gpu.DEVICE_LOST_FILE).isFile()) return;
        gpuFaultDialog = new android.app.AlertDialog.Builder(this)
                .setTitle(R.string.gpu_lost_title).setMessage(R.string.gpu_lost_message)
                .setPositiveButton(R.string.gpu_restart, (dialog, which) -> {
                    recovering = true;
                    panel.onReady(false);
                    startGuest(true);
                })
                .setNegativeButton(android.R.string.cancel, (dialog, which) -> faultDismissed = true)
                .create();
        gpuFaultDialog.setOnDismissListener(dialog -> gpuFaultDialog = null);
        gpuFaultDialog.show();
    }

    @Override
    protected void onStop() {
        ++startGeneration;
        if (gpuFaultObserver != null) gpuFaultObserver.stopWatching();
        gpuFaultObserver = null;
        if (gpuFaultDialog != null) gpuFaultDialog.dismiss();
        gpuFaultDialog = null;
        recovering = faultDismissed = false;
        if (sound != null) {
            sound.stop();
            sound = null;
            link.stop();
            homeReady.stop();
            link = new PanelLink(panel);
            panel.setLink(link);
        }
        super.onStop();
    }
}
