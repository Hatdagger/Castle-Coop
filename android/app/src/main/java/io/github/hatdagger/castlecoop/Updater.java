package io.github.hatdagger.castlecoop;

import android.app.Activity;
import android.app.PendingIntent;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageInfo;
import android.content.pm.PackageInstaller;
import android.content.pm.PackageManager;
import android.content.pm.Signature;
import android.net.Uri;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.provider.Settings;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.util.Arrays;

/**
 * Updates the app from the project's GitHub releases. Only published releases count (GitHub's
 * "latest" skips drafts and pre-releases), and they hold only the app: no game code or data.
 * The APK must be signed with the same key as the installed app, or it is refused before Android
 * is even asked. Android shows its own install prompt; after the update UpdateReceiver opens the
 * launcher again.
 */
final class Updater {
    static final String REPO = "Hatdagger/Castle-Coop";
    private static final String LATEST = "https://api.github.com/repos/" + REPO + "/releases/latest";

    interface Listener {
        void onStatus(String text, boolean updateReady);
    }

    private final Activity activity;
    private final Listener listener;
    private final Handler main = new Handler(Looper.getMainLooper());
    private String latestVersion;
    private String apkUrl;
    private long apkSize;
    private boolean busy;

    Updater(Activity activity, Listener listener) {
        this.activity = activity;
        this.listener = listener;
    }

    String currentVersion() {
        try {
            return activity.getPackageManager().getPackageInfo(activity.getPackageName(), 0).versionName;
        } catch (Exception e) {
            return "0";
        }
    }

    boolean updateReady() {
        return apkUrl != null;
    }

    private void post(String text) {
        main.post(() -> listener.onStatus(text, apkUrl != null));
    }

    /** Asks GitHub for the newest release. quiet: say nothing when it fails or nothing is new. */
    void check(boolean quiet) {
        if (busy) return;
        busy = true;
        if (!quiet) post("Checking for updates...");
        new Thread(() -> {
            try {
                JSONObject release = new JSONObject(new String(get(LATEST), "UTF-8"));
                String tag = release.optString("tag_name", "");
                String version = tag.startsWith("v") ? tag.substring(1) : tag;
                String url = null;
                long size = 0;
                JSONArray assets = release.optJSONArray("assets");
                for (int i = 0; assets != null && i < assets.length(); i++) {
                    JSONObject a = assets.getJSONObject(i);
                    String name = a.optString("name", "");
                    if (name.endsWith(".apk") && name.contains("android")) {
                        url = a.optString("browser_download_url", null);
                        size = a.optLong("size", 0);
                        break;
                    }
                }
                String current = currentVersion();
                if (url != null && compare(version, current) > 0) {
                    latestVersion = version;
                    apkUrl = url;
                    apkSize = size;
                    post("Update available: " + version + " (you have " + current + ")");
                } else if (!quiet) {
                    post("Up to date (" + current + ")");
                } else {
                    post("");
                }
            } catch (java.io.FileNotFoundException e) {
                if (!quiet) post("No releases published yet (you have " + currentVersion() + ")");
            } catch (Exception e) {
                if (!quiet) post("Could not check for updates: " + e.getMessage());
            } finally {
                busy = false;
            }
        }).start();
    }

