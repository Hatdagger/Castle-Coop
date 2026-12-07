package io.github.hatdagger.castlecoop;

import java.io.ByteArrayOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;

/** Blocking HTTPS calls for the native netplay engine (src/online/net/http_android.cpp). */
public final class LobbyHttp {
    private LobbyHttp() {}

    /** Returns {status, body, error}. The body is ISO-8859-1 (one char per byte) so binary data survives. status is "0" when the request failed before a response. */
    public static String[] request(String method, String url, String[] headers, byte[] body, int timeoutMs) {
        HttpURLConnection c = null;
        try {
            c = (HttpURLConnection) new URL(url).openConnection();
            c.setConnectTimeout(timeoutMs);
            c.setReadTimeout(timeoutMs);
            c.setRequestMethod(method);
            c.setRequestProperty("User-Agent", "castle-coop/1");
            for (int i = 0; i + 1 < headers.length; i += 2) c.setRequestProperty(headers[i], headers[i + 1]);
            if (body.length > 0 || method.equals("POST")) {
                c.setDoOutput(true);
                c.setFixedLengthStreamingMode(body.length);
                try (OutputStream os = c.getOutputStream()) {
                    os.write(body);
                }
            }
            int status = c.getResponseCode();
            InputStream is = status >= 400 ? c.getErrorStream() : c.getInputStream();
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            if (is != null) {
                try (InputStream in = is) {
                    byte[] buf = new byte[8192];
                    int n;
                    while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
                }
            }
            return new String[] {Integer.toString(status), new String(out.toByteArray(), StandardCharsets.ISO_8859_1), ""};
        } catch (Exception e) {
            return new String[] {"0", "", e.toString()};
        } finally {
            if (c != null) c.disconnect();
        }
    }
}
