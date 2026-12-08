package io.github.hatdagger.castlecoop;

import android.app.Activity;
import android.content.Intent;
import android.media.MediaScannerConnection;
import android.graphics.Typeface;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.provider.Settings;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.View;
import android.widget.FrameLayout;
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
 * previous run's log, holds the options, and starts the game. Every part works with a controller:
 * the D-pad moves, A picks, left and right change an option, B goes back. Plain Android views, so
 * it works even when the native code cannot load.
 */
public class LauncherActivity extends Activity {
    static final String LAST_LOG = "castlecoop-last-run.txt";

    private Options options;
    private FrameLayout frame;
    private ScrollView menuScroll;
    private ScrollView logScroll;
    private TextView status;
    private TextView log;
    private TextView start;
    private TextView access;
    private TextView nameRow;
    private TextView scaleRow;
    private TextView fxaaRow;
    private TextView vsyncRow;
    private TextView refreshRow;
    private TextView fastCoresRow;
    private TextView fpsRow;
    private TextView fastSwitchRow;
    private TextView logRow;
    private TextView onlineRow;
    private TextView serverRow;
    private TextView upnpRow;
    private ControllerKeyboard keyboard;
    private View focusBeforeKeyboard;

    /** A row that changes with A, left or right. */
    private interface Cycle {
        void step(int direction);
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        options = new Options(this);
        frame = new FrameLayout(this);
        frame.setBackgroundColor(Ui.BACKGROUND);

        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        int pad = Ui.dp(this, 24);
        root.setPadding(pad, pad, pad, pad);

        TextView title = new TextView(this);
        title.setText("Castle Coop");
        title.setTextSize(30);
        title.setTypeface(Typeface.SERIF, Typeface.BOLD);
        title.setTextColor(Ui.TEXT);
        root.addView(title);

        status = new TextView(this);
        status.setTextSize(15);
        status.setTextColor(Ui.DIM);
        status.setPadding(0, Ui.dp(this, 6), 0, Ui.dp(this, 12));
        root.addView(status);

        LinearLayout menu = new LinearLayout(this);
        menu.setOrientation(LinearLayout.VERTICAL);
        start = addRow(menu, "Start game", v -> startGame());
        nameRow = addRow(menu, "", v -> editName());
        onlineRow = addCycleRow(menu, d -> options.stepOnlineMode(d));
        serverRow = addRow(menu, "", v -> editServer());
        upnpRow = addCycleRow(menu, d -> options.setUpnp(!options.upnp()));
        scaleRow = addCycleRow(menu, d -> options.setScale(options.scale() == 1 ? 2 : 1));
        fxaaRow = addCycleRow(menu, d -> options.setFxaa(!options.fxaa()));
        vsyncRow = addCycleRow(menu, d -> options.setVsync(!options.vsync()));
        refreshRow = addCycleRow(menu, d -> options.setMatchRefresh(!options.matchRefresh()));
        fastCoresRow = addCycleRow(menu, d -> options.setFastCores(!options.fastCores()));
        fastSwitchRow = addCycleRow(menu,
                d -> options.setFastBufferSwitch(!options.fastBufferSwitch()));
        fpsRow = addCycleRow(menu, d -> options.setShowFps(!options.showFps()));
        access = addRow(menu, "Allow file access", v -> requestAllFiles());
        logRow = addRow(menu, "Show last run log", v -> showLog(true));

        TextView hints = new TextView(this);
        hints.setText("D-pad Move    A Select    Left/Right Change    B Back");
        hints.setTextColor(Ui.DIM);
        hints.setTextSize(14);
        hints.setPadding(0, Ui.dp(this, 10), 0, 0);
        menu.addView(hints);

        menuScroll = new ScrollView(this);
        menuScroll.addView(menu);
        root.addView(menuScroll, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f));

