package app.premote.android;

import android.Manifest;
import android.content.Context;
import android.content.pm.PackageManager;
import android.os.Build;
import android.os.Process;
import android.os.SystemClock;
import android.provider.Settings;
import android.util.Base64;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.BufferedReader;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.IOException;
import java.io.InputStreamReader;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.net.SocketTimeoutException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.security.MessageDigest;
import java.security.SecureRandom;
import java.util.ArrayList;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Set;
import java.util.concurrent.TimeUnit;
import java.util.regex.Matcher;
import java.util.regex.Pattern;
import javax.crypto.Mac;
import javax.crypto.spec.SecretKeySpec;

/** Authenticated loopback diagnostics for the paired computer. */
public final class BuiltinDiagnostics {
    static final int SHELL_UID = 2000;
    static final int STOP = 250;
    private static final int MAX_REPLY = 8192;
    private static final String[] APPS = {
        "", "app.premote.android", "com.google.android.gms", "com.android.vending",
        "com.google.android.youtube", "com.twitter.android", "com.openai.chatgpt", "com.google.android.gsf"
    };
    private static final String[] MARKERS = {
        "SERVICE_VERSION_UPDATE_REQUIRED", "SERVICE_INVALID", "SIGN_IN_FAILED", "API_NOT_CONNECTED",
        "INTERACT_ACROSS_USERS", "MANAGE_USERS", "CREATE_USERS", "Permission Denial",
        "SocketTimeoutException", "SSLHandshakeException", "UnknownHostException",
        "SecurityException", "ActivityNotFoundException", "FATAL EXCEPTION"
    };
    private static final SecureRandom RANDOM = new SecureRandom();
    private static final Pattern CRASH_PROCESS = Pattern.compile("Process: ([A-Za-z0-9._:]+), PID:");
    private static final Pattern VERSION = Pattern.compile("versionCode:(\\d+)");

    record Endpoint(int port, String key) {}

    static final class Embedded implements AutoCloseable {
        private final ServerSocket listener;
        private final Endpoint endpoint;

        Embedded(Context context) throws IOException {
            byte[] secret = new byte[32];
            RANDOM.nextBytes(secret);
            listener = new ServerSocket();
            try {
                listener.bind(new InetSocketAddress(host(), 0), 4);
            } catch (IOException failure) {
                listener.close();
                throw failure;
            }
            endpoint = new Endpoint(listener.getLocalPort(), Base64.encodeToString(secret, Base64.NO_WRAP));
            Thread worker = new Thread(() -> listen(context, secret), "PRemote local diagnostics");
            worker.setDaemon(true);
            worker.start();
        }

        Endpoint endpoint() { return endpoint; }

        private void listen(Context context, byte[] secret) {
            while (!listener.isClosed()) {
                try (Socket client = listener.accept()) {
                    serve(client, secret, context);
                } catch (IOException ignored) {
                    // Socket errors and malformed requests are confined to one client.
                } catch (Exception ignored) {
                    // A client cannot stop the service by sending an invalid request.
                }
            }
        }

        @Override public void close() {
            try { listener.close(); } catch (IOException ignored) {}
        }
    }

    public static void main(String[] args) throws Exception {
        if (Process.myUid() != SHELL_UID || args.length != 1 || !args[0].matches("[0-9a-f]{32}")) {
            throw new SecurityException("PRemote diagnostics must be started from its USB setup");
        }
        Path directory = Paths.get("/data/local/tmp", "premote-cellular." + args[0]);
        Path keyFile = directory.resolve("key");
        byte[] key;
        try {
            key = key(new String(Files.readAllBytes(keyFile), StandardCharsets.US_ASCII).trim());
        } finally {
            Files.deleteIfExists(keyFile);
        }
        try (ServerSocket server = new ServerSocket()) {
            server.bind(new InetSocketAddress(host(), 0), 4);
            Files.write(directory.resolve("ready"),
                        Integer.toString(server.getLocalPort()).getBytes(StandardCharsets.US_ASCII));
            server.setSoTimeout(2_000);
            long activationDeadline = SystemClock.elapsedRealtime() + 25_000;
            boolean activated = false;
            while (activated || SystemClock.elapsedRealtime() < activationDeadline) {
                try (Socket socket = server.accept()) {
                    int result = serve(socket, key, null);
                    if (result == STOP) return;
                    activated |= result == 1;
                } catch (SocketTimeoutException ignored) {
                    // Recheck the activation deadline.
                } catch (Exception localClientFailure) {
                    // An incomplete or unauthenticated local request does not stop the service.
                }
            }
        }
    }

