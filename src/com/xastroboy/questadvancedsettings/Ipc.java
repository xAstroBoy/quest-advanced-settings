package com.xastroboy.questadvancedsettings;

/**
 * Names shared by the two halves of the module: Entry (inside each hooked process) and Panel
 * (the module's own app). Kept apart from Entry because Entry implements Xposed interfaces
 * that only exist in a hooked process.
 */
final class Ipc {
    private Ipc() {}

    static final String MODULE = "com.xastroboy.questadvancedsettings";
    static final String SHELL = "com.oculus.vrshell";
    /** SharedPreferences file the panel writes and hooked processes read via XSharedPreferences. */
    static final String PREFS = "settings";
    /** Panel -> every hooked OpenXR app: one space-tools setting (NAME, VALUE) and/or a STATUS request. */
    static final String ACTION_XR = MODULE + ".XR";
    /** Hooked app -> panel: PKG + REPLY (the hook's status line). */
    static final String ACTION_XR_STATE = MODULE + ".XR_STATE";
    /** Panel -> shell: set (TEXT) or clear (no TEXT) the runtime property NAME. Extra: ID. */
    static final String ACTION_SYS = MODULE + ".SYS";
    /** Shell -> panel: ID + REPLY. */
    static final String ACTION_SYS_REPLY = MODULE + ".SYS_REPLY";
    /** Hooked game -> shell: mute (STATUS true) or un-mute the microphone, for push-to-talk. */
    static final String ACTION_MIC = MODULE + ".MIC";
    static final String EXTRA_NAME = "name";
    static final String EXTRA_VALUE = "value";
    static final String EXTRA_TEXT = "text";
    static final String EXTRA_STATUS = "status";
    /** Request: boolean true. Reply: float[2] {head above the real floor, vertical offset applied}. */
    static final String EXTRA_LIVE = "live";
    static final String EXTRA_PKG = "pkg";
    static final String EXTRA_ID = "id";
    static final String EXTRA_REPLY = "reply";
}
