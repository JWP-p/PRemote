package app.premote.android;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageInstaller;
import android.content.pm.PackageManager;
import android.net.Uri;
import android.os.Build;
import android.provider.Settings;

import org.json.JSONObject;

import java.io.DataInputStream;
import java.io.EOFException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.security.MessageDigest;

public final class PhoneApkInstall extends BroadcastReceiver {
    private static final String STORE = "premote-apk-inbox";
    private static final String CHANNEL = "premote-apk-confirmation";
    private static final String TOKEN = "premote.apk.sha256";
    private static final String SESSION = "premote.apk.session";
    private static final int NOTICE = 212;
    private static final int MAX_APK = 256 * 1024 * 1024;
    private record Approval(int sessionId, PendingIntent open) {}
    private static Approval approval;

    private static SharedPreferences state(Context context) {
        return context.getSharedPreferences(STORE, Context.MODE_PRIVATE);
    }

    private static Path staged(Context context) {
        return context.getCacheDir().toPath().resolve("premote-inbox.apk");
    }

    private static String digest(byte[] data) {
        StringBuilder hex = new StringBuilder(data.length * 2);
        for (byte value : data) {
            hex.append(Character.forDigit((value >>> 4) & 15, 16));
            hex.append(Character.forDigit(value & 15, 16));
        }
        return hex.toString();
    }

    private static boolean pending(Context context, SharedPreferences store) {
        String status = store.getString("status", "");
        if (!status.equals("install_requested") && !status.equals("confirmation_required")) return false;
        var installer = context.getPackageManager().getPackageInstaller();
        if (installer.getSessionInfo(store.getInt("session", -1)) != null) return true;
        store.edit().putString("status", "install_ended").apply();
        clearApproval(context);
        return false;
    }

    static synchronized JSONObject receive(Context context, DataInputStream input, int length) throws Exception {
        if (length <= 0 || length > MAX_APK) return PhoneTools.error("invalid_apk_size");
        SharedPreferences store = state(context);
        if (pending(context, store)) return PhoneTools.error("finish_pending_install");
        Path temporary = Files.createTempFile(context.getCacheDir().toPath(), ".premote-upload-", ".apk");
        try {
            MessageDigest sha256 = MessageDigest.getInstance("SHA-256");
            try (OutputStream file = Files.newOutputStream(temporary)) {
                byte[] buffer = new byte[64 * 1024];
                for (int remaining = length; remaining > 0;) {
                    int count = input.read(buffer, 0, Math.min(buffer.length, remaining));
                    if (count < 0) throw new EOFException("APK transfer interrupted");
                    sha256.update(buffer, 0, count);
                    file.write(buffer, 0, count);
                    remaining -= count;
                }
            }
            var info = context.getPackageManager().getPackageArchiveInfo(temporary.toString(), 0);
            if (info == null) return PhoneTools.error("invalid_apk");
            String token = digest(sha256.digest());
            Files.move(temporary, staged(context), StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
            if (!store.edit().clear().putString(TOKEN, token).putString("pkg", info.packageName)
                .putString("status", "staged").commit()) return PhoneTools.error("could_not_record_apk");
            return status(context);
        } finally {
            Files.deleteIfExists(temporary);
        }
    }

    static synchronized JSONObject status(Context context) throws Exception {
        SharedPreferences store = state(context);
        pending(context, store);
        return new JSONObject().put("status", store.getString("status", "empty"))
            .put("sha256", store.getString(TOKEN, "")).put("package", store.getString("pkg", ""));
    }

    static synchronized JSONObject cancel(Context context, String token) throws Exception {
        SharedPreferences store = state(context);
        if (!token.matches("[0-9a-f]{64}") || !token.equals(store.getString(TOKEN, ""))) {
            return PhoneTools.error("apk_not_staged");
        }
        if (!pending(context, store)) return status(context);
        int id = store.getInt("session", -1);
        try {
            context.getPackageManager().getPackageInstaller().abandonSession(id);
        } catch (SecurityException | IllegalStateException failure) {
            return PhoneTools.error("could_not_cancel_install");
        }
        if (!store.edit().remove("session").putString("status", "cancelled").commit()) {
            return PhoneTools.error("could_not_record_install_session");
        }
        clearApproval(context);
        try { Files.deleteIfExists(staged(context)); } catch (Exception ignored) {}
        return status(context);
    }

    static synchronized JSONObject install(Context context, String token, boolean retry) throws Exception {
        SharedPreferences store = state(context);
        if (!token.matches("[0-9a-f]{64}") || !token.equals(store.getString(TOKEN, ""))) {
            return PhoneTools.error("apk_not_staged");
        }
        int previousSession = -1;
        if (pending(context, store)) {
            if (!"confirmation_required".equals(store.getString("status", ""))) return status(context);
            int id = store.getInt("session", -1);
            if (approval != null && approval.sessionId() == id) {
                NotificationManager notices = notifications(context);
                if (!canNotify(notices)) return PhoneTools.error("notifications_required_to_confirm_install");
                notifyConfirmation(context, notices, store);
                return status(context);
            }
            if (!retry) return status(context);
            previousSession = id;
        } else if ("installed".equals(store.getString("status", ""))) {
            return status(context);
        }
        Path file = staged(context);
        if (!Files.isRegularFile(file)) return PhoneTools.error("apk_not_staged");
        MessageDigest sha256 = MessageDigest.getInstance("SHA-256");
        try (InputStream input = Files.newInputStream(file)) {
            byte[] buffer = new byte[64 * 1024];
            for (int count; (count = input.read(buffer)) >= 0;) sha256.update(buffer, 0, count);
        }
        if (!token.equals(digest(sha256.digest()))) return PhoneTools.error("apk_changed");
        NotificationManager notices = notifications(context);
        if (!canNotify(notices)) return PhoneTools.error("notifications_required_to_confirm_install");
        PackageManager manager = context.getPackageManager();
        if (!manager.canRequestPackageInstalls()) {
            Intent settings = new Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES,
                                         Uri.parse("package:" + context.getPackageName()));
            notify(context, notices, "请允许 PRemote 发起 APK 安装", activityIntent(context, NOTICE, settings), true);
            return PhoneTools.error("allow_premote_install_source");
        }
        PackageInstaller installer = manager.getPackageInstaller();
        if (previousSession >= 0) {
            try {
                installer.abandonSession(previousSession);
            } catch (SecurityException | IllegalStateException ended) {
                return status(context);
            }
            if (!store.edit().remove("session").putString("status", "staged").commit()) {
                return PhoneTools.error("could_not_record_install_session");
            }
            clearApproval(context);
        }
        var params = new PackageInstaller.SessionParams(PackageInstaller.SessionParams.MODE_FULL_INSTALL);
        params.setSize(Files.size(file));
        params.setAppPackageName(store.getString("pkg", ""));
        if (Build.VERSION.SDK_INT >= 31) params.setRequireUserAction(PackageInstaller.SessionParams.USER_ACTION_REQUIRED);
        int id = installer.createSession(params);
        boolean committed = false;
        try (PackageInstaller.Session session = installer.openSession(id);
             InputStream input = Files.newInputStream(file)) {
            try (OutputStream output = session.openWrite("base.apk", 0, Files.size(file))) {
                byte[] buffer = new byte[64 * 1024];
                for (int count; (count = input.read(buffer)) >= 0;) output.write(buffer, 0, count);
                session.fsync(output);
            }
            if (!store.edit().putInt("session", id).putString("status", "install_requested").commit()) {
                return PhoneTools.error("could_not_record_install_session");
            }
            Intent callback = new Intent(context, PhoneApkInstall.class).putExtra(TOKEN, token).putExtra(SESSION, id);
            var target = PendingIntent.getBroadcast(context, id, callback,
                          PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_MUTABLE);
            session.commit(target.getIntentSender());
            committed = true;
        } finally {
            if (!committed) {
                installer.abandonSession(id);
                store.edit().putString("status", "install_failed").apply();
            }
        }
        JSONObject output = status(context);
        return output;
    }

