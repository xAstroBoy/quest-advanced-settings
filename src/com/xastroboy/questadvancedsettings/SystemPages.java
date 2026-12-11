package com.xastroboy.questadvancedsettings;

import android.app.Activity;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageManager;
import android.os.BatteryManager;
import android.os.Environment;
import android.os.Handler;
import android.os.Looper;
import android.os.StatFs;
import android.os.SystemClock;
import android.text.Editable;
import android.text.InputType;
import android.text.TextWatcher;
import android.widget.Button;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.Switch;
import android.widget.TextView;

import java.util.ArrayList;
import java.util.Collections;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Set;

/**
 * The root-powered half of the panel: Memory (RAM, per-app use, kill), Apps (every installed
 * package including system ones: stop, disable / enable, clear cache, clear data), Device
 * (temperatures, CPU clocks, battery, storage, uptime) and Power (restart Quest Home or the
 * system menu, reboot, recovery, bootloader, power off).
 *
 * Anything that cannot be undone in one tap (clear data, disable a system app, reboot, power
 * off) asks for a second tap on the same button within four seconds.
 */
final class SystemPages {
    private final Activity a;
    private final Ui ui;
    private final Handler main = new Handler(Looper.getMainLooper());
    private boolean live;

    private TextView ramText, rootText, deviceText, lastText;
    private LinearLayout procList, appList;
    private String appFilter = "";
    private boolean showSystem;
    private final Set<String> disabled = new HashSet<>();

    SystemPages(Activity a, Ui ui) { this.a = a; this.ui = ui; }

    void build() {
        memoryPage();
        appsPage();
        devicePage();
        powerPage();
    }

    /** Refresh the live numbers while the panel is in front. */
    void resume() { live = true; main.post(tick); }
    void pause() { live = false; main.removeCallbacks(tick); }

    private final Runnable tick = new Runnable() {
        @Override public void run() {
            if (!live) return;
            refreshRam();
            refreshDevice();
            main.postDelayed(this, 3000);
        }
    };

    // ---- confirm --------------------------------------------------------------------------
    private Button armed; private long armedAt;

    /** True on the second tap of the same button within 4 s. */
    private boolean confirm(Button b, String what) {
        long now = SystemClock.uptimeMillis();
        if (armed == b && now - armedAt < 4000) { armed = null; return true; }
        armed = b; armedAt = now;
        ui.status.setText("Tap again to " + what);
        return false;
    }

    private void sh(String cmd, String done) {
        Root.run(cmd, (out, ok) -> {
            String o = out.trim();
            ui.status.setText(ok ? (done != null ? done : (o.isEmpty() ? "Done" : o)) : ("Failed: " + (o.isEmpty() ? cmd : o)));
        });
    }

