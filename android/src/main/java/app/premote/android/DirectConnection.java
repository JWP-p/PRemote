package app.premote.android;

import android.content.Context;
import android.net.ConnectivityManager;
import android.net.InetAddresses;
import android.net.LinkProperties;
import android.net.Network;
import android.os.SystemClock;

import java.io.IOException;
import java.net.Proxy;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.util.Comparator;
import java.util.Objects;
import java.util.concurrent.TimeUnit;
import java.util.regex.Pattern;
import okhttp3.OkHttpClient;
import okhttp3.Request;
import okhttp3.WebSocket;
import okhttp3.WebSocketListener;
import okio.ByteString;
import org.json.JSONObject;

/** Owns the embedded Tailscale node and its app-local WebSocket. */
final class DirectConnection implements AutoCloseable {
    private static final String PREFIX = "premote-tailnet:";
    private static final Pattern IPV6_SOCKET = Pattern.compile("\\[([0-9a-fA-F:]{2,39})\\]:([1-9][0-9]{0,4})");
    private static final boolean AVAILABLE;
    static {
        boolean loaded;
        try {
            System.loadLibrary("premote_tailnet");
            loaded = true;
        } catch (UnsatisfiedLinkError error) { loaded = false; }
        AVAILABLE = loaded;
    }

    private final OkHttpClient loopback = new OkHttpClient.Builder()
        .followRedirects(false).followSslRedirects(false).proxy(Proxy.NO_PROXY)
        .pingInterval(10, TimeUnit.SECONDS).build();
    private static NativeNode sharedNode;
    private NativeNode node;
    private long startedAt;
    private WebSocket socket;

    record Target(String endpoint, String address) {}

    private static final class NativeNode {
        final Target target;
        final String token;
        final long handle;
        final int port;
        final ConnectivityManager connectivity;
        int users;
        private Network route;
        private String interfaceName;
        private boolean watching;

        NativeNode(Context context, Target target, String token, long handle, int port) {
            this.target = target;
            this.token = token;
            this.handle = handle;
            this.port = port;
            connectivity = context.getSystemService(ConnectivityManager.class);
        }

        private final ConnectivityManager.NetworkCallback networkChanges = new ConnectivityManager.NetworkCallback() {
            @Override public void onLinkPropertiesChanged(Network network, LinkProperties properties) {
                synchronized (DirectConnection.class) {
                    if (sharedNode == NativeNode.this) updateRoute(network, properties.getInterfaceName());
                }
            }

            @Override public void onLost(Network network) {
                synchronized (DirectConnection.class) {
                    if (sharedNode == NativeNode.this && network.equals(route)) updateRoute(null, null);
                }
            }
        };

        private void updateRoute(Network network, String name) {
            if (Objects.equals(route, network) && Objects.equals(interfaceName, name)) return;
            route = network;
            interfaceName = name;
            updateNetworkNative(handle, name == null ? "" : name);
        }

        void watchNetwork() {
            if (connectivity == null) return;
            try {
                connectivity.registerDefaultNetworkCallback(networkChanges);
                watching = true;
            } catch (RuntimeException unavailable) {
                android.util.Log.w("PRemote", "Could not observe changes to the Android default network");
            }
        }

        void stopWatchingNetwork() {
            if (watching) connectivity.unregisterNetworkCallback(networkChanges);
        }
    }

    static String endpoint(String origin) {
        if (!origin.startsWith(PREFIX)) return null;
        int separator = origin.indexOf('@', PREFIX.length());
        String id = origin.substring(PREFIX.length(), separator < 0 ? origin.length() : separator);
        return id.matches("[0-9a-f]{64}") ? id : null;
    }

    static Target target(String origin) {
        if (!origin.startsWith(PREFIX)) return null;
        String id = endpoint(origin);
        int separator = origin.indexOf('@', PREFIX.length());
        if (id == null || separator < 0) return null;
        String address = origin.substring(separator + 1);
        var socket = IPV6_SOCKET.matcher(address);
        if (!socket.matches() || Integer.parseInt(socket.group(2)) != 47653) return null;
        try {
            byte[] ip = InetAddresses.parseNumericAddress(socket.group(1)).getAddress();
            if (ip.length != 16) return null;
            boolean tailscale = (ip[0] & 0xff) == 0xfd && ip[1] == 0x7a && ip[2] == 0x11
                && ip[3] == 0x5c && (ip[4] & 0xff) == 0xa1 && (ip[5] & 0xff) == 0xe0;
            return tailscale ? new Target(id, address) : null;
        } catch (IllegalArgumentException malformed) { return null; }
    }

