package com.tinyhack.ssh.view;

import android.content.Context;
import android.content.SharedPreferences;

import org.json.JSONArray;
import org.json.JSONObject;

import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;

/** Ordered, editable key sets shared by the settings screen and keyboard bar. */
public final class ShortcutSets {
    public static final String[] BUILTINS = {"MOD", "SYM", "FN", "NAV", "VIM", "EMACS", "TMUX", "OSC133"};
    private static final String PREF = "shortcut_sets_v2";
    private static final String OLD_PREF = "shortcut_sets_v1";
    private static final String COMPACT_PREF = "compact_keys_v1";
    public static final String DEFAULT_COMPACT = "ESC ENTER SPACE KEYBOARD ↑ ↓ ← →";

    public static final class Set {
        public final String name;
        public final String keys;
        public Set(String name, String keys) {
            this.name = name;
            this.keys = keys;
        }
    }

    private ShortcutSets() {}

    public static String defaultKeys(String name) {
        switch (name) {
            case "MOD": return "ESC TAB CTRL ALT INS DEL CTRL-C CTRL-D CTRL-\\ CTRL-Z";
            case "SYM": return "- _ / ' \" ; \\ | ~ ( ) * > < #";
            case "FN": return "F1 F2 F3 F4 F5 F6 F7 F8 F9 F10 F11 F12";
            case "NAV": return "SHIFT CTRL ALT ↑ ↓ ← → PGUP PGDN HOME END";
            case "VIM": return "ESC : / $ ^ % :q :w :wq :q!";
            case "EMACS": return "CTRL ALT C-x C-g Alt-X C-c C-u";
            case "TMUX": return "CTRL-B INDEX ↑ ↓ ← → NEXTWIN PREVWIN TREE DETACH";
            case "OSC133": return "PREV_PROMPT NEXT_PROMPT COPY_OUTPUT";
            default: return "";
        }
    }

    public static List<Set> defaults() {
        List<Set> sets = new ArrayList<>();
        for (String name : BUILTINS) sets.add(new Set(name, defaultKeys(name)));
        return sets;
    }

    public static String loadCompact(Context context) {
        return context.getSharedPreferences("tinyhack_ssh_prefs", Context.MODE_PRIVATE)
                .getString(COMPACT_PREF, DEFAULT_COMPACT);
    }

    public static void saveCompact(Context context, String keys) {
        context.getSharedPreferences("tinyhack_ssh_prefs", Context.MODE_PRIVATE)
                .edit().putString(COMPACT_PREF, keys).apply();
    }

    public static List<String> keys(String value) {
        if (value == null || value.trim().isEmpty()) return new ArrayList<>();
        return new ArrayList<>(Arrays.asList(value.trim().split("\\s+")));
    }

    public static List<Set> load(Context context) {
        SharedPreferences prefs = context.getSharedPreferences("tinyhack_ssh_prefs", Context.MODE_PRIVATE);
        String saved = prefs.getString(PREF, null);
        boolean migrate = saved == null;
        if (migrate) saved = prefs.getString(OLD_PREF, null);
        if (saved != null) {
            try {
                JSONArray arr = new JSONArray(saved);
                List<Set> sets = new ArrayList<>();
                for (int i = 0; i < arr.length(); i++) {
                    JSONObject obj = arr.getJSONObject(i);
                    String name = obj.optString("name", "").trim();
                    String keys = obj.optString("keys", "").trim();
                    if (!name.isEmpty()) {
                        if (migrate && keys.isEmpty()) keys = defaultKeys(name);
                        sets.add(new Set(name, keys));
                    }
                }
                if (migrate) save(context, sets);
                return sets;
            } catch (Exception ignored) { /* malformed preference: restore defaults */ }
        }
        return defaults();
    }

    public static void save(Context context, List<Set> sets) {
        JSONArray arr = new JSONArray();
        try {
            for (Set set : sets) {
                JSONObject obj = new JSONObject();
                obj.put("name", set.name);
                obj.put("keys", set.keys);
                arr.put(obj);
            }
        } catch (Exception e) { throw new IllegalStateException(e); }
        context.getSharedPreferences("tinyhack_ssh_prefs", Context.MODE_PRIVATE)
                .edit().putString(PREF, arr.toString()).apply();
    }
}
