package io.github.hatdagger.castlecoop;

import android.os.Bundle;
import android.view.Display;
import android.view.WindowManager;

import org.libsdl.app.SDLActivity;

/** Runs the game. LauncherActivity checks files and permissions first and holds the options. */
public class HodActivity extends SDLActivity {
    @Override
    protected String[] getLibraries() {
        // libmain.so links the SDK modules it needs; the rest load at runtime by path.
        return new String[] { "c++_shared", "SDL3", "main" };
    }

    @Override
    protected String[] getArguments() {
        return new Options(this).toArgs();
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        // The game pack the launcher built (GameBuilder) holds all the game code.
        try {
            android.system.Os.setenv("REX_LIBRARY_PATH", GameBuilder.packDir(this).getAbsolutePath(), true);
        } catch (Exception ignored) {
        }
        super.onCreate(savedInstanceState);
        if (new Options(this).matchRefresh()) {
            matchRefreshRate();
        }
    }

    /**
     * The game runs at 60 frames a second. On a 90, 144 or 165 Hz screen its frames land on an
     * uneven number of refreshes, which reads as stutter, so pick a display mode that is a whole
     * multiple of 60 Hz (60 or 120) at the current resolution, when the screen has one.
     */
    private void matchRefreshRate() {
        Display display = getWindowManager().getDefaultDisplay();
        Display.Mode current = display.getMode();
        Display.Mode best = null;
        for (Display.Mode mode : display.getSupportedModes()) {
            if (mode.getPhysicalWidth() != current.getPhysicalWidth()
                    || mode.getPhysicalHeight() != current.getPhysicalHeight()) {
                continue;
            }
            float rate = mode.getRefreshRate();
            float multiple = rate / 60f;
            if (Math.abs(multiple - Math.round(multiple)) > 0.02f || Math.round(multiple) < 1) {
                continue;
            }
            // Prefer the highest such rate: 120 Hz halves the wait for the next refresh.
            if (best == null || rate > best.getRefreshRate()) {
                best = mode;
            }
        }
        if (best != null && best.getModeId() != current.getModeId()) {
            WindowManager.LayoutParams lp = getWindow().getAttributes();
            lp.preferredDisplayModeId = best.getModeId();
            getWindow().setAttributes(lp);
        }
    }
}
