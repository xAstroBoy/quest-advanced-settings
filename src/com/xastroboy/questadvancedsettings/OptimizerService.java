package com.xastroboy.questadvancedsettings;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.ServiceInfo;
import android.os.Build;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;

import java.io.BufferedReader;
import java.io.FileReader;
import java.util.Locale;

/**
 * The auto-optimizer: checks free RAM every 10 seconds and runs the optimizer when it drops
 * below the threshold (at most once a minute). Started from the panel when switched on, and at
 * boot by BootReceiver. Stops itself when switched off.
 */
public final class OptimizerService extends Service {
    private static final String CHANNEL = "ram";
    private final Handler h = new Handler(Looper.getMainLooper());
    private long lastRun;
    private boolean busy, blocking;

    static void sync(Context ctx) {
        SharedPreferences p = Optimizer.prefs(ctx);
        Intent i = new Intent(ctx, OptimizerService.class);
        if (p.getBoolean("opt.auto", false) || p.getBoolean("opt.nobg", false)) {
            if (Build.VERSION.SDK_INT >= 26) ctx.startForegroundService(i); else ctx.startService(i);
        } else {
            ctx.stopService(i);
        }
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        NotificationManager nm = getSystemService(NotificationManager.class);
        if (Build.VERSION.SDK_INT >= 26 && nm.getNotificationChannel(CHANNEL) == null)
            nm.createNotificationChannel(new NotificationChannel(CHANNEL, "RAM optimizer", NotificationManager.IMPORTANCE_MIN));
        Notification n = (Build.VERSION.SDK_INT >= 26 ? new Notification.Builder(this, CHANNEL) : new Notification.Builder(this))
                .setSmallIcon(android.R.drawable.ic_menu_manage)
                .setContentTitle("RAM optimizer on")
                .setContentText("Frees memory and keeps background apps from running")
                .setOngoing(true).build();
        if (Build.VERSION.SDK_INT >= 34) startForeground(1, n, ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE);
        else startForeground(1, n);
        h.removeCallbacks(check);
        h.post(check);
        return START_STICKY;
    }

    private final Runnable check = new Runnable() {
        @Override public void run() {
            SharedPreferences p = Optimizer.prefs(OptimizerService.this);
            boolean auto = p.getBoolean("opt.auto", false), nobg = p.getBoolean("opt.nobg", false);
            if (!auto && !nobg) { stopSelf(); return; }
            if (nobg && !blocking) {
                blocking = true;
                Root.run(Optimizer.blockScript(p), (out, ok) -> {
                    blocking = false;
                    String b = out.trim();
                    if (ok && !b.isEmpty()) p.edit().putString("opt.last", "background blocker: " + b.replace('\n', ',')).apply();
                });
            }
            if (!auto) { h.postDelayed(this, 10000); return; }
            long freeMb = memAvailableKb() / 1024, limit = (long) p.getFloat("opt.threshold", 1500f);
            long now = android.os.SystemClock.elapsedRealtime();
            if (!busy && freeMb >= 0 && freeMb < limit && now - lastRun > 60000) {
                busy = true; lastRun = now;
                Optimizer.run(OptimizerService.this, (b, a, d) -> {
                    busy = false;
                    p.edit().putString("opt.last", String.format(Locale.US, "auto: %d → %d MB free · %s", b / 1024, a / 1024, d)).apply();
                });
            }
            h.postDelayed(this, 10000);
        }
    };

    static long memAvailableKb() {
        try (BufferedReader r = new BufferedReader(new FileReader("/proc/meminfo"))) {
            String l;
            while ((l = r.readLine()) != null) if (l.startsWith("MemAvailable:")) return Long.parseLong(l.replaceAll("[^0-9]", ""));
        } catch (Exception ignored) { }
        return -1;
    }

    @Override public void onDestroy() { h.removeCallbacks(check); super.onDestroy(); }
    @Override public IBinder onBind(Intent i) { return null; }
}
