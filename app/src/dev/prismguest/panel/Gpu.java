// SPDX-License-Identifier: GPL-3.0-or-later

package dev.prismguest.panel;

import android.content.Context;
import android.hardware.display.DisplayManager;
import android.os.Build;
import android.util.Log;
import android.view.Display;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.io.RandomAccessFile;
import java.util.ArrayList;
import java.util.Collections;
import java.util.Enumeration;
import java.util.List;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;

/**
 * Hardware rendering (gpu/README.md): the GPU's host, a process of this app beside iOS's.
 * The package carries it as three native libraries, the one place an app may execute a
 * file from: libgpuhost.so (gpu-host), libreims_vgpu.so (the library it holds the device
 * of) and libreims_vgpu_compile.so (the library's shader compile helper). iOS's side, the
 * Metal bundle, is among the package's assets and goes into the root at every boot, so
 * the two ends are always of one build.
 */
final class Gpu {
    private static final String TAG = "PrismGuest";
    private static final boolean XIAOMI_O1 = Build.VERSION.SDK_INT >= 31
            && "dijun".equals(Build.DEVICE) && "O1".equals(Build.SOC_MODEL);
    /** The host's socket, in the abstract namespace: this app's processes alone may connect. */
    private static final String SOCKET = "@dev.prismguest.panel.gpu";
    private static final String BUNDLE = "assets/gpu/reims-graphics.bundle/";
    static final String[] PROGRAMS = {"libgpuhost.so", "libreims_vgpu_compile.so", "libidroidrelay.so"};

    static final String DEVICE_LOST_FILE = "gpu-device-lost";

    static boolean isK60Ultra() {
        return "corot".equalsIgnoreCase(Build.DEVICE) &&
                ("23078RKD5C".equalsIgnoreCase(Build.MODEL) || Build.MODEL.toUpperCase(java.util.Locale.ROOT).contains("K60"));
    }

    private Gpu() { }

    /**
     * Starts the host and returns ikernel's options for a boot that draws with it; none
     * where there is no host to start (a package built without it, a file `no-gpu` beside
     * the root, a GPU the library does not take): iOS then draws on the CPU.
     */
    static List<String> start(Context c, File home) {
        String libs = c.getApplicationInfo().nativeLibraryDir;
        File host = new File(libs, "libgpuhost.so");
        if (!host.exists() || new File(home, "no-gpu").exists()) return Collections.emptyList();
        File dir = new File(home, "gpu"), log = new File(home, "gpu-host.log");
        new File(dir, "tmp").mkdirs();
        try {
            File loss = new File(home, DEVICE_LOST_FILE);
            if (loss.isFile()) {
                if (log.exists() && !log.renameTo(new File(home, "gpu-host-lost.log")))
                    Log.w(TAG, "Could not preserve the previous GPU log");
                if (!loss.delete()) throw new IOException("Cannot clear previous GPU fault");
            }
            log.delete();
            if (isK60Ultra()) {
                try {
                    rasterCheck(c, dir, new File(home, "gpu-raster.log"));
                } catch (IOException e) {
                    Log.w(TAG, "Cannot run the independent raster check", e);
                }
                try {
                    configureFramebuffer(c, home);
                } catch (IOException e) {
                    Log.w(TAG, "Cannot set the guest framebuffer format", e);
                }
            }
            installBundle(c, new File(home, "root/System/Library/Extensions/reims-graphics.bundle"));
            // The GPU draws into the image reader. Android receives the hardware buffer and its fence.
            // For debugging, a file gpu-host.args beside the root, one argument a line: the
            // host's options in place of -v (--trace: a line for each command buffer).
            List<String> cmd = new ArrayList<>();
            cmd.add(host.getPath());
            List<String> flags = Kernel.lines(new File(home, "gpu-host.args"));
            if (flags.isEmpty()) cmd.add("-v"); else cmd.addAll(flags);
            Collections.addAll(cmd, "--display", libs + "/libidroidrelay.so");
            cmd.add(SOCKET);
            ProcessBuilder b = new ProcessBuilder(cmd)
                    .directory(dir)
                    .redirectErrorStream(true)
                    .redirectOutput(log);
            configureHost(b, dir, c);
            if (isK60Ultra()) {
                b.environment().put("PRISMGUEST_RETAIN_GPU_FRAME", "1");
                b.environment().put("PRISMGUEST_NATIVE_PANEL", "1");
                b.environment().put("REIMS_VGPU_WINDOW_REFRESH_RATE", String.valueOf(targetRefresh(c)));
                b.environment().put("PRISMGUEST_DEVICE_LOST_FILE", new File(home, DEVICE_LOST_FILE).getPath());
                b.environment().put("PRISMGUEST_SPLIT_MIXED_ENCODERS", "1");
                // Route Mesa's CSF fault report to this boot's GPU log (redirected stderr).
                b.environment().put("MESA_LOG", "file");
                b.environment().put("MESA_LOG_LEVEL", "info");
            }
            Process p = b.start();
            // It listens once it has its device: a moment where there is one.
            for (int i = 0; i < (isK60Ultra() ? 450 : 150) && p.isAlive(); i++) {
                if (says(log, "listening on")) {
                    Log.i(TAG, "the GPU's host is up");
                    return options(c, isK60Ultra() && says(log, "RenderBox framebuffer feedback=true"));
                }
                Thread.sleep(100);
            }
            p.destroyForcibly();
            Log.w(TAG, "the GPU's host did not start (files/gpu-host.log): drawing on the CPU");
        } catch (IOException | InterruptedException e) {
            Log.w(TAG, "no GPU's host: drawing on the CPU", e);
        }
        return Collections.emptyList();
    }