    // ---- Memory ---------------------------------------------------------------------------
    private void memoryPage() {
        LinearLayout p = ui.page("Memory");
        rootText = ui.note(p, "Checking root access…");
        ramText = ui.mono(p);
        ui.group(p, "RAM optimizer");
        Button opt = ui.action(p, "Optimize now",
                "stops your auto-stop apps, makes background apps release memory, compacts RAM · never touches the app in front or Quest Home", "Optimize");
        opt.setOnClickListener(v -> {
            ui.status.setText("Optimizing…");
            Optimizer.run(a, (b, af, d) -> {
                String msg = b >= 0 ? String.format(Locale.US, "Freed %d MB (%d → %d MB free) · %s", (af - b) / 1024, b / 1024, af / 1024, d) : d;
                ui.status.setText(msg);
                Optimizer.prefs(a).edit().putString("opt.last", "manual: " + msg).apply();
                lastText.setText("Last run — " + Optimizer.prefs(a).getString("opt.last", ""));
                refreshRam(); refreshProcs();
            });
        });
        ui.also(opt, "Refresh").setOnClickListener(v -> { refreshRam(); refreshProcs(); });
        Switch auto = ui.toggle(p, "Auto-optimize", "runs by itself whenever free RAM drops below the limit, also after a reboot", on -> {
            Optimizer.prefs(a).edit().putBoolean("opt.auto", on).apply();
            OptimizerService.sync(a);
            ui.status.setText(on ? "Auto-optimizer on" : "Auto-optimizer off");
        });
        Ui.setQuiet(auto, Optimizer.prefs(a).getBoolean("opt.auto", false));
        Ui.Num lim = ui.number(p, "Auto-optimize below", "MB of free RAM", 100f, v -> {
            Optimizer.prefs(a).edit().putFloat("opt.threshold", v).apply();
            ui.status.setText("Auto-optimizer acts below " + Ui.fmt(v) + " MB free");
        });
        lim.box.setText(Ui.fmt(Optimizer.prefs(a).getFloat("opt.threshold", 1500f)));
        Switch nobg = ui.toggle(p, "Block background apps",
                "stops apps that run without a window you opened (chat apps idling, etc.) · open apps, the game in front and the Keep list are never touched", on -> {
            Optimizer.prefs(a).edit().putBoolean("opt.nobg", on).apply();
            OptimizerService.sync(a);
            ui.status.setText(on ? "Background apps are blocked" : "Background apps allowed");
        });
        Ui.setQuiet(nobg, Optimizer.prefs(a).getBoolean("opt.nobg", false));
        lastText = ui.note(p, "Last run — " + Optimizer.prefs(a).getString("opt.last", "never"));
        ui.group(p, "Biggest apps in memory · Auto-stop = stop it whenever it is in the background");
        procList = new LinearLayout(a);
        procList.setOrientation(LinearLayout.VERTICAL);
        p.addView(procList);
        Root.run("id -u", (o, ok) -> rootText.setText(ok && o.trim().equals("0")
                ? "Root: granted" : "Root: NOT granted — allow \"Quest Advanced Settings\" in Magisk, then reopen"));
        refreshRam();
        refreshProcs();
    }

    private void refreshRam() {
        Root.run("cat /proc/meminfo", (o, ok) -> {
            long total = kb(o, "MemTotal"), avail = kb(o, "MemAvailable"), swapT = kb(o, "SwapTotal"), swapF = kb(o, "SwapFree");
            if (total <= 0) { ramText.setText(o.trim()); return; }
            long used = total - avail;
            ramText.setText(String.format(Locale.US, "RAM   %s used of %s  (%d%%)\nFree  %s\nSwap  %s used of %s",
                    gb(used), gb(total), used * 100 / total, gb(avail), gb(swapT - swapF), gb(swapT)));
        });
    }

    private static long kb(String meminfo, String key) {
        for (String l : meminfo.split("\n")) if (l.startsWith(key + ":")) {
            try { return Long.parseLong(l.replaceAll("[^0-9]", "")); } catch (NumberFormatException e) { return -1; }
        }
        return -1;
    }

    private static String gb(long kb) { return String.format(Locale.US, "%.2f GB", kb / 1048576.0); }

    private void refreshProcs() {
        // RSS in kB and process name, app processes only (names with a dot), largest first
        Root.run("ps -A -o RSS,NAME | awk 'NR>1 && $2 ~ /\\./ {print $1\" \"$2}' | sort -rn | head -30", (o, ok) -> {
            procList.removeAllViews();
            if (!ok) { ui.note(procList, "Process list needs root"); return; }
            for (String l : o.trim().split("\n")) {
                String[] f = l.trim().split(" ", 2);
                if (f.length < 2) continue;
                long rss; try { rss = Long.parseLong(f[0]); } catch (NumberFormatException e) { continue; }
                final String proc = f[1], pkg = proc.contains(":") ? proc.substring(0, proc.indexOf(':')) : proc;
                Button kill = ui.action(procList, label(pkg), String.format(Locale.US, "%s · %d MB", proc, rss / 1024), "Kill");
                kill.setOnClickListener(v -> {
                    if (isCore(pkg) && !confirm(kill, "end " + pkg + " (part of the system — it restarts by itself)")) return;
                    Root.run("am force-stop " + pkg, (out, k) -> { ui.status.setText(k ? "Ended " + label(pkg) : "Failed: " + out.trim()); refreshRam(); refreshProcs(); });
                });
                if (!isCore(pkg) && !java.util.Arrays.asList(Optimizer.ALWAYS_KEEP).contains(pkg)) {
                    final String key = "opt.stop." + pkg;
                    boolean on = Optimizer.prefs(a).getBoolean(key, false);
                    Button as = ui.also(kill, on ? "Auto-stop: on" : "Auto-stop: off");
                    as.setOnClickListener(v -> {
                        boolean now = !Optimizer.prefs(a).getBoolean(key, false);
                        Optimizer.prefs(a).edit().putBoolean(key, now).apply();
                        as.setText(now ? "Auto-stop: on" : "Auto-stop: off");
                        ui.status.setText(label(pkg) + (now ? " will be stopped whenever it is in the background" : " is left running"));
                    });
                    final String kkey = "opt.keep." + pkg;
                    boolean kept = Optimizer.prefs(a).getBoolean(kkey, false);
                    Button kp = ui.also(kill, kept ? "Keep: on" : "Keep: off");
                    kp.setOnClickListener(v -> {
                        boolean now = !Optimizer.prefs(a).getBoolean(kkey, false);
                        Optimizer.prefs(a).edit().putBoolean(kkey, now).apply();
                        kp.setText(now ? "Keep: on" : "Keep: off");
                        ui.status.setText(label(pkg) + (now ? " may run in the background" : " follows Block background apps"));
                    });
                }
            }
        });
    }

