package app.premote.android;

import android.content.ContentProvider;
import android.content.ContentValues;
import android.content.Context;
import android.content.SharedPreferences;
import android.database.Cursor;
import android.net.Uri;
import android.os.Binder;
import android.os.Bundle;
import android.provider.Settings;
import android.util.Base64;

import java.security.SecureRandom;

/** Only the authorized Android shell can enable diagnostics for the paired computer. */
public final class DiagnosticsBootstrap extends ContentProvider {
    private static final String STORE = "premote-cellular";
    private static final String EMBEDDED_HOST = "embeddedHost";
    private static final SecureRandom RANDOM = new SecureRandom();

    static SharedPreferences settings(Context context) {
        return context.getSharedPreferences(STORE, Context.MODE_PRIVATE);
    }

    private static int bootCount(Context context) {
        try { return Settings.Global.getInt(context.getContentResolver(), Settings.Global.BOOT_COUNT, -1); }
        catch (SecurityException inaccessible) { return -1; }
    }

    static BuiltinDiagnostics.Endpoint load(Context context) {
        SharedPreferences state = settings(context);
        int boot = bootCount(context), port = state.getInt("port", 0);
        String key = state.getString("key", null);
        if (boot < 0 || state.getInt("boot", -1) != boot || key == null || !BuiltinDiagnostics.validPort(port)) return null;
        return new BuiltinDiagnostics.Endpoint(port, key);
    }

    static boolean hasEmbeddedSetup(Context context) {
        return settings(context).contains(EMBEDDED_HOST);
    }

    static boolean permitsEmbedded(Context context, String host) {
        return host.equals(settings(context).getString(EMBEDDED_HOST, null));
    }

    static void disable(Context context) {
        BuiltinDiagnostics.Endpoint endpoint = load(context);
        settings(context).edit().clear().commit();
        stopLegacy(endpoint);
    }

    private static void stopLegacy(BuiltinDiagnostics.Endpoint endpoint) {
        if (endpoint != null) new Thread(() -> {
            try { BuiltinDiagnostics.request(endpoint, BuiltinDiagnostics.STOP); }
            catch (Exception ignored) {}
        }, "PRemote stop diagnostics").start();
    }

    @Override public boolean onCreate() { return true; }

    @Override public synchronized Bundle call(String method, String id, Bundle options) {
        if (Binder.getCallingUid() != BuiltinDiagnostics.SHELL_UID) throw new SecurityException();
        Context context = getContext();
        if (context == null) throw new IllegalStateException();
        Bundle answer = new Bundle();
        if ("stop".equals(method)) {
            disable(context);
            CellularDiagnosticsBridge.stop(context);
            answer.putBoolean("stopped", true);
            return answer;
        }
        SharedPreferences state = settings(context);
        if ("enable".equals(method)) {
            String host;
            try {
                DeviceKeys.Invitation invite = new DeviceKeys(context).load();
                if (invite == null || invite.directTarget() == null) throw new IllegalStateException("Pair PRemote first");
                host = invite.directTarget().endpoint();
            } catch (Exception failure) {
                throw new IllegalStateException("PRemote has no eligible paired computer", failure);
            }
            boolean alreadyEnabled = permitsEmbedded(context, host);
            if (!alreadyEnabled) {
                BuiltinDiagnostics.Endpoint old = load(context);
                if (!state.edit().clear().putString(EMBEDDED_HOST, host).commit()) throw new IllegalStateException();
                stopLegacy(old);
            }
            answer.putBoolean("enabled", true);
            answer.putBoolean("running", alreadyEnabled && CellularDiagnosticsBridge.embeddedRunning());
            return answer;
        }
        if (id == null || !id.matches("[0-9a-f]{32}")) throw new IllegalArgumentException();
        if ("prepare".equals(method)) {
            byte[] nonce = new byte[32];
            RANDOM.nextBytes(nonce);
            String key = Base64.encodeToString(nonce, Base64.NO_WRAP);
            if (!state.edit().putString("pendingID", id).putString("pendingKey", key).commit()) throw new IllegalStateException();
            answer.putString("bootstrapKey", key);
            return answer;
        }
        if (!"activate".equals(method) || !id.equals(state.getString("pendingID", null)) || options == null) {
            throw new IllegalArgumentException();
        }
        int port = options.getInt("port"), boot = bootCount(context);
        String key = state.getString("pendingKey", null);
        if (boot < 0 || key == null || !BuiltinDiagnostics.validPort(port)) throw new IllegalStateException();
        BuiltinDiagnostics.Endpoint next = new BuiltinDiagnostics.Endpoint(port, key);
        try {
            if (!BuiltinDiagnostics.request(next, 0).getBoolean("ready")) throw new IllegalStateException();
        } catch (Exception startupFailure) {
            throw new IllegalStateException("the local PRemote diagnostic service did not authenticate");
        }
        if (hasEmbeddedSetup(context)) {
            state.edit().remove("pendingID").remove("pendingKey").commit();
            stopLegacy(next);
            answer.putBoolean("active", true);
            return answer;
        }
        BuiltinDiagnostics.Endpoint old = load(context);
        if (!state.edit().putInt("boot", boot).putInt("port", port).putString("key", key)
            .remove("pendingID").remove("pendingKey").commit()) throw new IllegalStateException();
        if (old != null && !old.equals(next)) {
            try { BuiltinDiagnostics.request(old, BuiltinDiagnostics.STOP); }
            catch (Exception ignored) {}
        }
        answer.putBoolean("active", true);
        return answer;
    }

    @Override public Cursor query(Uri uri, String[] projection, String where, String[] args, String order) {
        throw new UnsupportedOperationException();
    }
    @Override public String getType(Uri uri) { throw new UnsupportedOperationException(); }
    @Override public Uri insert(Uri uri, ContentValues values) { throw new UnsupportedOperationException(); }
    @Override public int delete(Uri uri, String where, String[] args) { throw new UnsupportedOperationException(); }
    @Override public int update(Uri uri, ContentValues values, String where, String[] args) { throw new UnsupportedOperationException(); }
}