    enum Probe { YES, NO_HOST, REFUSED }

    /**
     * Can this device's GPU draw for iOS? The host is started as a boot starts it (without
     * the display, on a socket of its own) and asked nothing: it listens once the library
     * has taken the device. A few seconds; not on the main thread.
     */
    static Probe probe(Context c) {
        File host = new File(c.getApplicationInfo().nativeLibraryDir, "libgpuhost.so");
        if (!host.exists()) return Probe.NO_HOST;
        File dir = new File(Kernel.home(c), "gpu"), log = new File(Kernel.home(c), "gpu-probe.log");
        new File(dir, "tmp").mkdirs();
        log.delete();
        Process p = null;
        try {
            ProcessBuilder b = new ProcessBuilder(host.getPath(), "-v", SOCKET + "-probe")
                    .directory(dir)
                    .redirectErrorStream(true)
                    .redirectOutput(log);
            configureHost(b, dir, c);
            p = b.start();
            for (int i = 0; i < (isK60Ultra() ? 450 : 150) && p.isAlive(); i++) {
                if (says(log, "listening on")) return Probe.YES;
                Thread.sleep(100);
            }
            Log.w(TAG, "the GPU's host did not start (files/gpu-probe.log)");
            return says(log, "listening on") ? Probe.YES : Probe.REFUSED;
        } catch (IOException | InterruptedException e) {
            Log.w(TAG, "the GPU's host did not start", e);
            return Probe.REFUSED;
        } finally {
            if (p != null) p.destroyForcibly();
        }
    }

    private static void configureHost(ProcessBuilder b, File dir, Context c) {
        if (isK60Ultra()) {
            File icd = new File(c.getApplicationInfo().nativeLibraryDir, "libvulkan_panfrost.so");
            // PanVK's v11 same-queue GPU semaphore waits can lose the device on mixed
            // graphics/compute submissions. Wait on the submitter; the GPU still renders.
            b.environment().put("PANVK_KBASE_GPU_SEMAPHORE_WAITS", "0");
            b.environment().put("PRISMGUEST_PANVK_ICD", icd.getAbsolutePath());
        }
        b.environment().put("HOME", dir.getPath());
        b.environment().put("TMPDIR", new File(dir, "tmp").getPath());
        if (XIAOMI_O1) b.environment().put("IDROID_MALI_PARTIAL", "1");
    }

    // A separate process exercises the packaged ICD. Its result diagnoses rasterization
    // independently of Metal device creation and of frames actually presented by the guest.
    private static void rasterCheck(Context c, File dir, File log) throws IOException, InterruptedException {
        String libs = c.getApplicationInfo().nativeLibraryDir;
        ProcessBuilder b = new ProcessBuilder(libs + "/libprismraster.so", libs + "/libvulkan_panfrost.so")
                .directory(dir).redirectErrorStream(true).redirectOutput(log);
        configureHost(b, dir, c);
        Process p = b.start();
        try {
            if (!p.waitFor(12, java.util.concurrent.TimeUnit.SECONDS)) {
                p.destroyForcibly();
                p.waitFor();
                try (FileOutputStream out = new FileOutputStream(log, true)) {
                    out.write("RASTER_TIMEOUT\n".getBytes(java.nio.charset.StandardCharsets.US_ASCII));
                }
            }
        } finally {
            if (p.isAlive()) p.destroyForcibly();
        }
    }

    private static void configureFramebuffer(Context c, File home) throws IOException, InterruptedException {
        File fwprep = new File(c.getApplicationInfo().nativeLibraryDir, "libfwprep.so");
        Process p = new ProcessBuilder(fwprep.getPath(), "gpu-display", new File(home, "root").getPath())
                .redirectErrorStream(true).redirectOutput(new File(home, "gpu-display.log")).start();
        try {
            if (!p.waitFor(15, java.util.concurrent.TimeUnit.SECONDS) || p.exitValue() != 0)
                Log.w(TAG, "Could not finish guest desktop preparation (gpu-display.log)");
        } finally {
            if (p.isAlive()) p.destroyForcibly();
        }
    }