    private static int serve(Socket socket, byte[] key, Context context) throws Exception {
        socket.setSoTimeout(850);
        DataInputStream in = new DataInputStream(socket.getInputStream());
        DataOutputStream out = new DataOutputStream(socket.getOutputStream());
        byte[] client = new byte[32], server = new byte[32], proof = new byte[32];
        in.readFully(client);
        RANDOM.nextBytes(server);
        out.write(server);
        out.write(mac(key, "server", client, server));
        out.flush();
        in.readFully(proof);
        if (!MessageDigest.isEqual(proof, mac(key, "client", client, server))) return 0;
        int operation = in.readUnsignedByte();
        int target = in.readUnsignedByte();
        JSONObject data;
        try {
            data = context != null && target == 0 && operation >= PhoneTools.SCREEN && operation <= PhoneTools.APK_STATUS
                ? PhoneTools.handle(context, operation, in, socket) : query(operation, target, context);
        } catch (Exception failure) {
            data = new JSONObject().put("error", "diagnostic unavailable");
        }
        byte[] body = data.toString().getBytes(StandardCharsets.UTF_8);
        int limit = operation == PhoneTools.SCREEN ? 4 * 1024 * 1024 : MAX_REPLY;
        if (body.length > limit) throw new IOException("diagnostic too large");
        out.writeInt(body.length);
        out.write(body);
        out.flush();
        return operation == STOP && target == 0 ? STOP : 1;
    }

    static JSONObject request(Endpoint endpoint, int operation) throws Exception {
        byte[] key = key(endpoint.key());
        try (Socket socket = new Socket()) {
            socket.connect(new InetSocketAddress(host(), endpoint.port()), 350);
            socket.setSoTimeout(750);
            DataInputStream in = new DataInputStream(socket.getInputStream());
            DataOutputStream out = new DataOutputStream(socket.getOutputStream());
            byte[] client = new byte[32], server = new byte[32], proof = new byte[32];
            RANDOM.nextBytes(client);
            out.write(client);
            out.flush();
            in.readFully(server);
            in.readFully(proof);
            if (!MessageDigest.isEqual(proof, mac(key, "server", client, server))) throw new SecurityException();
            out.write(mac(key, "client", client, server));
            out.writeByte(operation);
            out.writeByte(0);
            out.flush();
            int length = in.readInt();
            if (length < 1 || length > MAX_REPLY) throw new IOException("invalid diagnostic size");
            byte[] body = new byte[length];
            in.readFully(body);
            return new JSONObject(new String(body, StandardCharsets.UTF_8));
        }
    }

    static boolean validPort(int port) { return port > 1023 && port <= 65535 && port != 5555; }

    private static InetAddress host() throws IOException {
        return InetAddress.getByAddress(new byte[]{127, 0, 0, 1});
    }

    private static byte[] key(String encoded) {
        byte[] raw = Base64.decode(encoded, Base64.NO_WRAP);
        if (raw.length != 32) throw new SecurityException("invalid PRemote diagnostic key");
        return raw;
    }

    private static byte[] mac(byte[] key, String role, byte[] client, byte[] server) throws Exception {
        Mac mac = Mac.getInstance("HmacSHA256");
        mac.init(new SecretKeySpec(key, "HmacSHA256"));
        mac.update(("premote-cellular-v1/" + role).getBytes(StandardCharsets.US_ASCII));
        mac.update(client);
        return mac.doFinal(server);
    }

