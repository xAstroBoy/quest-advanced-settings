package com.xastroboy.questadvancedsettings;

import android.app.Application;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;

import java.util.Map;

import de.robv.android.xposed.IXposedHookLoadPackage;
import de.robv.android.xposed.IXposedHookZygoteInit;
import de.robv.android.xposed.XSharedPreferences;
import de.robv.android.xposed.XposedBridge;
import de.robv.android.xposed.callbacks.XC_LoadPackage.LoadPackageParam;

/**
 * Vector / LSPosed entry of Quest Advanced Settings. Runs inside every scoped process.
 *
 * In any OpenXR app, and in the home shell, it loads libquest_as.so and turns on the space
 * tools (height / offset / rotation / drag / turn / snap turn / fling / gravity / floor fix).
 * They arm when the process loads its OpenXR loader; a process that never does is left alone.
 *
 *   - settings: the panel's saved "xr.*" values, read through XSharedPreferences at start;
 *   - live changes: a broadcast (Ipc.ACTION_XR, not addressed to a package, so every running
 *     game hears it); a status request is answered to the panel with this package's state.
 *
 * In the shell's main process it additionally sets the debug.oculus.* runtime properties for
 * the panel's Video page — the shell may set them, an ordinary app may not — and re-applies
 * the saved ones on every shell start, since they do not survive a reboot.
 */
public final class Entry implements IXposedHookZygoteInit, IXposedHookLoadPackage {
    private static final String TAG = "QuestAS: ";
    private static final String LIB = "quest_as";

    private static String modulePath;
    private static boolean loaded;

    private static native void nativeXrEnable();
    private static native boolean nativeXrSet(String name, float value);
    private static native String nativeXrStatus();
    private static native String nativeSysProp(String name, String valueOrNull);
    private static native int nativeXrPoll();
    private static native float[] nativeXrLive();

    @Override
    public void initZygote(StartupParam startupParam) {
        modulePath = startupParam.modulePath;
    }

    @Override
    public void handleLoadPackage(LoadPackageParam lpparam) {
        String pkg = lpparam.packageName;
        if (Ipc.MODULE.equals(pkg)) return;
        boolean shell = Ipc.SHELL.equals(pkg);
        if (shell && !Ipc.SHELL.equals(lpparam.processName)) return;      // the shell's helper processes
        synchronized (Entry.class) {
            if (loaded) return;
            loaded = true;
        }
        try {
            load();
            nativeXrEnable();
            applySaved(shell);
            new Handler(Looper.getMainLooper()).post(new Wiring(pkg, shell));
        } catch (Throwable t) {
            XposedBridge.log(TAG + "could not start in " + pkg + ": " + t);
        }
    }

    private static void applySaved(boolean shell) {
        try {
            XSharedPreferences prefs = new XSharedPreferences(Ipc.MODULE, Ipc.PREFS);
            prefs.reload();
            Map<String, ?> all = prefs.getAll();
            // The shell places its menus and windows in its own play space, so a fixed height or
            // offset there would leave them displaced from the person. Off in the shell unless
            // the panel's "also in the home environment" switch (xr.shell_static) is on.
            // In the shell the play space is never moved: its menu pointer does not follow the
            // transformed poses, so panels would be drawn in one place and clickable in another.
            if (shell) nativeXrSet("noxf", 1f);
            if (all == null) return;
            for (Map.Entry<String, ?> e : all.entrySet()) {
                String k = e.getKey();
                Object v = e.getValue();
                if (k.equals("xr.shell_static") || k.equals("xr.noxf") || k.equals("xr.statics")) continue;
                if (k.startsWith("xr.") && v instanceof Number) nativeXrSet(k.substring(3), ((Number) v).floatValue());
                else if (shell && k.startsWith("sys.") && v instanceof String) nativeSysProp(k.substring(4), (String) v);
            }
        } catch (Throwable t) {
            XposedBridge.log(TAG + "saved settings not readable: " + t);
        }
    }

    /** Waits for the Application object (it does not exist yet at handleLoadPackage time). */
    private static final class Wiring implements Runnable {
        private final Handler h = new Handler(Looper.getMainLooper());
        private final String pkg;
        private final boolean shell;
        private int tries;

        Wiring(String pkg, boolean shell) { this.pkg = pkg; this.shell = shell; }

