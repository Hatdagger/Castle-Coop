package io.github.hatdagger.castlecoop;

import android.app.Activity;
import android.content.Intent;
import android.graphics.Color;
import android.graphics.Typeface;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.provider.Settings;
import android.view.View;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStreamReader;
import java.util.ArrayList;
import java.util.List;

/**
 * First screen: finds the game folder, gets "All files access" when it is needed, keeps the
 * previous run's log, and starts the game. Plain Android views, so it works even when the
 * native code cannot load.
 */
public class LauncherActivity extends Activity {
    static final String LAST_LOG = "castlecoop-last-run.txt";

    private TextView status;
    private TextView log;
    private Button start;
    private Button access;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setPadding(40, 30, 40, 30);
        root.setBackgroundColor(Color.rgb(20, 20, 28));

        TextView title = new TextView(this);
        title.setText("Castle Coop");
        title.setTextSize(26);
        title.setTextColor(Color.WHITE);
        root.addView(title);

        status = new TextView(this);
        status.setTextSize(16);
        status.setTextColor(Color.rgb(220, 220, 220));
        status.setPadding(0, 16, 0, 16);
        root.addView(status);

        LinearLayout buttons = new LinearLayout(this);
        buttons.setOrientation(LinearLayout.HORIZONTAL);
        start = new Button(this);
        start.setText("Start game");
        start.setOnClickListener(v -> startActivity(new Intent(this, HodActivity.class)));
        buttons.addView(start);
        access = new Button(this);
        access.setText("Allow file access");
        access.setOnClickListener(v -> requestAllFiles());
        buttons.addView(access);
        root.addView(buttons);

        TextView logTitle = new TextView(this);
        logTitle.setText("Last run log (saved as " + LAST_LOG + "):");
        logTitle.setTextColor(Color.rgb(160, 160, 160));
        logTitle.setPadding(0, 20, 0, 6);
        root.addView(logTitle);

        ScrollView scroll = new ScrollView(this);
        log = new TextView(this);
        log.setTypeface(Typeface.MONOSPACE);
        log.setTextSize(11);
        log.setTextColor(Color.rgb(200, 230, 200));
        log.setTextIsSelectable(true);
        scroll.addView(log);
        root.addView(scroll, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f));

        setContentView(root);
    }

    @Override
    protected void onResume() {
        super.onResume();
        refresh();
    }

    private boolean hasAllFiles() {
        return Build.VERSION.SDK_INT < Build.VERSION_CODES.R || Environment.isExternalStorageManager();
    }

    private void requestAllFiles() {
        try {
            startActivity(new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
                    Uri.parse("package:" + getPackageName())));
        } catch (Exception e) {
            startActivity(new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION));
        }
    }

    /** Folders the native side checks, in its order (src/android_main.cpp). */
    private List<File> candidates() {
        List<File> out = new ArrayList<>();
        File app = getExternalFilesDir(null);
        if (app != null) out.add(app);
        out.add(new File("/storage/emulated/0/CastleCoop"));
        File[] vols = new File("/storage").listFiles();
        if (vols != null) {
            for (File v : vols) {
                String n = v.getName();
                if (!n.equals("emulated") && !n.equals("self")) out.add(new File(v, "CastleCoop"));
            }
        }
        return out;
    }

    private void refresh() {
        // The game runs in its own process (":game"). Its lines and a native crash
        // ("Fatal signal") stay in this app's logcat buffer, so save them on every return here.
        saveLastRunLog();
        boolean allFiles = hasAllFiles();
        File found = null;
        StringBuilder sb = new StringBuilder();
        for (File c : candidates()) {
            boolean ok = new File(c, "assets/default.xex").isFile();
            sb.append(ok ? "  [found]  " : "  [  -  ]  ").append(c.getPath()).append('\n');
            if (ok && found == null) found = c;
        }
        String head;
        if (found != null) {
            head = "Game files found in " + found.getPath() + ".";
        } else if (!allFiles) {
            head = "Castle Coop needs \"All files access\" to read the CastleCoop folder. "
                    + "Press \"Allow file access\", turn it on, then come back.";
        } else {
            head = "Game files not found. Put the CastleCoop folder (assets, assets_update, user) "
                    + "at the top of internal storage or the SD card.";
        }
        status.setText(head + "\n\nAll files access: " + (allFiles ? "on" : "off")
                + "\nLooked for assets/default.xex in:\n" + sb);
        start.setEnabled(found != null);
        access.setVisibility(allFiles ? View.GONE : View.VISIBLE);
        (found != null ? start : access).requestFocus();
        log.setText(readLastLog());
    }

    private File logDir() {
        File shared = new File("/storage/emulated/0/CastleCoop");
        if (hasAllFiles() && shared.isDirectory() && shared.canWrite()) return shared;
        return getExternalFilesDir(null);
    }

    private void saveLastRunLog() {
        try {
            Process p = Runtime.getRuntime().exec(new String[] {
                    "logcat", "-d", "-v", "threadtime", "-b", "main,system,crash"});
            BufferedReader r = new BufferedReader(new InputStreamReader(p.getInputStream()));
            StringBuilder sb = new StringBuilder();
            for (String line; (line = r.readLine()) != null;) sb.append(line).append('\n');
            p.waitFor();
            if (sb.length() == 0) return;
            File dir = logDir();
            if (dir == null) return;
            dir.mkdirs();
            try (FileOutputStream out = new FileOutputStream(new File(dir, LAST_LOG))) {
                out.write(sb.toString().getBytes("UTF-8"));
            }
        } catch (Exception ignored) {
        }
    }

    private String readLastLog() {
        for (File dir : new File[] {logDir(), getExternalFilesDir(null)}) {
            if (dir == null) continue;
            File f = new File(dir, LAST_LOG);
            if (!f.isFile()) continue;
            try (BufferedReader r = new BufferedReader(
                    new InputStreamReader(new java.io.FileInputStream(f), "UTF-8"))) {
                // Keep the interesting part: the game's lines and any crash, newest last.
                List<String> keep = new ArrayList<>();
                for (String line; (line = r.readLine()) != null;) {
                    if (line.contains("ReXGlue") || line.contains("SDL") || line.contains("Castle")
                            || line.contains("libc") || line.contains("DEBUG")
                            || line.contains("AndroidRuntime") || line.contains("linker")
                            || line.contains("Exception") || line.contains("vulkan")
                            || line.contains("Adreno")) {
                        keep.add(line);
                    }
                }
                int from = Math.max(0, keep.size() - 200);
                return String.join("\n", keep.subList(from, keep.size()));
            } catch (Exception e) {
                return "(could not read " + f + ": " + e + ")";
            }
        }
        return "(no log yet)";
    }
}
