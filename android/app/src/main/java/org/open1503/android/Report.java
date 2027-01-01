package org.open1503.android;

import android.app.ActivityManager;
import android.app.ApplicationExitInfo;
import android.content.ClipData;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.net.Uri;
import android.os.Build;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.Date;

/** The error report: the engine's log as one text file. Nothing is sent unless the player shares it. */
final class Report {
    private static final String NAME = "open1503-report.txt";

    static File file(Context c) { return new File(c.getCacheDir(), NAME); }

    static boolean lastRunFailed(Context c) {
        if (new File(GameActivity.log(c).getPath() + ".failed").exists()) return true;
        ApplicationExitInfo end = lastEnd(c);
        return end != null && Build.VERSION.SDK_INT >= 30 && (end.getReason() == ApplicationExitInfo.REASON_ANR
            || end.getReason() == ApplicationExitInfo.REASON_CRASH_NATIVE || end.getReason() == ApplicationExitInfo.REASON_CRASH);
    }

    /** How Android says the game's process ended last; null before Android 11. */
    private static ApplicationExitInfo lastEnd(Context c) {
        if (Build.VERSION.SDK_INT < 30) return null;
        ActivityManager am = (ActivityManager) c.getSystemService(Context.ACTIVITY_SERVICE);
        for (ApplicationExitInfo i : am.getHistoricalProcessExitReasons(c.getPackageName(), 0, 16)) {
            if (i.getProcessName().endsWith(":game")) return i; // newest first
        }
        return null;
    }

    static Intent share(Context c) throws IOException {
        String version;
        try {
            version = c.getPackageManager().getPackageInfo(c.getPackageName(), 0).versionName;
        } catch (PackageManager.NameNotFoundException e) {
            version = "?";
        }
        StringBuilder head = new StringBuilder("Open1503 ").append(version)
            .append("\nDevice: ").append(Build.MANUFACTURER).append(' ').append(Build.MODEL)
            .append("\nAndroid: ").append(Build.VERSION.RELEASE).append(" (API ").append(Build.VERSION.SDK_INT).append(")\n");
        ApplicationExitInfo end = lastEnd(c);
        if (end != null && Build.VERSION.SDK_INT >= 30) {
            head.append("Last end: reason ").append(end.getReason()).append(", status ").append(end.getStatus())
                .append(", ").append(end.getDescription()).append(", memory ").append(end.getRss() >> 10)
                .append(" MB, ").append(new Date(end.getTimestamp())).append('\n');
        }
        try (OutputStream out = new FileOutputStream(file(c))) {
            out.write(head.toString().getBytes(StandardCharsets.UTF_8));
            String log = GameActivity.log(c).getPath();
            append(out, "Earlier log", new File(log + ".old"));
            append(out, "Log", new File(log));
            if (end != null && Build.VERSION.SDK_INT >= 30 && end.getReason() == ApplicationExitInfo.REASON_ANR) {
                try (InputStream trace = end.getTraceInputStream()) {
                    if (trace != null) copy(out, "Not responding", trace);
                }
            }
        }
        Uri uri = SharedFiles.uri(c, file(c));
        Intent send = new Intent(Intent.ACTION_SEND).setType("text/plain").putExtra(Intent.EXTRA_STREAM, uri)
            .putExtra(Intent.EXTRA_SUBJECT, "Open1503 " + version).addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        send.setClipData(ClipData.newRawUri(null, uri)); // carries the permission through the chooser
        return send;
    }

    private static void append(OutputStream out, String title, File from) throws IOException {
        if (!from.exists()) return;
        try (InputStream in = new FileInputStream(from)) { copy(out, title, in); }
    }
    private static void copy(OutputStream out, String title, InputStream in) throws IOException {
        out.write(("\n----- " + title + " -----\n").getBytes(StandardCharsets.UTF_8));
        byte[] buffer = new byte[16384];
        int left = 1 << 20; // the engine's files stay below this; a system trace may not
        for (int n; left > 0 && (n = in.read(buffer, 0, Math.min(left, buffer.length))) > 0; left -= n) out.write(buffer, 0, n);
    }
}
