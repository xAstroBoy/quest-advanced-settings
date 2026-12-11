package com.xastroboy.questadvancedsettings;

import android.app.Activity;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.SharedPreferences;
import android.media.AudioManager;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.widget.LinearLayout;
import android.widget.Switch;
import android.widget.TextView;

import java.util.HashMap;
import java.util.Map;
import java.util.TreeMap;

/**
 * Quest Advanced Settings — the in-headset panel.
 *
 * Space settings do not go through any one process: every hooked game (and the home shell)
 * listens for Ipc.ACTION_XR itself and reads the saved "xr.*" values when it starts. So the
 * saved value is the state, and the controls are filled from the preferences.
 *
 * Video settings are debug.oculus.* runtime properties. This app may not set them; the module's
 * half inside the home shell may, so they are sent there (Ipc.ACTION_SYS) and saved as
 * "sys.<property>" to be re-applied after a reboot.
 */
public final class Panel extends Activity {
    private static final String[] BIND_LABELS = {
        "Not bound",
        "Left trigger", "Left grip", "Left X", "Left Y", "Left stick click",
        "Right trigger", "Right grip", "Right A", "Right B", "Right stick click",
    };
    private static final int[] BIND_CODES = { 0, 11, 12, 13, 14, 15, 21, 22, 23, 24, 25 };   // hand*10 + input

    private interface Reply { void got(String line); }

    private final Handler main = new Handler(Looper.getMainLooper());
    private final HashMap<Integer, Reply> pending = new HashMap<>();
    private int nextId;
    private final TreeMap<String, String> apps = new TreeMap<>();
    private Ui ui;
    private SystemPages sys;
    private TextView appList;

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        ui = new Ui(this, "Advanced Settings");

        LinearLayout off = ui.page("Height & offset");
        xrToggle(off, "Enabled", "master switch for everything on the space pages", "enabled", true);
        ui.note(off, "Applies in games. The home environment is left alone so Quest menus stay clickable.");
        ui.group(off, "Height");
        liveRows(off);
        heightOffset = xrNumber(off, "Height offset", "metres · + raises you, − lowers you · or type any value", "height", 0f, 0.1f);
        ui.action(off, "Fix floor", "rest a controller on the floor, then press", "Fix").setOnClickListener(v -> {
            xrSend("floorfix", 1f);
            main.postDelayed(this::reload, 600);
        });
        xrBinding(off, "Height toggle button", "sit / stand", "htoggle");
        xrNumber(off, "Height toggle offset", "metres · applied while toggled on", "htoggle_offset", -0.5f, 0.1f);
        ui.group(off, "Play space");
        xrNumber(off, "Offset X", "metres · sideways", "offx", 0f, 0.1f);
        xrNumber(off, "Offset Z", "metres · forward / back", "offz", 0f, 0.1f);
        xrNumber(off, "Rotation", "degrees", "yaw", 0f, 5f);

        LinearLayout drag = ui.page("Drag & turn");
        ui.group(drag, "Space drag");
        xrBinding(drag, "Drag button", null, "drag_a");
        xrBinding(drag, "Drag button 2", null, "drag_b");
        xrNumber(drag, "Drag scale", "1 = the world follows your hand exactly", "drag_scale", 1f);
        ui.group(drag, "Space turn");
        xrBinding(drag, "Turn button", null, "turn_a");
        xrBinding(drag, "Turn button 2", null, "turn_b");
        ui.group(drag, "Snap turn");
        xrBinding(drag, "Snap left button", null, "snap_left");
        xrBinding(drag, "Snap right button", null, "snap_right");
        xrNumber(drag, "Snap angle", "degrees", "snap_angle", 45f);
        resetRow(drag);

        LinearLayout fling = ui.page("Fling & gravity");
        xrToggle(fling, "Fling", "keep your momentum when a drag is released", "fling", false);
        xrNumber(fling, "Fling strength", "multiplier on the release speed", "fling_strength", 1f);
        xrNumber(fling, "Friction", "0 = momentum never decays", "friction", 0f);
        xrToggle(fling, "Gravity", "fall back to your floor height", "gravity", false);
        xrNumber(fling, "Gravity strength", "m/s²", "gravity_strength", 9.8f);
        resetRow(fling);

