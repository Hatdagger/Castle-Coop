package io.github.hatdagger.castlecoop;

import android.content.Context;
import android.os.Handler;
import android.os.Looper;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.util.ArrayList;
import java.util.List;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/**
 * Builds the game pack on the device from the player's own files, with hod_builder
 * (src/builder/hod_builder.cpp). The app ships the compiler (libclang.so, liblld.so), the
 * recompiler (librexglue.so) and the builder kit (assets/kit.zip: SDK headers and libraries,
 * the manifest template, our hook sources). None of it comes from the game.
 *
 * Layout:
 *   <game folder>/packages   the player's packages (58410A7A/..., Cache/TU_...), optional when
 *                            assets/ is already unpacked
 *   <game folder>/assets ... unpacked game files, which the game reads
 *   files/work               manifest, generated code, objects, logs (work/assets etc. link to
 *                            the game folder)
 *   files/pack               the finished game pack; only app-private storage may hold code
 */
final class GameBuilder {
    /** Bump with src/main.cpp kGamePackVersion: an old pack is rebuilt. */
    static final int PACK_VERSION = 1;

    interface Listener {
        void onLine(String stage, int done, int total, String message);
        void onFinished(boolean ok, long seconds, String message);
    }

    private final Context context;
    private final Handler main = new Handler(Looper.getMainLooper());
    private volatile Process process;

    GameBuilder(Context context) {
        this.context = context;
    }

    static File packDir(Context c) {
        return new File(c.getFilesDir(), "pack");
    }

    /** True when a finished pack of the current version is there. */
    static boolean packReady(Context c) {
        File stamp = new File(packDir(c), "hod_game_pack.txt");
        if (!stamp.isFile() || !new File(packDir(c), "libhod_game.so").isFile()) return false;
        try {
            String text = new String(java.nio.file.Files.readAllBytes(stamp.toPath()), "UTF-8");
            return text.contains("version=" + PACK_VERSION + "\n");
        } catch (Exception e) {
            return false;
        }
    }

    boolean running() {
        return process != null;
    }

    void cancel() {
        Process p = process;
        if (p != null) p.destroy();
    }

    /** gameDir: the CastleCoop folder (holds assets/ or packages/). */
    void start(File gameDir, int jobs, Listener listener) {
        new Thread(() -> run(gameDir, jobs, listener), "GameBuilder").start();
    }

    private void run(File gameDir, int jobs, Listener listener) {
        long t0 = System.currentTimeMillis();
        String lastError = "";
        try {
            say(listener, "prepare", 0, 1, "Unpacking the build kit...");
            File kit = unpackKit();
            File work = new File(context.getFilesDir(), "work");
            work.mkdirs();
            for (String name : new String[] {"assets", "assets_update", "user"}) {
                File target = new File(gameDir, name);
                target.mkdirs();
                File link = new File(work, name);
                link.delete();
                android.system.Os.symlink(target.getAbsolutePath(), link.getAbsolutePath());
            }
            String bin = context.getApplicationInfo().nativeLibraryDir;
            File out = packDir(context);
            out.mkdirs();
            new File(out, "hod_game_pack.txt").delete();
            List<String> cmd = new ArrayList<>();
            cmd.add(bin + "/libhod_builder.so");
            File packages = new File(gameDir, "packages");
            if (packages.isDirectory()) {
                cmd.add("--content");
                cmd.add(packages.getAbsolutePath());
            }
            cmd.add("--work");
            cmd.add(work.getAbsolutePath());
            cmd.add("--out");
            cmd.add(out.getAbsolutePath());
            cmd.add("--kit");
            cmd.add(kit.getAbsolutePath());
            cmd.add("--rexglue");
            cmd.add(bin + "/librexglue.so");
            cmd.add("--var");
            cmd.add("BIN=" + bin);
            cmd.add("--jobs");
            cmd.add(Integer.toString(jobs));
            ProcessBuilder pb = new ProcessBuilder(cmd).redirectErrorStream(true);
            pb.environment().put("TMPDIR", context.getCacheDir().getAbsolutePath());
            pb.environment().put("HOME", context.getFilesDir().getAbsolutePath());
            // rexglue and the builder link the app's own libraries (libc++_shared, librex*).
            pb.environment().put("LD_LIBRARY_PATH", bin);
            process = pb.start();
            String stage = "";
            try (BufferedReader r = new BufferedReader(new InputStreamReader(process.getInputStream()))) {
                for (String line; (line = r.readLine()) != null;) {
                    if (line.startsWith("STAGE ")) {
                        stage = line.substring(6);
                        say(listener, stage, 0, 0, null);
                    } else if (line.startsWith("PROGRESS ")) {
                        String[] p = line.split(" ");
                        say(listener, stage, Integer.parseInt(p[1]), Integer.parseInt(p[2]), null);
                    } else if (line.startsWith("ERROR ")) {
                        lastError = line.substring(6);
                        say(listener, stage, -1, -1, lastError);
                    } else if (line.startsWith("WARN ")) {
                        say(listener, stage, -1, -1, line.substring(5));
                    }
                }
            }
            int code = process.waitFor();
            long secs = (System.currentTimeMillis() - t0) / 1000;
            boolean ok = code == 0 && packReady(context);
            String msg = ok ? "" : (lastError.isEmpty() ? "builder exited with " + code : lastError);
            main.post(() -> listener.onFinished(ok, secs, msg));
        } catch (Exception e) {
            long secs = (System.currentTimeMillis() - t0) / 1000;
            main.post(() -> listener.onFinished(false, secs, e.toString()));
        } finally {
            process = null;
        }
    }

