package com.xastroboy.questadvancedsettings;

import android.content.Context;
import android.content.SharedPreferences;

import java.util.Locale;
import java.util.Map;

/**
 * RAM optimizer. One root script that:
 *   1. finds the app in front (never touched), Quest Home and the system menu (never touched);
 *   2. force-stops every app on the auto-stop list that is running but not in front;
 *   3. asks every other running third-party app that is not in front to release what it can
 *      (onTrimMemory COMPLETE — the app keeps running, it just drops its caches);
 *   4. ends the processes Android already considers disposable (am kill-all) and compacts memory;
 * and reports free RAM before and after.
 *
 * Settings (module preferences): opt.auto (1/0), opt.threshold (MB of free RAM below which
 * the auto-optimizer acts), opt.stop.<package> (1 = auto-stop this app in the background).
 */
final class Optimizer {
    static final String PREFS = Ipc.PREFS;

    interface Done { void got(long beforeKb, long afterKb, String detail); }

    private Optimizer() {}

    static String script(SharedPreferences prefs) {
        StringBuilder stop = new StringBuilder();
        for (Map.Entry<String, ?> e : prefs.getAll().entrySet()) {
            if (e.getKey().startsWith("opt.stop.") && Boolean.TRUE.equals(e.getValue()))
                stop.append(' ').append(e.getKey().substring(9));
        }
        return "mem(){ awk '/MemAvailable/{print $2}' /proc/meminfo; };"
             + " B=$(mem);"
             + " TOP=$(dumpsys activity activities 2>/dev/null | grep -m1 topResumedActivity | sed -E 's#.* ([a-zA-Z0-9_.]+)/.*#\\1#');"
             + " KEEP=\" $TOP com.oculus.vrshell com.oculus.systemux " + Ipc.MODULE + " \";"
             + " S=0; for p in" + (stop.length() == 0 ? " ''" : stop.toString()) + "; do"
             + "   [ -z \"$p\" ] && continue; case \"$KEEP\" in *\" $p \"*) continue;; esac;"
             + "   pidof $p >/dev/null 2>&1 && { am force-stop $p; S=$((S+1)); echo \"stopped $p\"; }; done;"
             + " T=0; for p in $(pm list packages -3 | sed 's/package://'); do"
             + "   case \"$KEEP\" in *\" $p \"*) continue;; esac;"
             + "   pidof $p >/dev/null 2>&1 && { am send-trim-memory $p COMPLETE >/dev/null 2>&1; T=$((T+1)); }; done;"
             + " am kill-all >/dev/null 2>&1; echo 1 > /proc/sys/vm/compact_memory 2>/dev/null; sleep 1;"
             + " echo \"RESULT $B $(mem) $S $T\"";
    }

    /** Always allowed in the background, whatever the keep list says. */
    static final String[] ALWAYS_KEEP = { Ipc.MODULE, "com.xastroboy.vrshellaio", "com.lumi.singularity", "com.singularity.magisk", "moe.shizuku.privileged.api" };

    /**
     * BLOCK BACKGROUND APPS: stop every running third-party app that has no window you opened
     * (no activity in any task — e.g. a chat app idling on its background service), unless it
     * is on the keep list (opt.keep.<package>) or in ALWAYS_KEEP. Apps with an open window,
     * whether in front or not, are left alone.
     */
    static String blockScript(SharedPreferences prefs) {
        StringBuilder keep = new StringBuilder(" ");
        for (String k : ALWAYS_KEEP) keep.append(k).append(' ');
        for (Map.Entry<String, ?> e : prefs.getAll().entrySet())
            if (e.getKey().startsWith("opt.keep.") && Boolean.TRUE.equals(e.getValue())) keep.append(e.getKey().substring(9)).append(' ');
        return "WIN=\" $(dumpsys activity activities 2>/dev/null | grep -oE 'packageName=[^ ]+' | cut -d= -f2 | sort -u | tr '\\n' ' ') \";"
             + " KEEP=\"" + keep + "\";"
             + " for p in $(pm list packages -3 | sed 's/package://'); do"
             + "   case \"$KEEP$WIN\" in *\" $p \"*) continue;; esac;"
             + "   pidof $p >/dev/null 2>&1 && { am force-stop $p; echo \"blocked $p\"; }; done; true";
    }

    /** The same settings file the panel writes (the framework relocates the world-readable one). */
    @SuppressWarnings("deprecation")
    static SharedPreferences prefs(Context ctx) {
        try {
            return ctx.getSharedPreferences(PREFS, Context.MODE_WORLD_READABLE);
        } catch (SecurityException notActive) {
            return ctx.getSharedPreferences(PREFS, Context.MODE_PRIVATE);
        }
    }

    static void run(Context ctx, Done done) {
        SharedPreferences prefs = prefs(ctx);
        Root.run(script(prefs), (out, ok) -> {
            long b = -1, a = -1; String detail = out.trim();
            for (String l : out.split("\n")) {
                if (!l.startsWith("RESULT ")) continue;
                String[] f = l.trim().split(" ");
                try {
                    b = Long.parseLong(f[1]); a = Long.parseLong(f[2]);
                    detail = String.format(Locale.US, "%s app(s) stopped, %s asked to release memory", f[3], f[4]);
                } catch (Exception ignored) { }
            }
            if (done != null) done.got(b, a, ok ? detail : "Failed: " + detail);
        });
    }
}