    /** What scripts/boot-gpu.sh gives ikernel, and why, is said there. */
    private static List<String> options(Context c, boolean renderBoxGpu) {
        List<String> o = new ArrayList<>();
        Collections.addAll(o, "--gpu", SOCKET, "--gpu-not", "cameracaptured",
                "--guest-env", "CA_DISABLE_PRECOMPILED_PIPELINES=1",
                "--guest-env", "CA_DISABLE_COMPRESSED_CG_IMAGES=1",
                "--guest-env", "CA_DISABLE_COMPUTE_BLUR=1");
        if (isK60Ultra()) o.add("--panel-copy-gpu-swaps");
        if (!renderBoxGpu) Collections.addAll(o, "--guest-env", "RB_DISABLE_GPU=1");
        if (XIAOMI_O1 || isK60Ultra()) {
            // The display link presents a single-plane BGRA target.
            Collections.addAll(o, "--guest-env", "CA_DISABLE_LUMA_BOOST=1",
                    "--guest-env", "CA_DISABLE_BACKDROP_COMPUTE=1");
            if (XIAOMI_O1 && !isK60Ultra()) return o;
        }
        Collections.addAll(o, "--refresh", String.valueOf(targetRefresh(c)));
        return o;
    }

    static int targetRefresh(Context c) {
        // iOS draws as often as this screen refreshes at its fastest.
        float fastest = 0;
        Display d = c.getSystemService(DisplayManager.class).getDisplay(Display.DEFAULT_DISPLAY);
        if (d == null) return 60;
        Display.Mode current = d.getMode();
        for (Display.Mode m : d.getSupportedModes()) {
            if (isK60Ultra() && (m.getPhysicalWidth() != current.getPhysicalWidth()
                    || m.getPhysicalHeight() != current.getPhysicalHeight())) continue;
            fastest = Math.max(fastest, m.getRefreshRate());
        }
        int hz = Math.round(fastest > 0 ? fastest : current.getRefreshRate());
        return isK60Ultra() ? Math.min(120, hz) : Math.max(60, hz);
    }

    /** The bundle's files out of the package into `to`, where they differ. */
    private static void installBundle(Context c, File to) throws IOException {
        try (ZipFile apk = new ZipFile(c.getApplicationInfo().sourceDir)) {
            for (Enumeration<? extends ZipEntry> all = apk.entries(); all.hasMoreElements(); ) {
                ZipEntry e = all.nextElement();
                if (e.isDirectory() || !e.getName().startsWith(BUNDLE)) continue;
                File f = new File(to, e.getName().substring(BUNDLE.length()));
                if (!f.getCanonicalPath().startsWith(to.getCanonicalPath() + File.separator)) continue;
                f.getParentFile().mkdirs();
                try (InputStream in = apk.getInputStream(e)) {
                    byte[] bytes = readAll(in);
                    if (f.exists() && f.length() == bytes.length && java.util.Arrays.equals(bytes, readAll(f))) continue;
                    // A new file, not the old one written over: a process that has it mapped keeps its own.
                    File fresh = new File(f.getPath() + ".new");
                    try (OutputStream out = new FileOutputStream(fresh)) {
                        out.write(bytes);
                    }
                    if (!fresh.renameTo(f)) throw new IOException("cannot put " + f + " in place");
                }
            }
        }
    }

    private static byte[] readAll(InputStream in) throws IOException {
        java.io.ByteArrayOutputStream all = new java.io.ByteArrayOutputStream();
        byte[] buf = new byte[65536];
        for (int n; (n = in.read(buf)) > 0; ) all.write(buf, 0, n);
        return all.toByteArray();
    }

    private static byte[] readAll(File f) throws IOException {
        try (InputStream in = new java.io.FileInputStream(f)) {
            return readAll(in);
        }
    }

    private static boolean says(File log, String what) {
        try (RandomAccessFile r = new RandomAccessFile(log, "r")) {
            byte[] b = new byte[(int) Math.min(r.length(), 65536)];
            r.readFully(b);
            if (new String(b, java.nio.charset.StandardCharsets.ISO_8859_1).contains(what)) return true;
            if (r.length() <= b.length) return false;
            r.seek(r.length() - b.length);
            r.readFully(b);
            return new String(b, java.nio.charset.StandardCharsets.ISO_8859_1).contains(what);
        } catch (IOException e) {
            return false;
        }
    }
}