        LinearLayout video = ui.page("Video");
        ui.note(video, "Applies to every app, usually from its next launch. Default hands the value back to the system.");
        ui.group(video, "Colour — live, in every running app");
        xrNumber(video, "Brightness", "1 = normal · 0.5 = half as bright", "brightness", 1f);
        xrNumber(video, "Red gain", "1 = normal", "color_r", 1f);
        xrNumber(video, "Green gain", "1 = normal", "color_g", 1f);
        xrNumber(video, "Blue gain", "1 = normal", "color_b", 1f);
        ui.group(video, "Resolution");
        sysNumber(video, "Render width per eye", "pixels · set width and height together", "debug.oculus.textureWidth");
        sysNumber(video, "Render height per eye", "pixels", "debug.oculus.textureHeight");
        ui.group(video, "Display");
        sysNumber(video, "Refresh rate", "Hz · 72 / 80 / 90 / 120", "debug.oculus.refreshRate");
        sysNumber(video, "Swap interval", "1 = every refresh, 2 = half rate", "debug.oculus.swapInterval");
        sysNumber(video, "Brightness scale", null, "debug.oculus.brightnessScale");
        ui.group(video, "Performance");
        sysNumber(video, "Foveation level", "0 = off … 4 = highest", "debug.oculus.foveation.level");
        sysNumber(video, "Dynamic foveation", "0 = fixed, 1 = dynamic", "debug.oculus.foveation.dynamic");
        sysNumber(video, "CPU level", "0 … 5", "debug.oculus.cpuLevel");
        sysNumber(video, "GPU level", "0 … 5", "debug.oculus.gpuLevel");

        LinearLayout au = ui.page("Audio");
        audio(au);
        xrBinding(au, "Push-to-talk button", "while bound, the microphone is live only when this is held", "ptt");

        LinearLayout ch = ui.page("Chaperone");
        xrNumber(ch, "Proximity warning distance", "metres from the boundary edge · beeps while closer · 0 = off", "bound_warn", 0f);
        sysNumber(ch, "Boundary paused", "1 = boundary off, 0 = on", "debug.oculus.guardian_pause");

        sys = new SystemPages(this, ui);
        sys.build();

        LinearLayout prof = ui.page("Profiles");
        ui.note(prof, "A profile is a copy of every setting on the space pages (offsets, bindings, fling, gravity).");
        for (int i = 1; i <= 5; i++) profileRow(prof, i);

        LinearLayout st = ui.page("Statistics");
        ui.note(st, "Running apps the tools are loaded in, with how far you moved and turned in each. Open a game, come back and press Refresh.");
        appList = ui.mono(st);
        android.widget.Button refresh = ui.action(st, "Reload", null, "Refresh");
        refresh.setOnClickListener(v -> reload());
        ui.also(refresh, "Reset statistics").setOnClickListener(v -> { xrSend("statreset", 1f); main.postDelayed(this::reload, 300); });

