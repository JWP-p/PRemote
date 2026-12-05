package app.premote.android;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;

public final class CellularDiagnosticsBridge extends Service {
    private static final String CHANNEL = "cellular-diagnostics";
    private static final String STOP = "app.premote.android.STOP_CELLULAR_DIAGNOSTICS";
    private static final int NOTICE = 208;
    private static final int MAX_ATTEMPTS = 12;
    private static volatile boolean embeddedRunning;
    private final Handler main = new Handler(Looper.getMainLooper());
    private final DirectConnection connection = new DirectConnection();
    private BuiltinDiagnostics.Embedded embedded;
    private BuiltinDiagnostics.Endpoint active;
    private DirectConnection.Target activeTarget;
    private int attempts;
    private final Runnable launch = this::launchRelay;

    static void startIfConfigured(Context context) {
        if (!DiagnosticsBootstrap.hasEmbeddedSetup(context) && DiagnosticsBootstrap.load(context) == null) return;
        try { context.startForegroundService(new Intent(context, CellularDiagnosticsBridge.class)); }
        catch (IllegalStateException | SecurityException failure) {
            android.util.Log.w("PRemote", "Could not start cellular diagnostics from this screen");
        }
    }

    static void stop(Context context) {
        context.stopService(new Intent(context, CellularDiagnosticsBridge.class));
    }

    static boolean embeddedRunning() { return embeddedRunning; }

    @Override public IBinder onBind(Intent intent) { return null; }

    @Override public int onStartCommand(Intent intent, int flags, int startId) {
        if (intent != null && STOP.equals(intent.getAction())) {
            DiagnosticsBootstrap.disable(this);
            stopSelf();
            return START_NOT_STICKY;
        }
        try {
            showNotification();
        } catch (IllegalStateException | SecurityException failure) {
            stopSelf();
            return START_NOT_STICKY;
        }
        main.removeCallbacks(launch);
        attempts = 0;
        launchRelay();
        return START_STICKY;
    }

    private void launchRelay() {
        try {
            DeviceKeys keys = new DeviceKeys(this);
            DeviceKeys.Invitation invite = keys.load();
            DirectConnection.Target target = invite == null ? null : invite.directTarget();
            if (target == null) { stopSelf(); return; }
            boolean appOwned = DiagnosticsBootstrap.hasEmbeddedSetup(this);
            BuiltinDiagnostics.Endpoint endpoint;
            if (appOwned) {
                if (!DiagnosticsBootstrap.permitsEmbedded(this, target.endpoint())) { stopSelf(); return; }
                if (embedded == null) embedded = new BuiltinDiagnostics.Embedded(getApplicationContext());
                endpoint = embedded.endpoint();
            } else {
                closeEmbedded();
                endpoint = DiagnosticsBootstrap.load(this);
                if (endpoint == null) { stopSelf(); return; }
            }
            if (endpoint.equals(active) && target.equals(activeTarget)) return;
            closeRelay();
            if (connection.start(this, target, invite.token(), "")
                && connection.startCellularDiagnostics(keys.wirelessDebugAuthorization(), endpoint)) {
                active = endpoint;
                activeTarget = target;
                embeddedRunning = appOwned;
                return;
            }
            if (++attempts < MAX_ATTEMPTS) {
                main.postDelayed(launch, 400);
                return;
            }
        } catch (Exception invalidSetup) {
            android.util.Log.w("PRemote", "Cellular diagnostics are unavailable");
        }
        stopSelf();
    }

    private void showNotification() {
        NotificationManager manager = getSystemService(NotificationManager.class);
        manager.createNotificationChannel(new NotificationChannel(CHANNEL, "PRemote 内置诊断", NotificationManager.IMPORTANCE_LOW));
        PendingIntent disable = PendingIntent.getService(this, 0, new Intent(this, CellularDiagnosticsBridge.class).setAction(STOP),
            PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE);
        Notification notice = new Notification.Builder(this, CHANNEL)
            .setSmallIcon(R.drawable.ic_shield_lock)
            .setContentTitle("PRemote 内置诊断")
            .setContentText("已配对的 Mac 可通过私网查询应用状态和故障摘要")
            .setVisibility(Notification.VISIBILITY_PRIVATE)
            .setOngoing(true)
            .addAction(new Notification.Action.Builder(null, "停止诊断", disable).build())
            .build();
        startForeground(NOTICE, notice, ServiceInfo.FOREGROUND_SERVICE_TYPE_CONNECTED_DEVICE);
    }

    @Override public void onDestroy() {
        main.removeCallbacks(launch);
        closeRelay();
        closeEmbedded();
        super.onDestroy();
    }

    private void closeRelay() {
        embeddedRunning = false;
        connection.stopCellularDiagnostics();
        connection.close();
        active = null;
        activeTarget = null;
    }

    private void closeEmbedded() {
        if (embedded != null) {
            embedded.close();
            embedded = null;
        }
    }
}
