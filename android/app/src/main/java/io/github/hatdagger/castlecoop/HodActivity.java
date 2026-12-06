package io.github.hatdagger.castlecoop;

import android.content.Intent;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.provider.Settings;

import java.io.File;

import org.libsdl.app.SDLActivity;

public class HodActivity extends SDLActivity {
    @Override
    protected String[] getLibraries() {
        // libmain.so links the SDK modules it needs; the rest load at runtime by path.
        return new String[] { "c++_shared", "SDL3", "main" };
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        // Make sure Android/data/<package>/files exists, so it shows up for copying.
        File appDir = getExternalFilesDir(null);
        boolean inAppDir = appDir != null && new File(appDir, "assets/default.xex").isFile();
        // Without the game in the app folder, the native side looks in a shared CastleCoop
        // folder, which needs "All files access" on Android 11 and later.
        if (!inAppDir && Build.VERSION.SDK_INT >= Build.VERSION_CODES.R
                && !Environment.isExternalStorageManager()) {
            try {
                startActivity(new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
                        Uri.parse("package:" + getPackageName())));
            } catch (Exception e) {
                startActivity(new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION));
            }
        }
    }
}