        scripted(getIntent());
    }

    /** `am start … --ei profile_save N` / `--ei profile_load N`: the profile buttons, for scripted checks. */
    private void scripted(Intent in) {
        if (in == null) return;
        int page = in.getIntExtra("page", -1);           // --ei page N: open that sidebar page
        in.removeExtra("page");
        if (page >= 0) ui.show(page);
        int s = in.getIntExtra("profile_save", 0), l = in.getIntExtra("profile_load", 0);
        in.removeExtra("profile_save");                   // loading re-creates the activity with this same intent
        in.removeExtra("profile_load");
        String name = in.getStringExtra("xr_name");       // --es xr_name height --ef xr_value 0.25: as typing it and pressing Set
        in.removeExtra("xr_name");
        if (name != null) xrSet(name, in.getFloatExtra("xr_value", 0f));
        if (s > 0) saveProfile(s);
        if (l > 0) loadProfile(l);
    }

    @Override
    protected void onNewIntent(Intent in) {
        super.onNewIntent(in);
        scripted(in);
    }

    @Override
    protected void onResume() {
        super.onResume();
        IntentFilter xf = new IntentFilter(Ipc.ACTION_XR_STATE), sf = new IntentFilter(Ipc.ACTION_SYS_REPLY);
        if (Build.VERSION.SDK_INT >= 33) {
            registerReceiver(xrReplies, xf, Context.RECEIVER_EXPORTED);
            registerReceiver(sysReplies, sf, Context.RECEIVER_EXPORTED);
        } else {
            registerReceiver(xrReplies, xf);
            registerReceiver(sysReplies, sf);
        }
        reload();
        main.post(livePoll);
        if (sys != null) sys.resume();
    }

    @Override
    protected void onPause() {
        main.removeCallbacks(livePoll);
        if (sys != null) sys.pause();
        unregisterReceiver(xrReplies);
        unregisterReceiver(sysReplies);
        pending.clear();
        super.onPause();
    }

    // ---- space tools ----------------------------------------------------------------------

    private void xrSend(String name, float v) {
        sendBroadcast(new Intent(Ipc.ACTION_XR).putExtra(Ipc.EXTRA_NAME, name).putExtra(Ipc.EXTRA_VALUE, v));
    }

    private void xrSet(String name, float v) {
        prefs().edit().putFloat("xr." + name, v).apply();
        xrSend(name, v);
    }

    private void xrToggle(LinearLayout page, String label, String note, String name, boolean dflt) {
        Switch s = ui.toggle(page, label, note, on -> xrSet(name, on ? 1f : 0f));
        Ui.setQuiet(s, prefs().getFloat("xr." + name, dflt ? 1f : 0f) != 0f);
    }

    private void xrNumber(LinearLayout page, String label, String note, String name, float dflt) { xrNumber(page, label, note, name, dflt, 0f); }

    /** step > 0 adds − / + buttons that move the value by one step and apply it immediately. */
    private Ui.Num xrNumber(LinearLayout page, String label, String note, String name, float dflt, float step) {
        Ui.Num n = ui.number(page, label, note, step, v -> { xrSet(name, v); ui.status.setText(label + " = " + Ui.fmt(v)); });
        n.box.setText(Ui.fmt(prefs().getFloat("xr." + name, dflt)));
        return n;
    }

    // ---- live height ------------------------------------------------------------------------
    // Whichever hooked app is drawing frames (the home shell while this panel is open) reports
    // the head's height above the real floor a few times a second. "Height in game" is that plus
    // the saved height offset; typing a height there sets the offset that produces it.
    private float realHead = Float.NaN;
    private TextView liveReal;
    private Ui.Num gameHeight, heightOffset;
    private final Runnable livePoll = new Runnable() {
        @Override
        public void run() {
            sendBroadcast(new Intent(Ipc.ACTION_XR).putExtra(Ipc.EXTRA_LIVE, true));
            main.postDelayed(this, 400);
        }
    };

    private void liveRows(LinearLayout page) {
        liveReal = ui.value(page, "Your real height", "head above the floor, measured live");
        gameHeight = ui.number(page, "Height in game", "metres · type the height you want to be, or step it with − / +", 0.1f, v -> {
            if (Float.isNaN(realHead)) { ui.status.setText("No live height yet — is the headset on?"); return; }
            float off = Math.round((v - realHead) * 100f) / 100f;
            xrSet("height", off);
            heightOffset.box.setText(Ui.fmt(off));
            ui.status.setText("Height offset = " + Ui.fmt(off));
        });
    }

    private void onLive(float[] live) {
        if (live.length < 2 || liveReal == null) return;
        realHead = live[0];
        liveReal.setText(String.format(java.util.Locale.US, "%.2f m", realHead));
        if (!gameHeight.box.hasFocus())
            gameHeight.box.setText(String.format(java.util.Locale.US, "%.2f", realHead + prefs().getFloat("xr.height", 0f)));
    }

    /** Which controller input triggers an action. */
    private void xrBinding(LinearLayout page, String label, String note, String name) {
        int saved = Math.round(prefs().getFloat("xr." + name, 0f)), sel = 0;
        for (int i = 0; i < BIND_CODES.length; i++) if (BIND_CODES[i] == saved) sel = i;
        ui.choice(page, label, note, BIND_LABELS, sel, pos -> xrSet(name, BIND_CODES[pos]));
    }

    private void resetRow(LinearLayout page) {
        ui.action(page, "Reset position", "undo everything drag, turn and fling have moved", "Reset")
                .setOnClickListener(v -> { xrSend("reset", 1f); ui.status.setText("Position reset"); });
    }

    // ---- profiles ---------------------------------------------------------------------------
    // Slot n holds a copy of every "xr.*" value under "p<n>.xr.*". Hooked processes only read
    // keys that start with "xr.", so a stored profile changes nothing until it is loaded.

    private void profileRow(LinearLayout page, int slot) {
        android.widget.Button load = ui.action(page, "Profile " + slot, null, "Load");
        load.setOnClickListener(v -> loadProfile(slot));
        ui.also(load, "Save").setOnClickListener(v -> saveProfile(slot));
    }

    private void loadProfile(int slot) {
        final String pre = "p" + slot + ".";
        SharedPreferences.Editor e = prefs().edit();
        int n = 0;
        for (Map.Entry<String, ?> en : prefs().getAll().entrySet()) {
            if (!en.getKey().startsWith(pre + "xr.") || !(en.getValue() instanceof Float)) continue;
            String name = en.getKey().substring(pre.length() + 3);
            float val = (Float) en.getValue();
            e.putFloat("xr." + name, val);
            xrSend(name, val);
            n++;
        }
        if (n == 0) { ui.status.setText("Profile " + slot + " is empty"); return; }
        e.apply();
        recreate();                                       // refill every control from the loaded values
    }

    private void saveProfile(int slot) {
        final String pre = "p" + slot + ".";
        SharedPreferences.Editor e = prefs().edit();
        for (String k : prefs().getAll().keySet()) if (k.startsWith(pre)) e.remove(k);
        int n = 0;
        for (Map.Entry<String, ?> en : prefs().getAll().entrySet()) {
            if (en.getKey().startsWith("xr.") && en.getValue() instanceof Float) { e.putFloat(pre + en.getKey(), (Float) en.getValue()); n++; }
        }
        e.apply();
        ui.status.setText("Profile " + slot + " saved (" + n + " settings)");
    }

    // ---- video (runtime properties, set by the module's half inside the shell) -------------

    private void sysNumber(LinearLayout page, String label, String note, String prop) {
        final Ui.Num[] ref = new Ui.Num[1];
        Ui.Num n = ui.number(page, label, note, v -> {
            String val = v == Math.rint(v) ? String.valueOf((long) v) : Float.toString(v);
            sys(prop, val, line -> {
                if (line == null || !line.startsWith("OK")) { ui.status.setText(line == null ? "Home shell not reachable" : line); return; }
                prefs().edit().putString("sys." + prop, val).apply();
                ui.status.setText(label + " = " + val);
            });
        });
        ref[0] = n;
        n.box.setHint("default");
        String saved = prefs().getString("sys." + prop, null);
        if (saved != null) n.box.setText(saved);
        ui.extra(n, "Default").setOnClickListener(v -> sys(prop, null, line -> {
            if (line == null || !line.startsWith("OK")) { ui.status.setText(line == null ? "Home shell not reachable" : line); return; }
            prefs().edit().remove("sys." + prop).apply();
            ref[0].box.setText("");
            ui.status.setText(label + ": system default");
        }));
    }

    private void sys(String prop, String valueOrNull, Reply cb) {
        final int id = ++nextId;
        pending.put(id, cb);
        main.postDelayed(() -> {
            Reply r = pending.remove(id);
            if (r != null && !isDestroyed()) r.got(null);
        }, 2500);
        Intent in = new Intent(Ipc.ACTION_SYS).setPackage(Ipc.SHELL).putExtra(Ipc.EXTRA_NAME, prop).putExtra(Ipc.EXTRA_ID, id);
        if (valueOrNull != null) in.putExtra(Ipc.EXTRA_TEXT, valueOrNull);
        sendBroadcast(in);
    }

    private final BroadcastReceiver sysReplies = new BroadcastReceiver() {
        @Override
        public void onReceive(Context c, Intent in) {
            Reply r = pending.remove(in.getIntExtra(Ipc.EXTRA_ID, -1));
            if (r != null) r.got(in.getStringExtra(Ipc.EXTRA_REPLY));
        }
    };

    // ---- audio ----------------------------------------------------------------------------

    private void audio(LinearLayout page) {
        final AudioManager am = (AudioManager) getSystemService(Context.AUDIO_SERVICE);
        final int max = am.getStreamMaxVolume(AudioManager.STREAM_MUSIC);
        final Ui.Num[] ref = new Ui.Num[1];
        ref[0] = ui.number(page, "Headset volume", "0 … " + max, v -> {
            try {
                am.setStreamVolume(AudioManager.STREAM_MUSIC, Math.max(0, Math.min(max, Math.round(v))), 0);
                ref[0].box.setText(String.valueOf(am.getStreamVolume(AudioManager.STREAM_MUSIC)));
            } catch (SecurityException e) {
                ui.status.setText("Volume: " + e.getMessage());
            }
        });
        ref[0].box.setText(String.valueOf(am.getStreamVolume(AudioManager.STREAM_MUSIC)));
        Switch mic = ui.toggle(page, "Microphone muted", null, on -> {
            try {
                am.setMicrophoneMute(on);
            } catch (SecurityException e) {
                ui.status.setText("Microphone: " + e.getMessage());
            }
        });
        Ui.setQuiet(mic, am.isMicrophoneMute());
    }

    // ---- apps -----------------------------------------------------------------------------

    /** Each hooked app answers a status request with its package and the hook's state. */
    private final BroadcastReceiver xrReplies = new BroadcastReceiver() {
        @Override
        public void onReceive(Context c, Intent in) {
            float[] live = in.getFloatArrayExtra(Ipc.EXTRA_LIVE);
            if (live != null) { onLive(live); return; }
            String pkg = in.getStringExtra(Ipc.EXTRA_PKG), st = in.getStringExtra(Ipc.EXTRA_REPLY);
            if (pkg == null || st == null) return;
            apps.put(pkg, st);
            StringBuilder sb = new StringBuilder();
            int active = 0;
            for (Map.Entry<String, String> e : apps.entrySet()) {
                boolean on = e.getValue().contains("session=1");
                if (on) active++;
                if (sb.length() > 0) sb.append("\n\n");
                sb.append(on ? "✓ " : "· ").append(e.getKey()).append('\n').append(e.getValue());
            }
            appList.setText(sb.toString());
            ui.status.setText("Active in " + active + " running app" + (active == 1 ? "" : "s"));
        }
    };

    private void reload() {
        apps.clear();
        appList.setText("—");
        ui.status.setText("No hooked app is running");
        sendBroadcast(new Intent(Ipc.ACTION_XR).putExtra(Ipc.EXTRA_STATUS, true));
    }

    /**
     * MODE_WORLD_READABLE tells the framework to keep the file where hooked processes can read
     * it (XSharedPreferences). If the module is not active that mode is refused, and a private
     * file is used so the panel still opens.
     */
    @SuppressWarnings("deprecation")
    private SharedPreferences prefs() {
        try {
            return getSharedPreferences(Ipc.PREFS, Context.MODE_WORLD_READABLE);
        } catch (SecurityException notActive) {
            return getSharedPreferences(Ipc.PREFS, Context.MODE_PRIVATE);
        }
    }
}
