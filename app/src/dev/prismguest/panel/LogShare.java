// SPDX-License-Identifier: GPL-3.0-or-later

package dev.prismguest.panel;

import android.app.Activity;
import android.content.ClipData;
import android.content.Context;
import android.content.Intent;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.RandomAccessFile;
import java.text.SimpleDateFormat;
import java.util.Arrays;
import java.util.Date;
import java.util.Locale;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

/**
 * The logs, for a problem's report: one ZIP archive, shared with what the user picks (the
 * settings' "share the logs", SettingsActivity), through LogProvider. In it: this device and
 * app (SettingsActivity.device), what files/ holds, ikernel's log and those of the GPU's host
 * and the firmware's preparation, the debugging files beside them, this app's logcat and iOS's
 * crash reports. A log is its last LOG_TAIL bytes: ikernel's grows for as long as iOS runs.
 */
final class LogShare {
    private static final long LOG_TAIL = 16L << 20, LOGCAT_TAIL = 4L << 20, CRASH_TAIL = 1L << 20;
    private static final int CRASH_REPORTS = 30;
    private static final String[] LOGS = {"ikernel.log", "gpu-host.log", "gpu-probe.log", "gpu-host-lost.log", "gpu-raster.log", "gpu-display.log", "fwprep.log", "fwprep-job.log"};
    private static final String[] SETTINGS = {"ikernel.args", "ikernel.run", "gpu-host.args"};
    private static final String[] CRASH_DIRS = {
        "root/private/var/mobile/Library/Logs/CrashReporter", "root/private/var/root/Library/Logs/CrashReporter",
    };

    private LogShare() {}

    /** Writes the archive (on a thread of the caller's: it reads megabytes) and returns it. */
    static File collect(Context c) throws IOException {
        File dir = LogProvider.dir(c);
        if (!dir.isDirectory() && !dir.mkdirs()) throw new IOException("no " + dir);
        File[] old = dir.listFiles();
        if (old != null) for (File f : old) f.delete();  // an archive is shared once

        String stamp = new SimpleDateFormat("yyyyMMdd-HHmmss", Locale.ROOT).format(new Date());
        File zip = new File(dir, "prismguest-logs-" + stamp + ".zip");
        File home = Kernel.home(c);
        try (ZipOutputStream out = new ZipOutputStream(new FileOutputStream(zip))) {
            text(out, "device.txt", "Collected " + new Date() + "\n\n" + SettingsActivity.device(c) + "\n" + listing(home));
            text(out, "desktop-processes.txt", desktopProcesses());
            if (Gpu.isK60Ultra()) {
                text(out, "display-timing.txt", displayTiming(c));
                File status = new File(c.getCacheDir(), "poster-status.txt");
                Process p = null;
                try {
                    p = new ProcessBuilder(new File(c.getApplicationInfo().nativeLibraryDir, "libfwprep.so").getPath(),
                            "poster-status", new File(home, "root").getPath())
                            .redirectErrorStream(true).redirectOutput(status).start();
                    if (p.waitFor(5, java.util.concurrent.TimeUnit.SECONDS))
                        tail(out, "poster-status.txt", status, 65536);
                } catch (IOException e) {
                    android.util.Log.w("PrismGuest", "Could not read wallpaper status", e);
                } catch (InterruptedException e) {
                    Thread.currentThread().interrupt();
                } finally {
                    if (p != null && p.isAlive()) p.destroyForcibly();
                    status.delete();
                }
            }
            for (String name : LOGS) tail(out, name, new File(home, name), LOG_TAIL);
            for (String name : SETTINGS) tail(out, name, new File(home, name), LOG_TAIL);
            logcat(out);
            for (String d : CRASH_DIRS) crashReports(out, new File(home, d));
        }
        return zip;
    }

    /** The share sheet, for an archive collect made. */
    static void share(Activity a, File zip) {
        android.net.Uri uri = LogProvider.uri(zip);
        Intent send = new Intent(Intent.ACTION_SEND)
                .setType("application/zip")
                .putExtra(Intent.EXTRA_STREAM, uri)
                .putExtra(Intent.EXTRA_SUBJECT, zip.getName())
                .addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        send.setClipData(ClipData.newRawUri(zip.getName(), uri));  // the grant reaches the chooser's pick
        Intent chooser = Intent.createChooser(send, a.getString(R.string.settings_logs));
        // Not to iOS: InstallActivity takes ZIP files too.
        chooser.putExtra(Intent.EXTRA_EXCLUDE_COMPONENTS,
                new android.content.ComponentName[] {new android.content.ComponentName(a, InstallActivity.class)});
        a.startActivity(chooser);
    }