        logScroll = new ScrollView(this);
        logScroll.setFocusable(true);
        logScroll.setBackground(Ui.focusBackground(this));
        log = new TextView(this);
        log.setTypeface(Typeface.MONOSPACE);
        log.setTextSize(11);
        log.setTextColor(Ui.TEXT);
        log.setPadding(Ui.dp(this, 10), Ui.dp(this, 10), Ui.dp(this, 10), Ui.dp(this, 10));
        logScroll.addView(log);
        logScroll.setVisibility(View.GONE);
        root.addView(logScroll, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f));

        frame.addView(root);
        setContentView(frame);
        updateRows();
    }

    private TextView addRow(LinearLayout menu, String text, View.OnClickListener click) {
        TextView row = Ui.item(this, text, 20);
        row.setOnClickListener(click);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        lp.setMargins(0, Ui.dp(this, 4), 0, Ui.dp(this, 4));
        menu.addView(row, lp);
        return row;
    }

    private TextView addCycleRow(LinearLayout menu, Cycle cycle) {
        TextView row = addRow(menu, "", v -> {
            cycle.step(1);
            updateRows();
        });
        row.setTag(cycle);
        return row;
    }

    private static String onlineLabel(String mode) {
        switch (mode) {
            case "xenia": return "Xenia Netplay";
            case "lan": return "LAN (same network)";
            case "custom": return "Custom server";
            default: return "Off";
        }
    }

    private void updateRows() {
        String mode = options.onlineMode();
        onlineRow.setText("Online play:  " + onlineLabel(mode));
        serverRow.setText("Custom server:  " + (options.server().isEmpty()
                ? "(not set)" : options.server()));
        serverRow.setVisibility(mode.equals("custom") ? View.VISIBLE : View.GONE);
        upnpRow.setText("Open router port automatically (UPnP):  " + (options.upnp() ? "On" : "Off"));
        upnpRow.setVisibility(mode.equals("off") || mode.equals("lan") ? View.GONE : View.VISIBLE);
        nameRow.setText("Player name:  " + options.name());
        // The game draws at 1920x1080 itself; the scale multiplies that.
        scaleRow.setText("Render resolution:  " + (options.scale() == 1
                ? "Native 1080p (fastest)" : "2x, 2160p (very heavy, PC-class GPU)"));
        fxaaRow.setText("Smooth edges (FXAA):  " + (options.fxaa() ? "On" : "Off"));
        vsyncRow.setText("VSync:  " + (options.vsync() ? "On" : "Off"));
        refreshRow.setText("Match screen to 60 Hz game:  " + (options.matchRefresh()
                ? "On (smoother on 90/120/144 Hz screens)" : "Off"));
        fastCoresRow.setText("Run on fast CPU cores only:  " + (options.fastCores()
                ? "On (steadier frame rate)" : "Off"));
        fpsRow.setText("Show FPS:  " + (options.showFps() ? "On" : "Off"));
        fastSwitchRow.setText("Skip color/depth buffer copies:  " + (options.fastBufferSwitch()
                ? "On (faster; turn off if graphics glitch)" : "Off"));
    }

    private void startGame() {
        startActivity(new Intent(this, HodActivity.class));
    }

    private interface TextSink {
        void accept(String text);
    }

    private void editName() {
        openKeyboard("Player name", options.name(), Options.MAX_NAME, options::setName);
    }

    private void editServer() {
        openKeyboard("Xenia server (host:port or URL)", options.server(), Options.MAX_SERVER,
                options::setServer);
    }

    private void openKeyboard(String title, String initial, int max, TextSink sink) {
        focusBeforeKeyboard = getCurrentFocus();
        keyboard = new ControllerKeyboard(this, title, initial, max,
                new ControllerKeyboard.Listener() {
                    @Override public void onDone(String text) {
                        sink.accept(text);
                        closeKeyboard();
                    }
                    @Override public void onCancel() {
                        closeKeyboard();
                    }
                });
        frame.addView(keyboard, new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT,
                Gravity.CENTER));
        menuScroll.setDescendantFocusability(ScrollView.FOCUS_BLOCK_DESCENDANTS);
    }

    private void closeKeyboard() {
        frame.removeView(keyboard);
        keyboard = null;
        menuScroll.setDescendantFocusability(ScrollView.FOCUS_AFTER_DESCENDANTS);
        updateRows();
        (focusBeforeKeyboard != null ? focusBeforeKeyboard : nameRow).requestFocus();
    }

    private void showLog(boolean show) {
        menuScroll.setVisibility(show ? View.GONE : View.VISIBLE);
        logScroll.setVisibility(show ? View.VISIBLE : View.GONE);
        if (show) {
            logScroll.requestFocus();
            logScroll.post(() -> logScroll.fullScroll(View.FOCUS_DOWN));
        } else {
            logRow.requestFocus();
        }
    }

    @Override
    public boolean dispatchKeyEvent(KeyEvent e) {
        if (keyboard != null && keyboard.handleKey(e)) {
            return true;
        }
        int code = e.getKeyCode();
        boolean down = e.getAction() == KeyEvent.ACTION_DOWN;
        if (code == KeyEvent.KEYCODE_BUTTON_A) {
            // Not every Android version treats the A button as "select"; make it always do so.
            View f = getCurrentFocus();
            if (down && e.getRepeatCount() == 0 && f != null) f.performClick();
            return true;
        }
        if (code == KeyEvent.KEYCODE_BUTTON_B || code == KeyEvent.KEYCODE_BACK
                || code == KeyEvent.KEYCODE_ESCAPE) {
            if (logScroll.getVisibility() == View.VISIBLE) {
                if (down) showLog(false);
                return true;
            }
            if (code == KeyEvent.KEYCODE_BUTTON_B) {
                return true;  // B never quits the launcher by accident.
            }
        }
        if (code == KeyEvent.KEYCODE_BUTTON_START && keyboard == null) {
            if (down && e.getRepeatCount() == 0 && start.isEnabled()) startGame();
            return true;
        }
        if (logScroll.getVisibility() == View.VISIBLE && down
                && (code == KeyEvent.KEYCODE_DPAD_UP || code == KeyEvent.KEYCODE_DPAD_DOWN)) {
            logScroll.smoothScrollBy(0, (code == KeyEvent.KEYCODE_DPAD_UP ? -1 : 1) * Ui.dp(this, 120));
            return true;
        }
        if (code == KeyEvent.KEYCODE_DPAD_LEFT || code == KeyEvent.KEYCODE_DPAD_RIGHT) {
            View f = getCurrentFocus();
            if (f != null && f.getTag() instanceof Cycle) {
                if (down) {
                    ((Cycle) f.getTag()).step(code == KeyEvent.KEYCODE_DPAD_LEFT ? -1 : 1);
                    updateRows();
                }
                return true;
            }
        }
        return super.dispatchKeyEvent(e);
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
        status.setText(found != null ? head : head + "\nLooked for assets/default.xex in:\n" + sb);
        start.setEnabled(found != null);
        start.setFocusable(found != null);
        start.setText(found != null ? "Start game" : "Start game (game files not found)");
        access.setVisibility(allFiles ? View.GONE : View.VISIBLE);
        if (keyboard == null && logScroll.getVisibility() != View.VISIBLE) {
            (found != null ? start : allFiles ? nameRow : access).requestFocus();
        }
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
            File file = new File(dir, LAST_LOG);
            try (FileOutputStream out = new FileOutputStream(file)) {
                out.write(sb.toString().getBytes("UTF-8"));
                out.getFD().sync();
            }
            // Other apps (file pickers, chat apps) read shared storage through the media index,
            // which keeps an old size, even 0, until the file is scanned again.
            MediaScannerConnection.scanFile(this, new String[] {file.getPath()}, null, null);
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
