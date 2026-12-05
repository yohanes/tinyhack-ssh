package com.tinyhack.ssh.ui;

import android.content.res.ColorStateList;
import android.graphics.Color;
import android.os.Bundle;
import android.view.Gravity;
import android.view.View;
import android.widget.Button;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;

import androidx.activity.OnBackPressedCallback;
import androidx.appcompat.app.AlertDialog;
import androidx.appcompat.app.AppCompatActivity;
import androidx.appcompat.widget.Toolbar;
import androidx.cardview.widget.CardView;

import com.google.android.material.chip.Chip;
import com.google.android.material.chip.ChipGroup;
import com.tinyhack.ssh.view.ShortcutSets;

import java.util.ArrayList;
import java.util.Collections;
import java.util.List;

/** Visual editor for the ordered keyboard shortcut sets and their individual keys. */
public class ShortcutSetsActivity extends AppCompatActivity {
    private static final int BG = 0xff181818;
    private static final int CARD = 0xff282828;
    private static final int KEY = 0xff383838;
    private static final int ACCENT = 0xff4d90fe;
    private static final String[] KEY_CHOICES = {
            "ESC", "TAB", "SHIFT", "CTRL", "ALT", "ENTER", "SPACE", "KEYBOARD",
            "↑", "↓", "←", "→", "PGUP", "PGDN", "HOME", "END", "INS", "DEL",
            "CTRL-C", "CTRL-D", "CTRL-Z", "F1", "F2", "F3", "F4",
            "PREV_PROMPT", "NEXT_PROMPT", "COPY_OUTPUT", "Custom text…"
    };