    private static JSONObject query(int operation, int target, Context context) throws Exception {
        if (target == 0) {
            return switch (operation) {
                case 0 -> new JSONObject().put("ready", true);
                case 1 -> new JSONObject().put("model", Build.MODEL).put("androidApi", Build.VERSION.SDK_INT)
                    .put("service", "premote-embedded")
                    .put("access", context == null ? "adb-shell-readonly" : "app-readonly")
                    .put("crashSummariesAvailable", context == null || canReadLogs(context))
                    .put("bootCount", context == null ? -1 : Settings.Global.getInt(context.getContentResolver(), Settings.Global.BOOT_COUNT, -1))
                    .put("screenAvailable", context != null && PhoneScreenService.available());
                case STOP -> new JSONObject().put("stopped", true);
                default -> throw new SecurityException();
            };
        }
        if (target < 1 || target >= APPS.length) throw new SecurityException();
        return switch (operation) {
            case 2 -> application(APPS[target], context);
            case 3 -> faults(APPS[target], context);
            default -> throw new SecurityException();
        };
    }

    @SuppressWarnings("deprecation")
    private static JSONObject application(String pkg, Context context) throws Exception {
        JSONObject state = new JSONObject().put("package", pkg).put("installed", false);
        if (context != null) {
            try {
                var info = context.getPackageManager().getPackageInfo(pkg, 0);
                state.put("installed", true).put("versionCode", info.getLongVersionCode());
            } catch (PackageManager.NameNotFoundException ignored) {}
            return state;
        }
        String exact = "package:" + pkg;
        for (String row : collect("/system/bin/cmd", "package", "list", "packages",
                                  "--user", "0", "--show-versioncode", pkg)) {
            if (!row.equals(exact) && !row.startsWith(exact + " ")) continue;
            state.put("installed", true);
            Matcher version = VERSION.matcher(row);
            if (version.find()) state.put("versionCode", Long.parseLong(version.group(1)));
            break;
        }
        return state;
    }

    private static boolean canReadLogs(Context context) {
        return context.checkSelfPermission(Manifest.permission.READ_LOGS) == PackageManager.PERMISSION_GRANTED;
    }

    private static JSONObject faults(String pkg, Context context) throws Exception {
        if (context != null && !canReadLogs(context)) {
            return new JSONObject().put("package", pkg).put("available", false).put("reason", "read_logs_required");
        }
        Set<String> markers = new LinkedHashSet<>();
        boolean selected = false;
        int crashes = 0;
        for (String line : collect("/system/bin/logcat", "-b", "crash", "-d", "-t", "220", "-v", "brief")) {
            Matcher m = CRASH_PROCESS.matcher(line);
            if (m.find()) {
                String process = m.group(1);
                selected = process.equals(pkg) || process.startsWith(pkg + ":");
                if (selected) crashes++;
            }
            if (selected) mark(line, markers);
        }
        List<String> pids = context == null ? collect("/system/bin/pidof", pkg) : List.of();
        if (!pids.isEmpty()) {
            String pid = pids.get(0).trim().split(" +")[0];
            if (pid.matches("[1-9][0-9]{0,8}")) {
                for (String line : collect("/system/bin/logcat", "-d", "-t", "180", "--pid=" + pid, "-v", "brief")) {
                    mark(line, markers);
                }
            }
        }
        return new JSONObject().put("package", pkg).put("available", true).put("recentCrashRecords", crashes)
            .put("faultMarkers", new JSONArray(markers));
    }

    private static void mark(String line, Set<String> marks) {
        for (String marker : MARKERS) if (line.contains(marker)) marks.add(marker);
    }

    private static List<String> collect(String... arguments) throws Exception {
        java.lang.Process process = new ProcessBuilder(arguments).redirectErrorStream(true).start();
        List<String> rows = new ArrayList<>();
        Thread reader = new Thread(() -> {
            try (BufferedReader in = new BufferedReader(new InputStreamReader(process.getInputStream(), StandardCharsets.UTF_8))) {
                String line;
                while ((line = in.readLine()) != null && rows.size() < 256) {
                    rows.add(line.length() > 4096 ? line.substring(0, 4096) : line);
                }
            } catch (IOException ignored) {}
        });
        reader.setDaemon(true);
        reader.start();
        try {
            if (!process.waitFor(900, TimeUnit.MILLISECONDS)) throw new IOException("diagnostic timed out");
            reader.join(300);
            if (reader.isAlive()) throw new IOException("diagnostic output timed out");
            return rows;
        } finally {
            process.destroyForcibly();
        }
    }
}