    private static boolean isCore(String pkg) {
        return pkg.startsWith("com.oculus.") || pkg.startsWith("com.meta.") || pkg.startsWith("android") || pkg.startsWith("com.android.")
            || pkg.equals("system_server");
    }

    private String label(String pkg) {
        try {
            PackageManager pm = a.getPackageManager();
            return pm.getApplicationLabel(pm.getApplicationInfo(pkg, 0)).toString();
        } catch (Exception e) {
            return pkg;
        }
    }

    // ---- Apps -----------------------------------------------------------------------------
    private void appsPage() {
        LinearLayout p = ui.page("Apps");
        ui.note(p, "Every installed app. Disable hides an app and stops it from running until it is enabled again.");
        EditText search = new EditText(a);
        search.setHint("Search by name or package");
        search.setSingleLine(true);
        search.setInputType(InputType.TYPE_CLASS_TEXT);
        search.setTextColor(Ui.FG);
        search.setHintTextColor(Ui.DIM);
        p.addView(search);
        Switch sys = ui.toggle(p, "Show system apps", "Meta and Android components", on -> { showSystem = on; refreshApps(); });
        Ui.setQuiet(sys, false);
        appList = new LinearLayout(a);
        appList.setOrientation(LinearLayout.VERTICAL);
        p.addView(appList);
        search.addTextChangedListener(new TextWatcher() {
            @Override public void beforeTextChanged(CharSequence s, int st, int c, int af) { }
            @Override public void onTextChanged(CharSequence s, int st, int b, int c) { }
            @Override public void afterTextChanged(Editable e) {
                appFilter = e.toString().trim().toLowerCase(Locale.US);
                main.removeCallbacks(appRefresh); main.postDelayed(appRefresh, 300);
            }
        });
        Root.run("pm list packages -d", (o, ok) -> {
            disabled.clear();
            for (String l : o.split("\n")) if (l.startsWith("package:")) disabled.add(l.substring(8).trim());
            refreshApps();
        });
    }

    private final Runnable appRefresh = this::refreshApps;

    private void refreshApps() {
        appList.removeAllViews();
        PackageManager pm = a.getPackageManager();
        List<ApplicationInfo> all = pm.getInstalledApplications(PackageManager.MATCH_DISABLED_COMPONENTS | PackageManager.MATCH_UNINSTALLED_PACKAGES);
        List<String[]> rows = new ArrayList<>();
        for (ApplicationInfo ai : all) {
            boolean system = (ai.flags & ApplicationInfo.FLAG_SYSTEM) != 0;
            if (system && !showSystem) continue;
            String name = pm.getApplicationLabel(ai).toString();
            if (!appFilter.isEmpty() && !name.toLowerCase(Locale.US).contains(appFilter) && !ai.packageName.toLowerCase(Locale.US).contains(appFilter)) continue;
            rows.add(new String[] { name, ai.packageName, system ? "1" : "0" });
        }
        Collections.sort(rows, (x, y) -> x[0].compareToIgnoreCase(y[0]));
        int shown = 0;
        for (String[] r : rows) {
            if (shown++ >= 60) { ui.note(appList, (rows.size() - 60) + " more — narrow the search"); break; }
            appRow(r[0], r[1], r[2].equals("1"));
        }
        if (rows.isEmpty()) ui.note(appList, "No app matches");
    }

