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
    static final String KEY_ONLINE = "online_mode";
    static final String KEY_SERVER = "online_server";
    static final String KEY_UPNP = "online_upnp";
    static final String KEY_FAST_CORES = "fast_cores";
    static final String KEY_SHOW_FPS = "show_fps";
    static final String KEY_FAST_SWITCH = "fast_buffer_switch";

    /** Online modes, in the order the launcher cycles them. */
    static final String[] ONLINE_MODES = {"off", "xenia", "lan", "custom"};
    static final int MAX_SERVER = 120;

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
    String onlineMode() { return prefs.getString(KEY_ONLINE, "off"); }
    String server() { return prefs.getString(KEY_SERVER, ""); }
    boolean upnp() { return prefs.getBoolean(KEY_UPNP, true); }
    boolean fastCores() { return prefs.getBoolean(KEY_FAST_CORES, true); }
    boolean showFps() { return prefs.getBoolean(KEY_SHOW_FPS, false); }
    boolean fastBufferSwitch() { return prefs.getBoolean(KEY_FAST_SWITCH, true); }

    void setName(String v) {
        String name = v.trim();
        if (name.length() > MAX_NAME) name = name.substring(0, MAX_NAME);
        prefs.edit().putString(KEY_NAME, name.isEmpty() ? "Player" : name).commit();
    }
    void setScale(int v) { prefs.edit().putInt(KEY_SCALE, Math.max(1, Math.min(2, v))).commit(); }
    void setFxaa(boolean v) { prefs.edit().putBoolean(KEY_FXAA, v).commit(); }
    void setVsync(boolean v) { prefs.edit().putBoolean(KEY_VSYNC, v).commit(); }
    void setMatchRefresh(boolean v) { prefs.edit().putBoolean(KEY_REFRESH, v).commit(); }
    void setOnlineMode(String v) { prefs.edit().putString(KEY_ONLINE, v).commit(); }
    void setServer(String v) {
        String server = v.trim();
        if (server.length() > MAX_SERVER) server = server.substring(0, MAX_SERVER);
        prefs.edit().putString(KEY_SERVER, server).commit();
    }
    void setUpnp(boolean v) { prefs.edit().putBoolean(KEY_UPNP, v).commit(); }
    void setFastCores(boolean v) { prefs.edit().putBoolean(KEY_FAST_CORES, v).commit(); }
    void setShowFps(boolean v) { prefs.edit().putBoolean(KEY_SHOW_FPS, v).commit(); }
    void setFastBufferSwitch(boolean v) { prefs.edit().putBoolean(KEY_FAST_SWITCH, v).commit(); }

    void stepOnlineMode(int direction) {
        int i = 0;
        for (int k = 0; k < ONLINE_MODES.length; ++k) if (ONLINE_MODES[k].equals(onlineMode())) i = k;
        int n = ONLINE_MODES.length;
        setOnlineMode(ONLINE_MODES[((i + direction) % n + n) % n]);
    }

    /** Flags for the game. They come after CastleCoop/args.txt, so they win over it. */
    String[] toArgs() {
        List<String> args = new ArrayList<>();
        args.add("--kernel.gamertag=" + name());  // The name the game shows.
        args.add("--online.gamertag=" + name());
        args.add("--gpu.resolution_scale_x=" + scale());
        args.add("--gpu.resolution_scale_y=" + scale());
        args.add("--gpu.xenos.swap_post_effect=" + (fxaa() ? "fxaa" : "none"));
        args.add("--gpu.vsync=" + (vsync() ? "true" : "false"));
        args.add("--gpu.xenos.skip_color_depth_transfers=" + (fastBufferSwitch() ? "true" : "false"));
        // Read by src/android_main.cpp, not the game.
        args.add("--android.fast_cores=" + (fastCores() ? "true" : "false"));
        args.add("--android.show_fps=" + (showFps() ? "true" : "false"));
        String mode = onlineMode();
        args.add("--online.enabled=" + (mode.equals("off") ? "false" : "true"));
        if (mode.equals("lan")) {
            args.add("--online.lobby=lan");
        } else if (mode.equals("custom") && !server().isEmpty()) {
            args.add("--online.lobby=xenia:" + server());
        } else if (!mode.equals("off")) {
            args.add("--online.lobby=xenia");
        }
        args.add("--online.upnp=" + (upnp() ? "true" : "false"));
        return args.toArray(new String[0]);
    }
}
