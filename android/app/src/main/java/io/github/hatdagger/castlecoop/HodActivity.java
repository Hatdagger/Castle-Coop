package io.github.hatdagger.castlecoop;

import org.libsdl.app.SDLActivity;

/** Runs the game. LauncherActivity checks files and permissions first. */
public class HodActivity extends SDLActivity {
    @Override
    protected String[] getLibraries() {
        // libmain.so links the SDK modules it needs; the rest load at runtime by path.
        return new String[] { "c++_shared", "SDL3", "main" };
    }
}
