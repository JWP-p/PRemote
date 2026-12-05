package app.premote.android;

import android.content.Context;
import android.net.ConnectivityManager;
import android.net.LinkProperties;
import android.net.Network;
import android.net.NetworkCapabilities;
import android.net.nsd.NsdManager;
import android.net.nsd.NsdServiceInfo;
import android.os.Handler;

import java.net.InetAddress;
import java.util.ArrayDeque;
import java.util.HashMap;
import java.util.Map;

final class WirelessAdbDiscovery implements AutoCloseable {
    private static final String PAIR = "_adb-tls-pairing._tcp.";
    private static final String CONNECT = "_adb-tls-connect._tcp.";

    interface Listener {
        void portsChanged(int pair, int connect);
    }

    private record Service(String type, String name) {}
    private record Resolved(InetAddress address, int port) {}

    private final NsdManager nsd;
    private final ConnectivityManager connectivity;
    private final Handler main;
    private final Listener listener;
    private final Probe pairProbe = new Probe(PAIR);
    private final Probe connectProbe = new Probe(CONNECT);
    private final ArrayDeque<Service> queue = new ArrayDeque<>();
    private final Map<Service, NsdServiceInfo> found = new HashMap<>();
    private final Map<Service, Resolved> resolved = new HashMap<>();
    private boolean closed;
    private boolean resolving;

    WirelessAdbDiscovery(Context context, Handler main, Listener listener) {
        nsd = context.getSystemService(NsdManager.class);
        connectivity = context.getSystemService(ConnectivityManager.class);
        this.main = main;
        this.listener = listener;
    }

    void start() {
        if (nsd == null) return;
        pairProbe.start();
        connectProbe.start();
    }

    private void add(Service key, NsdServiceInfo info) {
        if (closed || key.name() == null || !key.name().startsWith("adb-") || found.size() >= 64 || found.containsKey(key)) return;
        found.put(key, info);
        queue.add(key);
        resolveNext();
    }

    @SuppressWarnings("deprecation")
    private void resolveNext() {
        if (closed || resolving) return;
        while (!queue.isEmpty()) {
            Service key = queue.removeFirst();
            NsdServiceInfo candidate = found.get(key);
            if (candidate == null) continue;
            resolving = true;
            try {
                nsd.resolveService(candidate, new NsdManager.ResolveListener() {
                    @Override public void onResolveFailed(NsdServiceInfo info, int error) {
                        main.post(() -> finish(key, candidate, null));
                    }
                    @Override public void onServiceResolved(NsdServiceInfo info) {
                        main.post(() -> finish(key, candidate, info));
                    }
                });
                return;
            } catch (IllegalArgumentException | IllegalStateException | SecurityException failure) {
                resolving = false;
                found.remove(key);
            }
        }
    }

    @SuppressWarnings("deprecation")
    private void finish(Service key, NsdServiceInfo candidate, NsdServiceInfo info) {
        if (closed) return;
        resolving = false;
        if (found.get(key) == candidate) {
            if (info == null) {
                found.remove(key);
            } else if (info.getPort() > 1023 && info.getPort() != 5555 && info.getHost() != null) {
                resolved.put(key, new Resolved(info.getHost(), info.getPort()));
            }
        }
        publish();
        resolveNext();
    }

    void publish() {
        if (!closed) listener.portsChanged(port(PAIR), port(CONNECT));
    }

    private int port(String type) {
        int port = 0;
        for (Map.Entry<Service, Resolved> entry : resolved.entrySet()) {
            Resolved candidate = entry.getValue();
            if (!type.equals(entry.getKey().type()) || !isOwnWiFi(candidate.address())) continue;
            if (port != 0 && port != candidate.port()) return 0;
            port = candidate.port();
        }
        return port;
    }

    private boolean isOwnWiFi(InetAddress address) {
        if (connectivity == null) return false;
        for (Network network : connectivity.getAllNetworks()) {
            NetworkCapabilities capabilities = connectivity.getNetworkCapabilities(network);
            if (capabilities == null || !capabilities.hasTransport(NetworkCapabilities.TRANSPORT_WIFI)) continue;
            LinkProperties link = connectivity.getLinkProperties(network);
            if (link != null && link.getLinkAddresses().stream().anyMatch(local -> local.getAddress().equals(address))) {
                return true;
            }
        }
        return false;
    }

    @Override public void close() {
        closed = true;
        if (nsd != null) {
            pairProbe.stop();
            connectProbe.stop();
        }
        found.clear();
        resolved.clear();
        queue.clear();
    }

    private final class Probe implements NsdManager.DiscoveryListener {
        private final String type;
        private boolean registered;

        Probe(String type) {
            this.type = type;
        }

        void start() {
            try {
                nsd.discoverServices(type, NsdManager.PROTOCOL_DNS_SD, this);
                registered = true;
            } catch (IllegalArgumentException | IllegalStateException | SecurityException failure) {
                registered = false;
            }
        }

        void stop() {
            if (!registered) return;
            registered = false;
            try { nsd.stopServiceDiscovery(this); }
            catch (IllegalArgumentException | IllegalStateException | SecurityException ignored) {}
        }

        @Override public void onDiscoveryStarted(String serviceType) {}
        @Override public void onDiscoveryStopped(String serviceType) {}
        @Override public void onStartDiscoveryFailed(String serviceType, int error) { main.post(this::stop); }
        @Override public void onStopDiscoveryFailed(String serviceType, int error) {}
        @Override public void onServiceFound(NsdServiceInfo info) {
            main.post(() -> add(new Service(type, info.getServiceName()), info));
        }
        @Override public void onServiceLost(NsdServiceInfo info) {
            main.post(() -> {
                Service key = new Service(type, info.getServiceName());
                found.remove(key);
                resolved.remove(key);
                queue.remove(key);
                publish();
            });
        }
    }
}