    /**
     * The builder's error names the log of the step that failed ("..., see /path"). Returns the
     * error with the end of that log, which holds the compiler's own message.
     */
    static String errorDetails(String message) {
        StringBuilder sb = new StringBuilder(message).append("\n\n");
        int see = message.lastIndexOf("see /");
        if (see < 0) return sb.toString();
        File f = new File(message.substring(see + 4).trim());
        try {
            List<String> lines = java.nio.file.Files.readAllLines(f.toPath());
            // The first errors explain the rest; keep the start, and the end if it is long.
            int n = lines.size();
            if (n <= 120) {
                for (String l : lines) sb.append(l).append('\n');
            } else {
                for (String l : lines.subList(0, 80)) sb.append(l).append('\n');
                sb.append("\n... ").append(n - 120).append(" lines left out ...\n\n");
                for (String l : lines.subList(n - 40, n)) sb.append(l).append('\n');
            }
            if (n == 0) sb.append("(the log is empty: the program may have crashed)\n");
        } catch (Exception e) {
            sb.append("(could not read ").append(f).append(": ").append(e).append(")\n");
        }
        return sb.toString();
    }

    private void say(Listener l, String stage, int done, int total, String message) {
        main.post(() -> l.onLine(stage, done, total, message));
    }

    /** assets/kit.zip goes to files/kit once per app version. */
    private File unpackKit() throws Exception {
        File kit = new File(context.getFilesDir(), "kit");
        File stamp = new File(kit, ".version");
        String version = Long.toString(context.getPackageManager()
                .getPackageInfo(context.getPackageName(), 0).getLongVersionCode());
        if (stamp.isFile() && version.equals(new String(
                java.nio.file.Files.readAllBytes(stamp.toPath()), "UTF-8"))) {
            return kit;
        }
        deleteTree(kit);
        kit.mkdirs();
        String root = kit.getCanonicalPath() + File.separator;
        try (InputStream raw = context.getAssets().open("kit.zip");
             ZipInputStream zip = new ZipInputStream(raw)) {
            byte[] buf = new byte[1 << 16];
            for (ZipEntry e; (e = zip.getNextEntry()) != null;) {
                File f = new File(kit, e.getName());
                if (!f.getCanonicalPath().startsWith(root)) continue;
                if (e.isDirectory()) {
                    f.mkdirs();
                    continue;
                }
                f.getParentFile().mkdirs();
                try (OutputStream o = new FileOutputStream(f)) {
                    for (int n; (n = zip.read(buf)) > 0;) o.write(buf, 0, n);
                }
            }
        }
        try (OutputStream o = new FileOutputStream(stamp)) {
            o.write(version.getBytes("UTF-8"));
        }
        return kit;
    }

    private static void deleteTree(File f) {
        File[] kids = f.listFiles();
        if (kids != null) for (File k : kids) deleteTree(k);
        f.delete();
    }
}
