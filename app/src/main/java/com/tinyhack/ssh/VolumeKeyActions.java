package com.tinyhack.ssh;

/** Stored volume-button modes and the labels shown in Settings. */
public final class VolumeKeyActions {
    public static final String DEFAULT = "TERMUX";
    public static final String PREF_KEY = "volume_key_action";
    public static final String[] VALUES = {
            "TERMUX", "SHIFT_PAGE", "PAGE", "CTRL_PAGE", "ARROW", "SYSTEM"
    };
    public static final String[] LABELS = {
            "Termux Compatible", "Shift+Page Up / Shift+Page Down",
            "Page Up / Page Down", "Ctrl+Page Up / Ctrl+Page Down",
            "Up / Down", "System volume"
    };

    private VolumeKeyActions() {}

    public static int indexOf(String value) {
        for (int i = 0; i < VALUES.length; i++) {
            if (VALUES[i].equals(value)) return i;
        }
        return 0;
    }
}
