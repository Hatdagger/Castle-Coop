package io.github.hatdagger.castlecoop;

import android.content.Context;
import android.graphics.Color;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.View;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.util.ArrayList;
import java.util.List;

/**
 * An on-screen keyboard driven by the D-pad and face buttons (and touch), the same layout as the
 * in-game one: A types the focused key, X deletes, Y adds a space, LB toggles shift, START
 * finishes and B cancels.
 */
final class ControllerKeyboard extends FrameLayout {
    interface Listener {
        void onDone(String text);
        void onCancel();
    }

    private static final String[] ROWS = {"1234567890", "qwertyuiop", "asdfghjkl'", "zxcvbnm,.-"};
    private static final String[] SHIFT_ROWS = {"!@#$%^&*()", "QWERTYUIOP", "ASDFGHJKL\"", "ZXCVBNM?_/"};

    private final StringBuilder text = new StringBuilder();
    private final int maxLength;
    private final Listener listener;
    private final TextView field;
    private final List<TextView> keys = new ArrayList<>();
    private final TextView shiftKey;
    private boolean shift;

    ControllerKeyboard(Context c, String title, String initial, int maxLength, Listener listener) {
        super(c);
        this.maxLength = maxLength;
        this.listener = listener;
        text.append(initial);
        setBackgroundColor(Color.argb(210, 0, 0, 0));
        setClickable(true);  // Touches do not reach the menu behind.

        LinearLayout panel = new LinearLayout(c);
        panel.setOrientation(LinearLayout.VERTICAL);
        int pad = Ui.dp(c, 18);
        panel.setPadding(pad, pad, pad, pad);
        android.graphics.drawable.GradientDrawable bg = new android.graphics.drawable.GradientDrawable();
        bg.setColor(Ui.PANEL);
        bg.setCornerRadius(Ui.dp(c, 14));
        panel.setBackground(bg);

        TextView heading = new TextView(c);
        heading.setText(title);
        heading.setTextColor(Ui.TEXT);
        heading.setTextSize(22);
        panel.addView(heading);

        field = new TextView(c);
        field.setTextColor(Color.WHITE);
        field.setTextSize(22);
        field.setBackgroundColor(Color.rgb(20, 16, 18));
        field.setPadding(Ui.dp(c, 12), Ui.dp(c, 8), Ui.dp(c, 12), Ui.dp(c, 8));
        LinearLayout.LayoutParams fieldLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        fieldLp.setMargins(0, Ui.dp(c, 10), 0, Ui.dp(c, 10));
        panel.addView(field, fieldLp);

        for (int r = 0; r < ROWS.length; ++r) {
            LinearLayout row = new LinearLayout(c);
            row.setOrientation(LinearLayout.HORIZONTAL);
            for (int i = 0; i < ROWS[r].length(); ++i) {
                final int rr = r;
                final int ii = i;
                TextView key = Ui.item(c, "", 20);
                key.setGravity(Gravity.CENTER);
                key.setPadding(0, Ui.dp(c, 10), 0, Ui.dp(c, 10));
                key.setOnClickListener(v -> type(String.valueOf(
                        (shift ? SHIFT_ROWS : ROWS)[rr].charAt(ii))));
                row.addView(key, keyParams(c, 1f));
                keys.add(key);
            }
            panel.addView(row);
        }
        LinearLayout bottom = new LinearLayout(c);
        bottom.setOrientation(LinearLayout.HORIZONTAL);
        shiftKey = special(c, bottom, "Shift", v -> toggleShift());
        special(c, bottom, "Space", v -> type(" "));
        special(c, bottom, "Delete", v -> delete());
        special(c, bottom, "Done", v -> done());
        panel.addView(bottom);

        TextView hints = new TextView(c);
        hints.setText("A Type   X Delete   Y Space   LB Shift   START Done   B Cancel");
        hints.setTextColor(Ui.DIM);
        hints.setTextSize(14);
        hints.setPadding(0, Ui.dp(c, 10), 0, 0);
        panel.addView(hints);

        LayoutParams lp = new LayoutParams(Math.min(Ui.dp(c, 720),
                getResources().getDisplayMetrics().widthPixels - Ui.dp(c, 24)),
                LayoutParams.WRAP_CONTENT, Gravity.CENTER);
        addView(panel, lp);
        relabel();
        update();
        keys.get(10).requestFocus();  // "q"
    }

    private static LinearLayout.LayoutParams keyParams(Context c, float weight) {
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0,
                LinearLayout.LayoutParams.WRAP_CONTENT, weight);
        int m = Ui.dp(c, 3);
        lp.setMargins(m, m, m, m);
        return lp;
    }

    private TextView special(Context c, LinearLayout row, String label, View.OnClickListener l) {
        TextView key = Ui.item(c, label, 18);
        key.setGravity(Gravity.CENTER);
        key.setOnClickListener(l);
        row.addView(key, keyParams(c, 1f));
        return key;
    }

    private void relabel() {
        String[] rows = shift ? SHIFT_ROWS : ROWS;
        int k = 0;
        for (String row : rows) {
            for (int i = 0; i < row.length(); ++i) keys.get(k++).setText(String.valueOf(row.charAt(i)));
        }
        shiftKey.setText(shift ? "SHIFT" : "Shift");
    }

    private void update() {
        field.setText(text.toString() + "_");
    }

    private void type(String s) {
        if (text.length() + s.length() <= maxLength) text.append(s);
        if (shift) toggleShift();
        update();
    }

    private void delete() {
        if (text.length() > 0) text.setLength(text.length() - 1);
        update();
    }

    private void toggleShift() {
        shift = !shift;
        relabel();
    }

    private void done() {
        listener.onDone(text.toString());
    }

    /** Controller shortcuts. Returns true when the key was used. */
    boolean handleKey(KeyEvent e) {
        if (e.getAction() != KeyEvent.ACTION_DOWN) {
            return isShortcut(e.getKeyCode());
        }
        switch (e.getKeyCode()) {
            case KeyEvent.KEYCODE_BUTTON_X: delete(); return true;
            case KeyEvent.KEYCODE_BUTTON_Y: type(" "); return true;
            case KeyEvent.KEYCODE_BUTTON_L1: toggleShift(); return true;
            case KeyEvent.KEYCODE_BUTTON_START: done(); return true;
            case KeyEvent.KEYCODE_BUTTON_B:
            case KeyEvent.KEYCODE_BACK:
            case KeyEvent.KEYCODE_ESCAPE: listener.onCancel(); return true;
            case KeyEvent.KEYCODE_DEL: delete(); return true;
            default:
                // A hardware keyboard types straight in.
                int ch = e.getUnicodeChar();
                if (ch >= 32 && ch < 127) {
                    type(String.valueOf((char) ch));
                    return true;
                }
                return false;
        }
    }

    private static boolean isShortcut(int code) {
        return code == KeyEvent.KEYCODE_BUTTON_X || code == KeyEvent.KEYCODE_BUTTON_Y
                || code == KeyEvent.KEYCODE_BUTTON_L1 || code == KeyEvent.KEYCODE_BUTTON_START
                || code == KeyEvent.KEYCODE_BUTTON_B || code == KeyEvent.KEYCODE_BACK
                || code == KeyEvent.KEYCODE_ESCAPE || code == KeyEvent.KEYCODE_DEL;
    }
}
