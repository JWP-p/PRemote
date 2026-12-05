package app.premote.android;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.database.ContentObserver;
import android.net.wifi.WifiManager;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.provider.Settings;

public final class WirelessDebugBridge extends Service {
    private static final String ADB_WIFI_ENABLED = "adb_wifi_enabled";
    private static final String STOP = "app.premote.android.STOP_WIRELESS_DEBUG";
    private static final String CHANNEL = "android-wireless-debugging";
    private static final int NOTIFICATION_ID = 207;
    private final Handler main = new Handler(Looper.getMainLooper());
    private final DirectConnection connection = new DirectConnection();
    private WifiManager.MulticastLock multicast;
    private WirelessAdbDiscovery discovery;
    private boolean observing;
    private final Runnable verify = new Runnable() {
        @Override public void run() {
            try {
                if (!enabled(WirelessDebugBridge.this) || "error".equals(connection.phase())) {
                    stopSelf();
                    return;
                }
                discovery.publish();
                main.postDelayed(this, 5_000);
            } catch (Exception failure) {
                stopSelf();
            }
        }
    };
    private final ContentObserver debugging = new ContentObserver(main) {
        @Override public void onChange(boolean selfChange) {
            if (!enabled(WirelessDebugBridge.this)) stopSelf();
        }
    };

    private static boolean enabled(Context context) {
        try { return Settings.Global.getInt(context.getContentResolver(), ADB_WIFI_ENABLED, 0) == 1; }
        catch (SecurityException failure) { return false; }
    }

    static void startIfEnabled(Context context) {
        if (!enabled(context)) return;
        try { context.startForegroundService(new Intent(context, WirelessDebugBridge.class)); }
        catch (IllegalStateException | SecurityException failure) {
            android.util.Log.w("PRemote", "Android wireless debugging service could not start");
        }
    }

    static void stop(Context context) {
        context.stopService(new Intent(context, WirelessDebugBridge.class));
    }

    @Override public IBinder onBind(Intent intent) { return null; }

    @Override public int onStartCommand(Intent intent, int flags, int startId) {
        if (intent != null && STOP.equals(intent.getAction())) {
            stopSelf();
            return START_NOT_STICKY;
        }
        if (discovery != null) return START_STICKY;
        try {
            showNotification();
            if (!enabled(this)) {
                stopSelf();
                return START_NOT_STICKY;
            }
            DeviceKeys keys = new DeviceKeys(this);
            DeviceKeys.Invitation invite = keys.load();
            if (invite == null || !connection.start(this, invite.directTarget(), invite.token(), "")
                || !connection.startWirelessDebug(keys.wirelessDebugAuthorization())) {
                stopSelf();
                return START_NOT_STICKY;
            }
            WifiManager wifi = getSystemService(WifiManager.class);
            if (wifi != null) {
                multicast = wifi.createMulticastLock("PRemote wireless debugging discovery");
                multicast.acquire();
            }
            getContentResolver().registerContentObserver(Settings.Global.getUriFor(ADB_WIFI_ENABLED), false, debugging);
            observing = true;
            discovery = new WirelessAdbDiscovery(this, main, connection::setWirelessDebugPorts);
            discovery.start();
            main.postDelayed(verify, 5_000);
            return START_STICKY;
        } catch (Exception failure) {
            android.util.Log.w("PRemote", "Android wireless debugging relay unavailable");
            stopSelf();
            return START_NOT_STICKY;
        }
    }

    private void showNotification() {
        NotificationManager notifications = getSystemService(NotificationManager.class);
        notifications.createNotificationChannel(new NotificationChannel(CHANNEL, "无线调试", NotificationManager.IMPORTANCE_LOW));
        PendingIntent stop = PendingIntent.getService(this, 0,
            new Intent(this, WirelessDebugBridge.class).setAction(STOP),
            PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE);
        Notification notice = new Notification.Builder(this, CHANNEL)
            .setSmallIcon(R.drawable.ic_shield_lock)
            .setContentTitle("PRemote 无线调试")
            .setContentText("已配对的 Mac 可通过私网发起调试")
            .setVisibility(Notification.VISIBILITY_PRIVATE)
            .setOngoing(true)
            .addAction(new Notification.Action.Builder(null, "停止", stop).build())
            .build();
        startForeground(NOTIFICATION_ID, notice, ServiceInfo.FOREGROUND_SERVICE_TYPE_CONNECTED_DEVICE);
    }

    @Override public void onDestroy() {
        main.removeCallbacks(verify);
        if (observing) getContentResolver().unregisterContentObserver(debugging);
        if (discovery != null) discovery.close();
        if (multicast != null && multicast.isHeld()) multicast.release();
        connection.stopWirelessDebug();
        connection.close();
        super.onDestroy();
    }
}
