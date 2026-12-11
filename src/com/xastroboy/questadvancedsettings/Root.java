package com.xastroboy.questadvancedsettings;

import android.os.Handler;
import android.os.Looper;

import java.io.BufferedReader;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * Root shell for the System pages. Each command runs through `su` on a background thread and
 * the output comes back on the main thread. Magisk decides whether this app gets root; the
 * first use shows its grant prompt unless the app was already allowed.
 */
final class Root {
    interface Out { void got(String output, boolean ok); }

    private static final ExecutorService POOL = Executors.newSingleThreadExecutor();
    private static final Handler MAIN = new Handler(Looper.getMainLooper());

    private Root() {}

    static void run(String cmd, Out out) {
        POOL.execute(() -> {
            String res; boolean ok;
            try {
                Process p = Runtime.getRuntime().exec("su");
                try (OutputStream o = p.getOutputStream()) {
                    o.write((cmd + "\nexit\n").getBytes(StandardCharsets.UTF_8));
                }
                StringBuilder sb = new StringBuilder();
                try (BufferedReader r = new BufferedReader(new InputStreamReader(p.getInputStream(), StandardCharsets.UTF_8))) {
                    String line; while ((line = r.readLine()) != null) sb.append(line).append('\n');
                }
                StringBuilder err = new StringBuilder();
                try (BufferedReader r = new BufferedReader(new InputStreamReader(p.getErrorStream(), StandardCharsets.UTF_8))) {
                    String line; while ((line = r.readLine()) != null) err.append(line).append('\n');
                }
                ok = p.waitFor() == 0;
                res = sb.length() > 0 || ok ? sb.toString() : err.toString();
            } catch (Exception e) {
                res = "root not available: " + e.getMessage(); ok = false;
            }
            final String r = res; final boolean k = ok;
            if (out != null) MAIN.post(() -> out.got(r, k));
        });
    }
}