        @Override
        public void run() {
            try {
                Application app = (Application) Class.forName("android.app.ActivityThread").getMethod("currentApplication").invoke(null);
                if (app != null) {
                    register(app, new BroadcastReceiver() {
                        @Override
                        public void onReceive(Context c, Intent in) {
                            String name = in.getStringExtra(Ipc.EXTRA_NAME);
                            if ("shell_static".equals(name) || "statics".equals(name)) { /* per-process, fixed */ }
                            else if ("noxf".equals(name) || "keepquads".equals(name)) { if (shell) nativeXrSet(name, in.getFloatExtra(Ipc.EXTRA_VALUE, 1f)); }
                            else if (name != null) nativeXrSet(name, in.getFloatExtra(Ipc.EXTRA_VALUE, 0f));
                            if (in.getBooleanExtra(Ipc.EXTRA_LIVE, false)) {       // the panel's live height readout
                                float[] live = nativeXrLive();                    // null unless this app is drawing frames
                                if (live != null) c.sendBroadcast(new Intent(Ipc.ACTION_XR_STATE).setPackage(Ipc.MODULE)
                                        .putExtra(Ipc.EXTRA_PKG, pkg).putExtra(Ipc.EXTRA_LIVE, live));
                            }
                            if (in.getBooleanExtra(Ipc.EXTRA_STATUS, false)) {
                                String st = nativeXrStatus();
                                c.sendBroadcast(new Intent(Ipc.ACTION_XR_STATE).setPackage(Ipc.MODULE)
                                        .putExtra(Ipc.EXTRA_PKG, pkg).putExtra(Ipc.EXTRA_REPLY, st));
                                XposedBridge.log(TAG + pkg + ": " + st);            // also in the framework log
                            }
                        }
                    }, Ipc.ACTION_XR);
                    if (shell) register(app, new BroadcastReceiver() {
                        @Override
                        public void onReceive(Context c, Intent in) {
                            String name = in.getStringExtra(Ipc.EXTRA_NAME);
                            if (name == null) return;
                            String reply;
                            try {
                                reply = nativeSysProp(name, in.getStringExtra(Ipc.EXTRA_TEXT));
                            } catch (Throwable t) {
                                reply = "ERR " + t;
                            }
                            c.sendBroadcast(new Intent(Ipc.ACTION_SYS_REPLY).setPackage(Ipc.MODULE)
                                    .putExtra(Ipc.EXTRA_ID, in.getIntExtra(Ipc.EXTRA_ID, 0)).putExtra(Ipc.EXTRA_REPLY, reply));
                        }
                    }, Ipc.ACTION_SYS);
                    if (shell) register(app, new BroadcastReceiver() {
                        @Override
                        public void onReceive(Context c, Intent in) { setMicMute(c, in.getBooleanExtra(Ipc.EXTRA_STATUS, false), pkg); }
                    }, Ipc.ACTION_MIC);
                    h.post(new Poller(app, shell, pkg));
                    return;
                }
            } catch (Throwable t) {
                XposedBridge.log(TAG + "wiring in " + pkg + ": " + t);
            }
            if (++tries < 240) h.postDelayed(this, 500);
        }
    }

    private static void setMicMute(Context c, boolean mute, String pkg) {
        try {
            ((android.media.AudioManager) c.getSystemService(Context.AUDIO_SERVICE)).setMicrophoneMute(mute);
        } catch (Throwable t) {
            XposedBridge.log(TAG + "push-to-talk: microphone not switchable from " + pkg + ": " + t);
        }
    }

    /**
     * PUSH-TO-TALK and CHAPERONE PROXIMITY WARNING. The native side works out the state every
     * frame (nativeXrPoll: bit 0 push-to-talk bound, bit 1 held, bit 2 head inside the warning
     * distance); this acts on it 20 times a second.
     *   - push-to-talk: the microphone is muted unless the button is held. A game is not
     *     necessarily allowed to switch the microphone, so it asks the module's half inside the
     *     home shell (Ipc.ACTION_MIC); the shell does it directly. Unbinding un-mutes.
     *   - proximity: a short tone, repeated while the head stays inside the distance.
     */
    private static final class Poller implements Runnable {
        private final Handler h = new Handler(Looper.getMainLooper());
        private final Context ctx;
        private final boolean shell;
        private final String pkg;
        private int lastMute = -1;                 // -1 = push-to-talk not in control
        private long lastTone;
        private android.media.ToneGenerator tone;

        Poller(Context ctx, boolean shell, String pkg) { this.ctx = ctx; this.shell = shell; this.pkg = pkg; }

        @Override
        public void run() {
            try {
                int bits = nativeXrPoll();
                int want = (bits & 1) == 0 ? -1 : (bits & 2) != 0 ? 0 : 1;
                if (want != lastMute) {
                    boolean mute = want == 1;       // leaving push-to-talk (want == -1) un-mutes
                    if (shell) setMicMute(ctx, mute, pkg);
                    else ctx.sendBroadcast(new Intent(Ipc.ACTION_MIC).setPackage(Ipc.SHELL).putExtra(Ipc.EXTRA_STATUS, mute));
                    lastMute = want;
                }
                if ((bits & 4) != 0) {
                    long now = android.os.SystemClock.uptimeMillis();
                    if (now - lastTone > 700) {
                        lastTone = now;
                        if (tone == null) tone = new android.media.ToneGenerator(android.media.AudioManager.STREAM_MUSIC, 80);
                        tone.startTone(android.media.ToneGenerator.TONE_PROP_BEEP2, 200);
                    }
                }
            } catch (Throwable t) {
                XposedBridge.log(TAG + "poller in " + pkg + ": " + t);
                return;                              // stop polling rather than repeat the failure
            }
            h.postDelayed(this, 50);
        }
    }

    private static void register(Context ctx, BroadcastReceiver r, String action) {
        IntentFilter f = new IntentFilter(action);
        if (Build.VERSION.SDK_INT >= 33) ctx.registerReceiver(r, f, Context.RECEIVER_EXPORTED);
        else ctx.registerReceiver(r, f);
    }

    /**
     * The module class loader normally has this apk's lib dir on its native search path. If a
     * framework build does not set that path, fall back to the linker's "apk!/entry" form,
     * which needs the .so stored uncompressed and page-aligned (build.sh does both).
     */
    private static void load() {
        try {
            System.loadLibrary(LIB);
        } catch (UnsatisfiedLinkError first) {
            if (modulePath == null) throw first;
            System.load(modulePath + "!/lib/arm64-v8a/lib" + LIB + ".so");
        }
    }
}
