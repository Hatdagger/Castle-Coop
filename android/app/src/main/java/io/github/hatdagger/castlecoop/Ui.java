package io.github.hatdagger.castlecoop;

import android.content.Context;
import android.graphics.Color;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.StateListDrawable;
import android.util.TypedValue;
import android.view.Gravity;
import android.widget.TextView;

/** Shared look of the launcher: large rows with a focus ring that reads well from a distance. */
final class Ui {
    static final int BACKGROUND = Color.rgb(16, 12, 14);
    static final int PANEL = Color.rgb(38, 30, 32);
    static final int ACCENT = Color.rgb(196, 40, 52);
    static final int TEXT = Color.rgb(236, 228, 214);
    static final int DIM = Color.rgb(160, 150, 140);

    private Ui() {}

    static int dp(Context c, float v) {
        return Math.round(TypedValue.applyDimension(
                TypedValue.COMPLEX_UNIT_DIP, v, c.getResources().getDisplayMetrics()));
    }

    private static GradientDrawable shape(Context c, int fill, int stroke, float strokeDp) {
        GradientDrawable d = new GradientDrawable();
        d.setColor(fill);
        d.setCornerRadius(dp(c, 10));
        if (strokeDp > 0) d.setStroke(dp(c, strokeDp), stroke);
        return d;
    }

    /** Background for anything focusable: dim at rest, bright ring when focused or pressed. */
    static StateListDrawable focusBackground(Context c) {
        StateListDrawable s = new StateListDrawable();
        s.addState(new int[] {android.R.attr.state_pressed},
                shape(c, ACCENT, Color.WHITE, 3));
        s.addState(new int[] {android.R.attr.state_focused},
                shape(c, Color.rgb(110, 30, 40), Color.WHITE, 3));
        s.addState(new int[] {-android.R.attr.state_enabled},
                shape(c, Color.rgb(28, 24, 26), 0, 0));
        s.addState(new int[] {}, shape(c, PANEL, Color.rgb(70, 56, 58), 1));
        return s;
    }

    /** A large, focusable row or key. */
    static TextView item(Context c, String text, float textSp) {
        TextView v = new TextView(c);
        v.setText(text);
        v.setTextColor(TEXT);
        v.setTextSize(textSp);
        v.setFocusable(true);
        v.setClickable(true);
        v.setGravity(Gravity.CENTER_VERTICAL);
        v.setBackground(focusBackground(c));
        int pad = dp(c, 14);
        v.setPadding(pad + dp(c, 6), pad, pad, pad);
        return v;
    }
}