    private void appRow(String name, String pkg, boolean system) {
        boolean off = disabled.contains(pkg);
        Button stop = ui.action(appList, name + (off ? "  (disabled)" : ""), pkg + (system ? " · system" : ""), "Stop");
        stop.setOnClickListener(v -> sh("am force-stop " + pkg, "Stopped " + name));
        Button dis = ui.also(stop, off ? "Enable" : "Disable");
        dis.setOnClickListener(v -> {
            if (disabled.contains(pkg)) {
                Root.run("pm enable " + pkg, (o, ok) -> { if (ok) disabled.remove(pkg); ui.status.setText(ok ? "Enabled " + name : "Failed: " + o.trim()); refreshApps(); });
            } else {
                if (!confirm(dis, "disable " + name + (system ? " (system app — parts of the Quest may stop working)" : ""))) return;
                Root.run("am force-stop " + pkg + "; pm disable-user --user 0 " + pkg, (o, ok) -> { if (ok) disabled.add(pkg); ui.status.setText(ok ? "Disabled " + name : "Failed: " + o.trim()); refreshApps(); });
            }
        });
        ui.also(stop, "Clear cache").setOnClickListener(v -> sh("rm -rf /data/data/" + pkg + "/cache/* /data/data/" + pkg + "/code_cache/* /sdcard/Android/data/" + pkg + "/cache/*", "Cache cleared for " + name));
        Button data = ui.also(stop, "Clear data");
        data.setOnClickListener(v -> { if (confirm(data, "erase all data of " + name)) sh("pm clear " + pkg, "Data cleared for " + name); });
    }

    // ---- Device ---------------------------------------------------------------------------
    private void devicePage() {
        LinearLayout p = ui.page("Device");
        deviceText = ui.mono(p);
        ui.action(p, "Reload", "updates every 3 seconds while this panel is open", "Refresh").setOnClickListener(v -> refreshDevice());
        refreshDevice();
    }

