package com.tinyhack.ssh.util;

/** Conservative clipboard policy, independent of terminal mode and Android UI. */
public final class PasteSafety {
    private PasteSafety() {}

    public static boolean hasControlCharacters(String text) {
        if (text == null) return false;
        for (int i = 0; i < text.length(); i++) {
            char c = text.charAt(i);
            if ((c < 0x20 && c != '\t') || c == 0x7f || (c >= 0x80 && c <= 0x9f)
                    || c == '\u2028' || c == '\u2029'
                    || (c >= '\u202a' && c <= '\u202e')
                    || (c >= '\u2066' && c <= '\u2069')) {
                return true;
            }
        }
        return false;
    }

    public static boolean requiresConfirmation(String text) {
        if (text == null) return false;
        return text.length() > 128 || hasControlCharacters(text);
    }
}
