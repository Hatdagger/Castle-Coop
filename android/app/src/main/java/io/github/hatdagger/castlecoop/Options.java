package io.github.hatdagger.castlecoop;

import android.content.Context;
import android.content.SharedPreferences;

import java.util.ArrayList;
import java.util.List;

/** Launcher options, kept in SharedPreferences and handed to the game as command line flags. */
final class Options {
    static final String PREFS = "castlecoop";

    static final String KEY_NAME = "player_name";
    static final String KEY_SCALE = "render_scale";
    static final String KEY_FXAA = "fxaa";
    static final String KEY_VSYNC = "vsync";
    static final String KEY_REFRESH = "match_refresh";

    static final int MAX_NAME = 15;

    private final SharedPreferences prefs;

    Options(Context context) {
        prefs = context.getSharedPreferences(PREFS, Context.MODE_PRIVATE);
    }

    String name() { return prefs.getString(KEY_NAME, "Player"); }
    int scale() { return prefs.getInt(KEY_SCALE, 1); }
    boolean fxaa() { return prefs.getBoolean(KEY_FXAA, false); }
    boolean vsync() { return prefs.getBoolean(KEY_VSYNC, true); }
    boolean matchRefresh() { return prefs.getBoolean(KEY_REFRESH, true); }

    void setName(String v) {
        String name = v.trim();
        if (name.length() > MAX_NAME) name = name.substring(0, MAX_NAME);
        prefs.edit().putString(KEY_NAME, name.isEmpty() ? "Player" : name).commit();
    }
    void setScale(int v) { prefs.edit().putInt(KEY_SCALE, Math.max(1, Math.min(2, v))).commit(); }
    void setFxaa(boolean v) { prefs.edit().putBoolean(KEY_FXAA, v).commit(); }
    void setVsync(boolean v) { prefs.edit().putBoolean(KEY_VSYNC, v).commit(); }
    void setMatchRefresh(boolean v) { prefs.edit().putBoolean(KEY_REFRESH, v).commit(); }

    /** Flags for the game. They come after CastleCoop/args.txt, so they win over it. */
    String[] toArgs() {
        List<String> args = new ArrayList<>();
        args.add("--online.gamertag=" + name());
        args.add("--gpu.resolution_scale_x=" + scale());
        args.add("--gpu.resolution_scale_y=" + scale());
        args.add("--gpu.xenos.swap_post_effect=" + (fxaa() ? "fxaa" : "none"));
        args.add("--gpu.vsync=" + (vsync() ? "true" : "false"));
        return args.toArray(new String[0]);
    }
}