    /** Downloads the update and hands it to Android's installer. */
    void install() {
        if (busy || apkUrl == null) return;
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O
                && !activity.getPackageManager().canRequestPackageInstalls()) {
            post("Allow Castle Coop to install apps, then come back and pick Update again.");
            activity.startActivity(new Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES,
                    Uri.parse("package:" + activity.getPackageName())));
            return;
        }
        busy = true;
        new Thread(() -> {
            try {
                File apk = new File(activity.getCacheDir(), "update.apk");
                download(apkUrl, apk);
                post("Checking the update...");
                if (!sameSigner(apk)) {
                    apk.delete();
                    post("Update refused: it is not signed with this app's key.");
                    return;
                }
                post("Installing " + latestVersion + "...");
                commit(apk);
            } catch (Exception e) {
                post("Update failed: " + e.getMessage());
            } finally {
                busy = false;
            }
        }).start();
    }

    private void download(String url, File to) throws Exception {
        HttpURLConnection c = open(url);
        long total = c.getContentLengthLong() > 0 ? c.getContentLengthLong() : apkSize;
        try (InputStream in = c.getInputStream(); OutputStream out = new FileOutputStream(to)) {
            byte[] buf = new byte[1 << 16];
            long done = 0;
            int lastPct = -1;
            for (int n; (n = in.read(buf)) > 0;) {
                out.write(buf, 0, n);
                done += n;
                int pct = total > 0 ? (int) (done * 100 / total) : -1;
                if (pct != lastPct) {
                    lastPct = pct;
                    post("Downloading " + latestVersion + "... "
                            + (pct >= 0 ? pct + "%" : (done >> 20) + " MB"));
                }
            }
        } finally {
            c.disconnect();
        }
    }

    @SuppressWarnings("deprecation")
    private boolean sameSigner(File apk) {
        PackageManager pm = activity.getPackageManager();
        try {
            Signature[] mine;
            Signature[] theirs;
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.P) {
                PackageInfo installed = pm.getPackageInfo(activity.getPackageName(),
                        PackageManager.GET_SIGNING_CERTIFICATES);
                PackageInfo update = pm.getPackageArchiveInfo(apk.getPath(),
                        PackageManager.GET_SIGNING_CERTIFICATES);
                if (update == null || update.signingInfo == null) return false;
                if (!activity.getPackageName().equals(update.packageName)) return false;
                mine = installed.signingInfo.getApkContentsSigners();
                theirs = update.signingInfo.getApkContentsSigners();
            } else {
                mine = pm.getPackageInfo(activity.getPackageName(), PackageManager.GET_SIGNATURES).signatures;
                PackageInfo update = pm.getPackageArchiveInfo(apk.getPath(), PackageManager.GET_SIGNATURES);
                if (update == null) return false;
                theirs = update.signatures;
            }
            return mine != null && theirs != null && Arrays.equals(mine, theirs);
        } catch (Exception e) {
            return false;
        }
    }

    private void commit(File apk) throws Exception {
        PackageInstaller installer = activity.getPackageManager().getPackageInstaller();
        PackageInstaller.SessionParams params =
                new PackageInstaller.SessionParams(PackageInstaller.SessionParams.MODE_FULL_INSTALL);
        params.setAppPackageName(activity.getPackageName());
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            // Skips the prompt where Android allows it (this app installed itself before).
            params.setRequireUserAction(PackageInstaller.SessionParams.USER_ACTION_NOT_REQUIRED);
        }
        int id = installer.createSession(params);
        try (PackageInstaller.Session session = installer.openSession(id)) {
            try (OutputStream out = session.openWrite("base.apk", 0, apk.length());
                 InputStream in = new FileInputStream(apk)) {
                byte[] buf = new byte[1 << 16];
                for (int n; (n = in.read(buf)) > 0;) out.write(buf, 0, n);
                session.fsync(out);
            }
            Intent done = new Intent(activity, UpdateReceiver.class).setAction(UpdateReceiver.ACTION_STATUS);
            int flags = PendingIntent.FLAG_UPDATE_CURRENT
                    | (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S ? PendingIntent.FLAG_MUTABLE : 0);
            PendingIntent pi = PendingIntent.getBroadcast(activity, id, done, flags);
            session.commit(pi.getIntentSender());
        }
    }

    private static HttpURLConnection open(String url) throws Exception {
        for (int hops = 0; hops < 5; hops++) {
            HttpURLConnection c = (HttpURLConnection) new URL(url).openConnection();
            c.setConnectTimeout(15000);
            c.setReadTimeout(30000);
            c.setInstanceFollowRedirects(false);
            c.setRequestProperty("Accept", "application/vnd.github+json, application/octet-stream");
            c.setRequestProperty("User-Agent", "CastleCoop-Updater");
            int code = c.getResponseCode();
            if (code >= 300 && code < 400) {
                url = new URL(new URL(url), c.getHeaderField("Location")).toString();
                c.disconnect();
                continue;
            }
            if (code == 404) throw new java.io.FileNotFoundException(url);
            if (code != 200) throw new java.io.IOException("HTTP " + code);
            return c;
        }
        throw new java.io.IOException("too many redirects");
    }

    private static byte[] get(String url) throws Exception {
        HttpURLConnection c = open(url);
        try (InputStream in = c.getInputStream()) {
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            byte[] buf = new byte[8192];
            for (int n; (n = in.read(buf)) > 0;) out.write(buf, 0, n);
            return out.toByteArray();
        } finally {
            c.disconnect();
        }
    }

    /** Compares dotted versions: 0.1.10 is newer than 0.1.9. */
    static int compare(String a, String b) {
        String[] x = a.split("[.-]");
        String[] y = b.split("[.-]");
        for (int i = 0; i < Math.max(x.length, y.length); i++) {
            int p = i < x.length ? parse(x[i]) : 0;
            int q = i < y.length ? parse(y[i]) : 0;
            if (p != q) return Integer.compare(p, q);
        }
        return 0;
    }

    private static int parse(String s) {
        try {
            return Integer.parseInt(s.replaceAll("[^0-9]", ""));
        } catch (NumberFormatException e) {
            return 0;
        }
    }
}