    static boolean available() { return AVAILABLE; }

    private static Path stateDirectory(Context context) {
        return context.getNoBackupFilesDir().toPath().resolve("tailnet");
    }

    static void resetEnrollment(Context context) throws IOException {
        Path directory = stateDirectory(context);
        if (!Files.exists(directory, LinkOption.NOFOLLOW_LINKS)) return;
        Path[] entries;
        try (var paths = Files.walk(directory)) {
            entries = paths.sorted(Comparator.reverseOrder()).toArray(Path[]::new);
        }
        for (Path entry : entries) Files.deleteIfExists(entry);
    }

    boolean start(Context context, Target target, String token, String enrollmentKey) throws Exception {
        if (node != null) return true;
        node = acquireNode(context, target, token, enrollmentKey);
        if (node == null) return false;
        startedAt = SystemClock.elapsedRealtime();
        return true;
    }

    private static synchronized NativeNode acquireNode(Context context, Target target, String token,
                                                        String enrollmentKey) throws Exception {
        if (!AVAILABLE || target == null) return null;
        if (sharedNode == null) {
            var config = new JSONObject().put("directory", stateDirectory(context).toAbsolutePath().toString())
                .put("address", target.address()).put("peerKey", target.endpoint()).put("phoneToken", token)
                .put("localToken", token).put("authKey", enrollmentKey);
            long handle = startEmbeddedNative(config.toString());
            if (handle == 0) return null;
            int port = portNative(handle);
            if (port == 0) { stopNative(handle); return null; }
            sharedNode = new NativeNode(context, target, token, handle, port);
            sharedNode.watchNetwork();
        }
        if (!sharedNode.target.equals(target) || !sharedNode.token.equals(token)) return null;
        sharedNode.users++;
        return sharedNode;
    }

    private static synchronized void releaseNode(NativeNode current) {
        if (--current.users == 0) {
            sharedNode = null;
            current.stopWatchingNetwork();
            stopNative(current.handle);
        }
    }

    String phase() throws Exception {
        String value = node == null ? null : statusNative(node.handle);
        return value == null ? "error" : new JSONObject(value).getString("phase");
    }

    boolean isStarted() { return node != null; }

    long ageMillis() { return SystemClock.elapsedRealtime() - startedAt; }

    boolean hasSocket() { return socket != null; }

    boolean isCurrent(WebSocket link) { return socket == link; }

    void openSocket(String token, WebSocketListener listener) {
        if (node == null || socket != null) throw new IllegalStateException("Tailscale session unavailable");
        Request request = new Request.Builder().url("ws://127.0.0.1:" + node.port + "/premote")
            .header("Authorization", "Bearer " + token).build();
        socket = loopback.newWebSocket(request, listener);
    }

    boolean canSend(int maxQueuedBytes) { return socket != null && socket.queueSize() <= maxQueuedBytes; }

    boolean send(ByteString frame) { return socket != null && socket.send(frame); }

    void closeSocket() {
        WebSocket active = socket;
        socket = null;
        if (active != null) active.close(1000, null);
    }

    boolean startWirelessDebug(String authorization) {
        return node != null && startDebugNative(node.handle, authorization);
    }

    void setWirelessDebugPorts(int pair, int connect) {
        if (node != null) setDebugPortsNative(node.handle, pair, connect);
    }

    void stopWirelessDebug() {
        if (node != null) stopDebugNative(node.handle);
    }

    boolean startCellularDiagnostics(String authorization, BuiltinDiagnostics.Endpoint endpoint) {
        return node != null && startCellularNative(node.handle, authorization, endpoint.port(), endpoint.key());
    }

    void stopCellularDiagnostics() {
        if (node != null) stopCellularNative(node.handle);
    }

    @Override public void close() {
        closeSocket();
        NativeNode current = node;
        node = null;
        if (current != null) releaseNode(current);
    }

    private static native boolean startCellularNative(long handle, String authorization, int port, String key);
    private static native void updateNetworkNative(long handle, String interfaceName);
    private static native void stopCellularNative(long handle);
    private static native boolean startDebugNative(long handle, String authorization);
    private static native void setDebugPortsNative(long handle, int pair, int connect);
    private static native void stopDebugNative(long handle);
    private static native long startEmbeddedNative(String config);
    private static native int portNative(long handle);
    private static native String statusNative(long handle);
    private static native void stopNative(long handle);
}