    /** What files/ holds, one level down: which debugging files are there, how big things are. */
    private static String listing(File home) {
        StringBuilder s = new StringBuilder("files/:\n");
        File[] files = home.listFiles();
        if (files == null) return s.append("  (cannot list)\n").toString();
        Arrays.sort(files);
        for (File f : files)
            s.append("  ").append(f.getName()).append(f.isDirectory() ? "/" : "  " + f.length() + " bytes").append('\n');
        s.append("\nGuest wallpaper resources\n");
        for (String path : new String[] {
                "System/Library/ExtensionKit/Extensions/MercuryPosterExtension.appex/Info.plist",
                "Applications/GradientPoster.app/Info.plist", "Applications/WeatherPosterApp.app/Info.plist",
                "private/var/mobile/Library/PosterBoard",
                "private/var/mobile/Library/SpringBoard/HomeBackground.cpbitmap",
                "private/var/mobile/Library/SpringBoard/LockBackground.cpbitmap"}) {
            File f = new File(new File(home, "root"), path);
            String[] entries = f.isDirectory() ? f.list() : null;
            s.append("  ").append(path).append("  ");
            if (entries != null) s.append(entries.length).append(" entries");
            else if (f.isFile()) s.append(f.length()).append(" bytes");
            else s.append("absent or unreadable");
            s.append('\n');
        }
        return s.toString();
    }

    private static String displayTiming(Context c) {
        android.view.Display d = c.getSystemService(android.hardware.display.DisplayManager.class)
                .getDisplay(android.view.Display.DEFAULT_DISPLAY);
        StringBuilder s = new StringBuilder();
        if (d != null) s.append("Android active mode ").append(d.getMode()).append(" app refresh ")
                .append(d.getRefreshRate()).append(" Hz at collection\n");
        try (java.io.BufferedReader r = new java.io.BufferedReader(new java.io.FileReader(
                new File(Kernel.home(c), "gpu-host.log")))) {
            String line;
            for (int i = 0; i < 4096 && (line = r.readLine()) != null; i++) {
                if (line.contains("GPU direct AHardwareBuffer panel")
                        || line.contains("direct AHardwareBuffer initialization failed")
                        || line.contains("native panel: first completed Vulkan draw")
                        || line.contains("GPU color check") || line.contains("panel color check")
                        || line.contains("separated graphics and compute Vulkan command buffers")
                        || line.contains("display: recovered event") || line.contains("display: GPU fence sample")
                        || line.contains("panel draw extent"))
                    s.append(line).append('\n');
            }
        } catch (IOException ignored) {}
        if (!DisplayLink.LOADED) return s.append("Hardware buffer display unavailable\n").toString();
        s.append(DisplayLink.presentationState()).append('\n');
        long[] a = DisplayLink.latchHistory();
        s.append("GPU layer target ").append(a[1]).append(" Hz; visible distinct latch timestamps ")
                .append(a[0]).append("\nSurfaceFlinger latch intervals (ms, recent visible layer):");
        for (int i = 3; i < a.length; ++i)
            s.append(String.format(Locale.ROOT, " %.2f", (a[i] - a[i-1]) / 1e6));
        if (a.length > 3) s.append(String.format(Locale.ROOT, "\nWindow %.2f fps over %.2f s",
                (a.length - 3) * 1e9 / (a[a.length-1] - a[2]), (a[a.length-1] - a[2]) / 1e9));
        if (a.length > 2) s.append(String.format(Locale.ROOT, "\nAge of latest latch %.1f ms",
                (System.nanoTime() - a[a.length-1]) / 1e6));
        return s.append('\n').toString();
    }