    private void refreshDevice() {
        if (deviceText == null) return;
        Intent bat = a.registerReceiver(null, new IntentFilter(Intent.ACTION_BATTERY_CHANGED));
        int lvl = bat == null ? -1 : bat.getIntExtra(BatteryManager.EXTRA_LEVEL, -1);
        int temp = bat == null ? 0 : bat.getIntExtra(BatteryManager.EXTRA_TEMPERATURE, 0);
        int plug = bat == null ? 0 : bat.getIntExtra(BatteryManager.EXTRA_PLUGGED, 0);
        StatFs fs = new StatFs(Environment.getDataDirectory().getPath());
        long up = SystemClock.elapsedRealtime() / 1000;
        final String head = String.format(Locale.US,
                "Battery   %d%%  %s  %.1f °C\nStorage   %s free of %s\nUptime    %dh %02dm\n",
                lvl, plug != 0 ? "charging" : "on battery", temp / 10.0,
                gb(fs.getAvailableBytes() / 1024), gb(fs.getTotalBytes() / 1024), up / 3600, (up / 60) % 60);
        // hottest thermal zones and the current CPU clocks, read with root
        Root.run("for z in /sys/class/thermal/thermal_zone*; do t=$(cat $z/temp 2>/dev/null); n=$(cat $z/type 2>/dev/null); [ -n \"$t\" ] && echo \"T $t $n\"; done | grep -vE 'limit|fan|step' | sort -k2 -rn | head -6;"
                + " for c in /sys/devices/system/cpu/cpu[0-9]*; do f=$(cat $c/cpufreq/scaling_cur_freq 2>/dev/null); [ -n \"$f\" ] && echo \"C ${c##*cpu} $f\"; done;"
                + " g=$(cat /sys/class/kgsl/kgsl-3d0/gpuclk 2>/dev/null); [ -n \"$g\" ] && echo \"G $g\";"
                // every battery gauge that knows its design capacity: B name full design cycles health soh volts(uV) current(uA) temp(0.1C)
                + " for d in /sys/class/power_supply/*; do [ -r $d/charge_full_design ] || continue;"
                + " psv(){ v=$(cat $d/$1 2>/dev/null); echo ${v:--}; };"      // not `r`: mksh aliases r to fc
                + " echo \"B $(basename $d) $(psv charge_full) $(psv charge_full_design) $(psv cycle_count) $(psv health) $(psv soh) $(psv voltage_now) $(psv current_now) $(psv temp)\"; done;"
                // charger input
                + " for d in /sys/class/power_supply/usb /sys/class/power_supply/wireless; do v=$(cat $d/voltage_now 2>/dev/null); i=$(cat $d/current_now 2>/dev/null);"
                + " [ -n \"$v\" ] && [ \"$v\" -gt 1000000 ] 2>/dev/null && echo \"P $(basename $d) $v $i\"; done", (o, ok) -> {
            StringBuilder sb = new StringBuilder(head);
            for (String l : o.split("\n")) {
                String[] f = l.trim().split(" ");
                if (f.length < 10 || !f[0].equals("B")) continue;
                try {
                    long full = Long.parseLong(f[2]), design = Long.parseLong(f[3]);
                    String name = f[1].equals("battery") ? "headset" : f[1];
                    sb.append(String.format(Locale.US, "Battery health (%s)  %.0f%%  —  %d of %d mAh\n", name, full * 100.0 / design, full / 1000, design / 1000));
                    sb.append(String.format(Locale.US, "    cycles %s · %s%s · %.2f V · %+d mA · %.1f °C\n", f[4], f[5],
                            f[6].equals("-") ? "" : " · gauge SoH " + f[6] + "%",
                            Long.parseLong(f[7]) / 1e6, Long.parseLong(f[8]) / 1000, Long.parseLong(f[9]) / 10.0));
                } catch (NumberFormatException ignored) { }
            }
            for (String l : o.split("\n")) {
                String[] f = l.trim().split(" ");
                if (f.length < 4 || !f[0].equals("P")) continue;
                try {
                    double v = Long.parseLong(f[2]) / 1e6, i = Long.parseLong(f[3]) / 1e6;
                    sb.append(String.format(Locale.US, "Charger (%s)  %.1f V × %.2f A = %.1f W\n", f[1], v, i, v * i));
                } catch (NumberFormatException ignored) { }
            }
            StringBuilder cpu = new StringBuilder();
            for (String l : o.split("\n")) {
                String[] f = l.trim().split(" ");
                try {
                    if (f[0].equals("T") && f.length >= 3) {
                        double t = Long.parseLong(f[1]); if (t > 1000) t /= 1000.0;
                        sb.append(String.format(Locale.US, "Temp      %5.1f °C  %s\n", t, f[2]));
                    } else if (f[0].equals("C") && f.length >= 3) {
                        cpu.append(String.format(Locale.US, " %d", Long.parseLong(f[2]) / 1000));
                    } else if (f[0].equals("G") && f.length >= 2) {
                        sb.append(String.format(Locale.US, "GPU clock %d MHz\n", Long.parseLong(f[1]) / 1000000));
                    }
                } catch (NumberFormatException ignored) { }
            }
            if (cpu.length() > 0) sb.append("CPU MHz  ").append(cpu).append('\n');
            if (!ok) sb.append("(temperatures and clocks need root)\n");
            deviceText.setText(sb.toString().trim());
        });
    }

    // ---- Power ----------------------------------------------------------------------------
    private void powerPage() {
        LinearLayout p = ui.page("Power");
        ui.group(p, "Restart parts of the system");
        ui.action(p, "Restart Quest Home", "the home environment and the dock come back in a few seconds", "Restart")
                .setOnClickListener(v -> sh("am force-stop com.oculus.vrshell", "Quest Home restarting"));
        ui.action(p, "Restart the system menu", "SystemUX: the universal menu and dock panel", "Restart")
                .setOnClickListener(v -> sh("am force-stop com.oculus.systemux", "System menu restarting"));
        ui.group(p, "Device");
        power(p, "Reboot", "restart the headset", "reboot", "svc power reboot || reboot");
        power(p, "Reboot to recovery", null, "reboot to recovery", "reboot recovery");
        power(p, "Reboot to bootloader", null, "reboot to the bootloader", "reboot bootloader");
        power(p, "Power off", null, "power off", "svc power shutdown || reboot -p");
    }

    private void power(LinearLayout p, String label, String note, String what, String cmd) {
        Button b = ui.action(p, label, note, label.startsWith("Power") ? "Power off" : "Reboot");
        b.setOnClickListener(v -> { if (confirm(b, what)) sh(cmd, null); });
    }
}