    private List<ShortcutSets.Set> sets;
    private int editingIndex = -2;
    private final List<String> draftKeys = new ArrayList<>();
    private EditText nameInput;
    private ChipGroup preview;
    private LinearLayout keyRows;
    private ScrollView currentScroll;

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        sets = ShortcutSets.load(this);
        getOnBackPressedDispatcher().addCallback(this, new OnBackPressedCallback(true) {
            @Override public void handleOnBackPressed() {
                if (editingIndex != -2) {
                    editingIndex = -2;
                    showList();
                } else {
                    finish();
                }
            }
        });
        showList();
    }

    private int dp(int value) {
        return Math.round(value * getResources().getDisplayMetrics().density);
    }

    private TextView text(String value, int size, int color) {
        TextView view = new TextView(this);
        view.setText(value);
        view.setTextSize(size);
        view.setTextColor(color);
        view.setGravity(Gravity.CENTER_VERTICAL);
        return view;
    }

    private Button action(String label, View.OnClickListener click) {
        Button button = new Button(this);
        button.setText(label);
        button.setAllCaps(false);
        button.setTextColor(Color.WHITE);
        button.setTextSize(13);
        button.setMinWidth(0);
        button.setMinimumWidth(0);
        button.setBackgroundTintList(ColorStateList.valueOf(KEY));
        button.setOnClickListener(click);
        return button;
    }

    private LinearLayout column() {
        LinearLayout layout = new LinearLayout(this);
        layout.setOrientation(LinearLayout.VERTICAL);
        return layout;
    }

    private LinearLayout row() {
        LinearLayout layout = new LinearLayout(this);
        layout.setOrientation(LinearLayout.HORIZONTAL);
        layout.setGravity(Gravity.CENTER_VERTICAL);
        return layout;
    }

    private String displayKey(String value) {
        switch (value) {
            case "KEYBOARD": return "⌨ Keyboard";
            case "PREV_PROMPT": return "Prev Prompt";
            case "NEXT_PROMPT": return "Next Prompt";
            case "COPY_OUTPUT": return "Copy Output";
            default: return value;
        }
    }

    private void showPage(String title, View.OnClickListener back, LinearLayout body) {
        LinearLayout root = column();
        root.setBackgroundColor(BG);
        androidx.core.view.ViewCompat.setOnApplyWindowInsetsListener(root, (view, insets) -> {
            androidx.core.graphics.Insets bars = insets.getInsets(
                    androidx.core.view.WindowInsetsCompat.Type.systemBars());
            view.setPadding(0, bars.top, 0, bars.bottom);
            return insets;
        });
        Toolbar toolbar = new Toolbar(this);
        toolbar.setTitle(title);
        toolbar.setTitleTextColor(Color.WHITE);
        toolbar.setBackgroundColor(0xff202020);
        toolbar.setNavigationIcon(androidx.appcompat.R.drawable.abc_ic_ab_back_material);
        toolbar.setNavigationOnClickListener(back);
        root.addView(toolbar, new LinearLayout.LayoutParams(-1, dp(56)));
        ScrollView scroll = new ScrollView(this);
        currentScroll = scroll;
        scroll.setFillViewport(true);
        scroll.addView(body);
        root.addView(scroll, new LinearLayout.LayoutParams(-1, 0, 1));
        setContentView(root);
        androidx.core.view.ViewCompat.requestApplyInsets(root);
    }

    private CardView card(LinearLayout parent) {
        CardView card = new CardView(this);
        card.setCardBackgroundColor(CARD);
        card.setRadius(dp(12));
        card.setCardElevation(dp(2));
        LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(-1, -2);
        params.setMargins(dp(16), dp(6), dp(16), dp(8));
        parent.addView(card, params);
        return card;
    }

    private Chip chip(String value, boolean removable) {
        Chip chip = new Chip(this);
        chip.setText(displayKey(value));
        chip.setTextColor(Color.WHITE);
        chip.setTextSize(12);
        chip.setChipBackgroundColor(ColorStateList.valueOf(KEY));
        chip.setCheckable(false);
        chip.setCloseIconVisible(removable);
        if (removable) chip.setCloseIconTint(ColorStateList.valueOf(Color.WHITE));
        return chip;
    }

    private void persist() {
        ShortcutSets.save(this, sets);
    }

    private void showList() {
        editingIndex = -2;
        LinearLayout body = column();
        body.setPadding(0, dp(12), 0, dp(24));
        TextView intro = text("Tap Edit to change keys. Use ↑ and ↓ to order sets, including which appears first.", 14, 0xffaaaaaa);
        intro.setPadding(dp(20), 0, dp(20), dp(12));
        body.addView(intro);
        CardView compactCard = card(body);
        LinearLayout compactContent = column();
        compactContent.setPadding(dp(12), dp(8), dp(12), dp(12));
        compactCard.addView(compactContent);
        LinearLayout compactHeading = row();
        TextView compactTitle = text("Fullscreen / keyboard hidden", 17, Color.WHITE);
        compactTitle.setTypeface(null, android.graphics.Typeface.BOLD);
        compactHeading.addView(compactTitle, new LinearLayout.LayoutParams(0, -2, 1));
        compactHeading.addView(action("Edit", v -> showEditor(-3)));
        compactContent.addView(compactHeading);
        ChipGroup compactChips = new ChipGroup(this);
        for (String key : ShortcutSets.keys(ShortcutSets.loadCompact(this))) {
            compactChips.addView(chip(key, false));
        }
        compactContent.addView(compactChips);
        Button addTop = action("+ Add set", v -> showEditor(-1));
        addTop.setBackgroundTintList(ColorStateList.valueOf(ACCENT));
        LinearLayout.LayoutParams addTopParams = new LinearLayout.LayoutParams(-1, dp(48));
        addTopParams.setMargins(dp(16), 0, dp(16), dp(14));
        body.addView(addTop, addTopParams);
        for (int i = 0; i < sets.size(); i++) {
            final int index = i;
            ShortcutSets.Set set = sets.get(i);
            CardView card = card(body);
            LinearLayout content = column();
            content.setPadding(dp(12), dp(8), dp(12), dp(12));
            card.addView(content);
            LinearLayout heading = row();
            TextView title = text(set.name, 19, Color.WHITE);
            title.setTypeface(null, android.graphics.Typeface.BOLD);
            heading.addView(title, new LinearLayout.LayoutParams(0, -2, 1));
            heading.addView(action("Edit", v -> showEditor(index)));
            heading.addView(action("↑", v -> moveSet(index, -1)));
            heading.addView(action("↓", v -> moveSet(index, 1)));
            heading.addView(action("×", v -> confirmRemove(index)));
            content.addView(heading);
            ChipGroup chips = new ChipGroup(this);
            chips.setChipSpacingHorizontal(dp(2));
            for (String key : ShortcutSets.keys(set.keys)) chips.addView(chip(key, false));
            if (chips.getChildCount() == 0) {
                TextView empty = text("No keys", 13, 0xffaaaaaa);
                empty.setPadding(0, dp(8), 0, 0);
                content.addView(empty);
            } else {
                content.addView(chips);
            }
        }
        if (sets.isEmpty()) {
            TextView empty = text("No key sets. Add one to show it above the keyboard.", 15, Color.WHITE);
            empty.setPadding(dp(20), dp(20), dp(20), dp(20));
            body.addView(empty);
        }
        LinearLayout controls = row();
        controls.setPadding(dp(16), dp(8), dp(16), 0);
        Button reset = action("Restore defaults", v -> new AlertDialog.Builder(this)
                .setTitle("Restore default sets?")
                .setMessage("This replaces all custom sets and key changes.")
                .setPositiveButton("Restore", (dialog, which) -> {
                    sets = ShortcutSets.defaults();
                    persist();
                    showList();
                })
                .setNegativeButton("Cancel", null).show());
        LinearLayout.LayoutParams resetParams = new LinearLayout.LayoutParams(-1, dp(48));
        controls.addView(reset, resetParams);
        body.addView(controls);
        showPage("Shortcut key sets", v -> finish(), body);
    }

    private void moveSet(int index, int direction) {
        int target = index + direction;
        if (target < 0 || target >= sets.size()) return;
        int scrollY = currentScroll.getScrollY();
        Collections.swap(sets, index, target);
        persist();
        showList();
        currentScroll.post(() -> currentScroll.scrollTo(0, scrollY));
    }

    private void confirmRemove(int index) {
        new AlertDialog.Builder(this)
                .setTitle("Remove " + sets.get(index).name + "?")
                .setMessage("The key set can be added again later.")
                .setPositiveButton("Remove", (dialog, which) -> {
                    sets.remove(index);
                    persist();
                    showList();
                })
                .setNegativeButton("Cancel", null).show();
    }

    private void showEditor(int index) {
        editingIndex = index;
        draftKeys.clear();
        if (index == -3) draftKeys.addAll(ShortcutSets.keys(ShortcutSets.loadCompact(this)));
        else if (index >= 0) draftKeys.addAll(ShortcutSets.keys(sets.get(index).keys));
        LinearLayout body = column();
        body.setPadding(dp(16), dp(16), dp(16), dp(24));
        if (index != -3) {
            TextView label = text("SET NAME", 12, 0xffaaaaaa);
            body.addView(label);
            nameInput = new EditText(this);
            nameInput.setSingleLine(true);
            nameInput.setHint("Example: MOD");
            nameInput.setTextColor(Color.WHITE);
            nameInput.setHintTextColor(0xff888888);
            if (index >= 0) nameInput.setText(sets.get(index).name);
            body.addView(nameInput);
        } else {
            nameInput = null;
            TextView hint = text("Shown when the soft keyboard is hidden, including fullscreen mode.", 14, 0xffaaaaaa);
            body.addView(hint);
        }

        TextView previewTitle = text("KEY PREVIEW", 12, 0xffaaaaaa);
        previewTitle.setPadding(0, dp(20), 0, dp(8));
        body.addView(previewTitle);
        preview = new ChipGroup(this);
        preview.setChipSpacingHorizontal(dp(3));
        body.addView(preview);

        TextView editHint = text("Tap a key to edit it. Use the arrows to change its position.", 13, 0xffaaaaaa);
        editHint.setPadding(0, dp(22), 0, dp(8));
        body.addView(editHint);
        keyRows = column();
        body.addView(keyRows);

        LinearLayout addRow = row();
        addRow.setPadding(0, dp(14), 0, 0);
        Button choose = action("+ Choose key", v -> chooseKey());
        choose.setBackgroundTintList(ColorStateList.valueOf(ACCENT));
        addRow.addView(choose, new LinearLayout.LayoutParams(0, dp(48), 1));
        Button custom = action("+ Custom", v -> editKey(-1));
        LinearLayout.LayoutParams customParams = new LinearLayout.LayoutParams(0, dp(48), 1);
        customParams.setMargins(dp(8), 0, 0, 0);
        addRow.addView(custom, customParams);
        body.addView(addRow);

        Button save = action("Save set", v -> saveEditor());
        save.setBackgroundTintList(ColorStateList.valueOf(ACCENT));
        LinearLayout.LayoutParams saveParams = new LinearLayout.LayoutParams(-1, dp(52));
        saveParams.setMargins(0, dp(24), 0, 0);
        body.addView(save, saveParams);
        if (index == -3 || (index >= 0 && !ShortcutSets.defaultKeys(sets.get(index).name).isEmpty())) {
            Button reset = action("Reset this set's keys", v -> new AlertDialog.Builder(this)
                    .setTitle("Reset keys?")
                    .setPositiveButton("Reset", (dialog, which) -> {
                        draftKeys.clear();
                        draftKeys.addAll(ShortcutSets.keys(index == -3
                                ? ShortcutSets.DEFAULT_COMPACT
                                : ShortcutSets.defaultKeys(sets.get(index).name)));
                        renderKeys();
                    }).setNegativeButton("Cancel", null).show());
            body.addView(reset, new LinearLayout.LayoutParams(-1, dp(48)));
        }
        renderKeys();
        showPage(index == -3 ? "Edit fullscreen keys"
                        : index < 0 ? "Add key set" : "Edit " + sets.get(index).name,
                v -> showList(), body);
    }

    private void renderKeys() {
        preview.removeAllViews();
        keyRows.removeAllViews();
        for (int i = 0; i < draftKeys.size(); i++) {
            final int index = i;
            preview.addView(chip(draftKeys.get(i), false));
            LinearLayout line = row();
            TextView number = text(String.valueOf(i + 1), 13, 0xffaaaaaa);
            line.addView(number, new LinearLayout.LayoutParams(dp(28), -1));
            TextView key = text(displayKey(draftKeys.get(i)), 16, Color.WHITE);
            key.setOnClickListener(v -> editKey(index));
            line.addView(key, new LinearLayout.LayoutParams(0, -1, 1));
            line.addView(action("Edit", v -> editKey(index)));
            line.addView(action("←", v -> moveKey(index, -1)));
            line.addView(action("→", v -> moveKey(index, 1)));
            line.addView(action("×", v -> {
                draftKeys.remove(index);
                renderKeys();
            }));
            keyRows.addView(line, new LinearLayout.LayoutParams(-1, dp(48)));
        }
        if (draftKeys.isEmpty()) {
            TextView empty = text("No keys yet. Choose a key below.", 14, 0xffaaaaaa);
            preview.addView(empty);
        }
    }

    private void moveKey(int index, int direction) {
        int target = index + direction;
        if (target < 0 || target >= draftKeys.size()) return;
        Collections.swap(draftKeys, index, target);
        renderKeys();
    }

    private void chooseKey() {
        new AlertDialog.Builder(this).setTitle("Add a key")
                .setItems(KEY_CHOICES, (dialog, which) -> {
                    if (which == KEY_CHOICES.length - 1) editKey(-1);
                    else {
                        draftKeys.add(KEY_CHOICES[which]);
                        renderKeys();
                    }
                }).show();
    }

    private void editKey(int index) {
        EditText input = new EditText(this);
        input.setSingleLine(true);
        input.setHint("Key or literal text");
        if (index >= 0) input.setText(draftKeys.get(index));
        int padding = dp(20);
        LinearLayout wrapper = column();
        wrapper.setPadding(padding, 0, padding, 0);
        wrapper.addView(input);
        new AlertDialog.Builder(this).setTitle(index < 0 ? "Add custom key" : "Edit key")
                .setMessage("Use a named key such as PGUP or CTRL-C, or one text token.")
                .setView(wrapper)
                .setPositiveButton("Done", (dialog, which) -> {
                    String value = input.getText().toString().trim();
                    if (value.isEmpty() || value.matches(".*\\s+.*")) {
                        Toast.makeText(this, "Enter one key or text token without spaces", Toast.LENGTH_LONG).show();
                        return;
                    }
                    if (index < 0) draftKeys.add(value);
                    else draftKeys.set(index, value);
                    renderKeys();
                })
                .setNegativeButton("Cancel", null).show();
    }

    private void saveEditor() {
        if (editingIndex == -3) {
            if (draftKeys.isEmpty()) {
                Toast.makeText(this, "Add at least one key", Toast.LENGTH_SHORT).show();
                return;
            }
            ShortcutSets.saveCompact(this, String.join(" ", draftKeys));
            showList();
            return;
        }
        String name = nameInput.getText().toString().trim();
        if (name.isEmpty() || name.matches(".*\\s+.*")) {
            nameInput.setError("Use a name without spaces");
            return;
        }
        for (int i = 0; i < sets.size(); i++) {
            if (i != editingIndex && sets.get(i).name.equalsIgnoreCase(name)) {
                nameInput.setError("This name is already used");
                return;
            }
        }
        if (draftKeys.isEmpty()) {
            Toast.makeText(this, "Add at least one key", Toast.LENGTH_SHORT).show();
            return;
        }
        ShortcutSets.Set set = new ShortcutSets.Set(name, String.join(" ", draftKeys));
        if (editingIndex < 0) sets.add(set);
        else sets.set(editingIndex, set);
        persist();
        showList();
    }
}