    // Capture live guest waits before logcat and file collection. Read only this app's
    // processes with desktop-related names, without signalling or stopping any thread.
    private static String desktopProcesses() {
        StringBuilder out = new StringBuilder();
        String[] pids = new File("/proc").list();
        if (pids == null) return "Process list unavailable\n";
        for (String pid : pids) {
            if (!pid.matches("[0-9]+")) continue;
            File proc = new File("/proc", pid);
            try {
                if (android.system.Os.stat(proc.getPath()).st_uid != android.os.Process.myUid()) continue;
            } catch (android.system.ErrnoException e) { continue; }
            String name = procLine(new File(proc, "comm"));
            if (!(name.equals("gpu-host") || name.equals("libgpuhost.so") || name.equals("Preferences") || name.equals("SpringBoard") || name.equals("backboardd") || name.equals("PosterBoard")
                    || name.startsWith("WidgetRenderer") || name.equals("runningboardd")
                    || name.equals("dasd") || name.equals("duetexpertd") || name.equals("coreduetd")
                    || name.equals("contextstored") || name.startsWith("UserEventAgent") || name.contains("Poster")
                    || name.equals("lsd") || name.equals("chronod") || name.contains("Widget"))) continue;
            out.append(pid).append(' ').append(name).append('\n');
            File task = new File(proc, "task");
            String[] tids = task.list();
            if (tids == null) continue;
            for (String tid : tids) {
                File thread = new File(task, tid);
                String stat = procLine(new File(thread, "stat"));
                int end = stat.lastIndexOf(')');
                if (end < 0 || end + 2 >= stat.length()) continue;
                out.append("  ").append(tid).append(' ').append(procLine(new File(thread, "comm")))
                   .append(" state=").append(stat.charAt(end + 2)).append(" wait=")
                   .append(procLine(new File(thread, "wchan"))).append('\n');
            }
        }
        return out.length() == 0 ? "No visible desktop processes at collection time\n" : out.toString();
    }

    private static String procLine(File file) {
        try (java.io.BufferedReader r = new java.io.BufferedReader(new java.io.FileReader(file))) {
            String line = r.readLine();
            return line == null ? "" : line;
        } catch (IOException | SecurityException e) { return ""; }
    }

    private static void text(ZipOutputStream out, String name, String text) throws IOException {
        out.putNextEntry(new ZipEntry(name));
        out.write(text.getBytes("UTF-8"));
        out.closeEntry();
    }

    /** A file's last bytes, with a line that says what was left out. */
    private static void tail(ZipOutputStream out, String name, File f, long max) throws IOException {
        if (!f.isFile()) return;
        try (RandomAccessFile r = new RandomAccessFile(f, "r")) {
            long len = r.length(), from = Math.max(0, len - max);
            out.putNextEntry(new ZipEntry(name));
            if (from > 0) out.write(("[the first " + from + " of " + len + " bytes are left out]\n").getBytes("UTF-8"));
            r.seek(from);
            if (from > 0) while (r.getFilePointer() < len && r.read() != '\n') { }  // from a line's start
            byte[] buf = new byte[64 << 10];
            for (int n; (n = r.read(buf)) > 0; ) out.write(buf, 0, n);
            out.closeEntry();
        } catch (IOException e) {
            out.closeEntry();  // (one unreadable file does not spoil the rest)
        }
    }

    /** This app's own log lines (an app reads no one else's), the last LOGCAT_TAIL bytes of them. */
    private static void logcat(ZipOutputStream out) throws IOException {
        Process p;
        try {
            p = new ProcessBuilder("logcat", "-d", "-v", "threadtime").redirectErrorStream(true).start();
        } catch (IOException e) {
            text(out, "logcat.txt", "logcat did not start: " + e + "\n");
            return;
        }
        // Read it all, keeping the end: a ring of LOGCAT_TAIL bytes.
        byte[] ring = new byte[(int) LOGCAT_TAIL];
        long total = 0;
        try (InputStream in = p.getInputStream()) {
            byte[] buf = new byte[64 << 10];
            for (int n; (n = in.read(buf)) > 0; total += n)
                for (int i = 0; i < n; ) {
                    int at = (int) ((total + i) % ring.length), k = Math.min(n - i, ring.length - at);
                    System.arraycopy(buf, i, ring, at, k);
                    i += k;
                }
        } finally {
            p.destroy();
        }
        out.putNextEntry(new ZipEntry("logcat.txt"));
        if (total <= ring.length) out.write(ring, 0, (int) total);
        else {
            int at = (int) (total % ring.length);
            out.write(ring, at, ring.length - at);
            out.write(ring, 0, at);
        }
        out.closeEntry();
    }

    /** The newest of iOS's crash reports in a directory. */
    private static void crashReports(ZipOutputStream out, File dir) throws IOException {
        File[] files = dir.listFiles(File::isFile);
        if (files == null || files.length == 0) return;
        Arrays.sort(files, (x, y) -> Long.compare(y.lastModified(), x.lastModified()));
        String prefix = "crash/" + dir.getParentFile().getParentFile().getParentFile().getName() + "/";  // mobile/, root/
        for (int i = 0; i < Math.min(files.length, CRASH_REPORTS); i++)
            tail(out, prefix + files[i].getName(), files[i], CRASH_TAIL);
    }
}