    @Override public void onReceive(Context context, Intent intent) {
        synchronized (PhoneApkInstall.class) {
            SharedPreferences store = state(context);
            String token = intent.getStringExtra(TOKEN);
            int id = intent.getIntExtra(SESSION, -1);
            if (token == null || !token.equals(store.getString(TOKEN, ""))
                || id != store.getInt("session", -2)) return;
            int status = intent.getIntExtra(PackageInstaller.EXTRA_STATUS, PackageInstaller.STATUS_FAILURE);
            if (status == PackageInstaller.STATUS_PENDING_USER_ACTION) {
                @SuppressWarnings("deprecation")
                Intent action = intent.getParcelableExtra(Intent.EXTRA_INTENT);
                if (action != null) {
                    approval = new Approval(id, activityIntent(context, id, action));
                    store.edit().putString("status", "confirmation_required").apply();
                    NotificationManager notices = notifications(context);
                    if (canNotify(notices)) notifyConfirmation(context, notices, store);
                }
            } else {
                String result = status == PackageInstaller.STATUS_SUCCESS ? "installed"
                    : status == PackageInstaller.STATUS_FAILURE_ABORTED ? "cancelled" : "install_failed";
                store.edit().putString("status", result).apply();
                clearApproval(context);
                if (status == PackageInstaller.STATUS_SUCCESS) {
                    try { Files.deleteIfExists(staged(context)); } catch (Exception ignored) {}
                }
            }
        }
    }

    private static NotificationManager notifications(Context context) {
        NotificationManager manager = context.getSystemService(NotificationManager.class);
        manager.createNotificationChannel(new NotificationChannel(CHANNEL, "PRemote APK 安装确认",
                                                                    NotificationManager.IMPORTANCE_HIGH));
        return manager;
    }

    private static boolean canNotify(NotificationManager manager) {
        NotificationChannel channel = manager.getNotificationChannel(CHANNEL);
        return manager.areNotificationsEnabled() && channel != null
            && channel.getImportance() != NotificationManager.IMPORTANCE_NONE;
    }

    private static PendingIntent activityIntent(Context context, int request, Intent action) {
        Intent activity = new Intent(action).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        return PendingIntent.getActivity(context, request, activity,
                                         PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE);
    }

    private static void notifyConfirmation(Context context, NotificationManager manager, SharedPreferences store) {
        notify(context, manager, "确认安装 " + store.getString("pkg", "APK"), approval.open(), false);
    }

    private static void notify(Context context, NotificationManager manager, String title,
                               PendingIntent open, boolean autoCancel) {
        manager.notify(NOTICE, new Notification.Builder(context, CHANNEL)
            .setSmallIcon(R.drawable.ic_shield_lock).setContentTitle(title)
            .setContentText("点此打开 Android 安装确认").setContentIntent(open)
            .setAutoCancel(autoCancel).setVisibility(Notification.VISIBILITY_PRIVATE).build());
    }

    private static void clearApproval(Context context) {
        approval = null;
        context.getSystemService(NotificationManager.class).cancel(NOTICE);
    }
}
