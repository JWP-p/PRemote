package app.premote.android;

import android.accessibilityservice.AccessibilityService;
import android.accessibilityservice.GestureDescription;
import android.app.KeyguardManager;
import android.graphics.Bitmap;
import android.graphics.Path;
import android.hardware.HardwareBuffer;
import android.os.PowerManager;
import android.os.SystemClock;
import android.util.Base64;
import android.view.Display;
import android.view.accessibility.AccessibilityEvent;
import android.view.accessibility.AccessibilityNodeInfo;

import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.util.UUID;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.TimeUnit;

public final class PhoneScreenService extends AccessibilityService {
    private static volatile PhoneScreenService running;
    private volatile Ticket ticket;
    private long windowChange;

    private record Frame(Bitmap copy, String app, long windowChange) {}
    private record Ticket(String id, int width, int height, int originalWidth, int originalHeight,
                          String app, long windowChange, long expires) {}

    static boolean available() { return running != null; }

    @Override protected void onServiceConnected() { running = this; }

    @Override public void onAccessibilityEvent(AccessibilityEvent event) { windowChange++; }

    @Override public void onInterrupt() { ticket = null; }

    @Override public void onDestroy() {
        if (running == this) running = null;
        ticket = null;
        super.onDestroy();
    }

    private String activeApp() {
        if (!getSystemService(PowerManager.class).isInteractive()
            || getSystemService(KeyguardManager.class).isKeyguardLocked()) return null;
        AccessibilityNodeInfo root = getRootInActiveWindow();
        if (root == null) return null;
        String app;
        try {
            app = root.getPackageName() == null ? "" : root.getPackageName().toString();
        } finally {
            root.recycle();
        }
        if (app.isEmpty() || app.equals("android") || app.startsWith("com.android.systemui")
            || app.startsWith("com.android.settings") || app.startsWith("com.huawei.systemmanager")
            || app.contains("packageinstaller") || app.contains("permissioncontroller")) return null;
        return app;
    }

    private void capture(CompletableFuture<Frame> result) {
        String app = activeApp();
        if (app == null) { result.complete(null); return; }
        long observedWindow = windowChange;
        takeScreenshot(Display.DEFAULT_DISPLAY, getMainExecutor(), new TakeScreenshotCallback() {
            @Override public void onSuccess(ScreenshotResult screenshot) {
                try (HardwareBuffer buffer = screenshot.getHardwareBuffer()) {
                    if (observedWindow != windowChange || !app.equals(activeApp())) {
                        result.complete(null);
                        return;
                    }
                    Bitmap hardware = Bitmap.wrapHardwareBuffer(buffer, screenshot.getColorSpace());
                    if (hardware == null) { result.complete(null); return; }
                    try {
                        Bitmap copy = hardware.copy(Bitmap.Config.ARGB_8888, false);
                        result.complete(copy == null ? null : new Frame(copy, app, observedWindow));
                    } finally {
                        hardware.recycle();
                    }
                } catch (RuntimeException failure) {
                    result.completeExceptionally(failure);
                }
            }

            @Override public void onFailure(int errorCode) { result.complete(null); }
        });
    }

    static JSONObject screenshot() throws Exception {
        PhoneScreenService service = running;
        if (service == null) return PhoneTools.error("accessibility_required");
        var result = new CompletableFuture<Frame>();
        service.getMainExecutor().execute(() -> {
            try { service.capture(result); }
            catch (RuntimeException failure) { result.completeExceptionally(failure); }
        });
        Frame frame = result.get(5, TimeUnit.SECONDS);
        if (frame == null) return PhoneTools.error("screen_unavailable");
        Bitmap bitmap = frame.copy();
        int ow = bitmap.getWidth(), oh = bitmap.getHeight();
        double scale = Math.min(1.0, 1080.0 / Math.max(ow, oh));
        int w = Math.max(1, (int)Math.round(ow * scale));
        int h = Math.max(1, (int)Math.round(oh * scale));
        Bitmap resized = bitmap;
        try {
            if (w != ow || h != oh) resized = Bitmap.createScaledBitmap(bitmap, w, h, true);
            ByteArrayOutputStream jpeg = new ByteArrayOutputStream();
            if (!resized.compress(Bitmap.CompressFormat.JPEG, 83, jpeg) || jpeg.size() > 2_900_000) {
                return PhoneTools.error("screen_unavailable");
            }
            String id = UUID.randomUUID().toString();
            service.ticket = new Ticket(id, w, h, ow, oh, frame.app(), frame.windowChange(),
                                        SystemClock.elapsedRealtime() + 30_000);
            return new JSONObject().put("jpeg", Base64.encodeToString(jpeg.toByteArray(), Base64.NO_WRAP))
                .put("width", w).put("height", h).put("ticket", id);
        } finally {
            if (resized != bitmap) resized.recycle();
            bitmap.recycle();
        }
    }

    static JSONObject tap(JSONObject request) throws Exception {
        PhoneScreenService service = running;
        if (service == null) return PhoneTools.error("accessibility_required");
        String id = request.getString("ticket");
        int x = request.getInt("x"), y = request.getInt("y");
        var result = new CompletableFuture<Boolean>();
        service.getMainExecutor().execute(() -> service.tap(id, x, y, result));
        return result.get(5, TimeUnit.SECONDS) ? new JSONObject().put("tapped", true)
            : PhoneTools.error("screen_ticket_expired_or_unavailable");
    }

    private void tap(String id, int x, int y, CompletableFuture<Boolean> result) {
        Ticket shot = ticket;
        if (shot == null || !shot.id().equals(id) || SystemClock.elapsedRealtime() > shot.expires()
            || shot.windowChange() != windowChange || !shot.app().equals(activeApp())
            || x < 0 || x >= shot.width() || y < 0 || y >= shot.height()) {
            result.complete(false);
            return;
        }
        ticket = null;
        Path path = new Path();
        path.moveTo((x + .5f) * shot.originalWidth() / shot.width(),
                    (y + .5f) * shot.originalHeight() / shot.height());
        var gesture = new GestureDescription.Builder()
            .addStroke(new GestureDescription.StrokeDescription(path, 0, 40)).build();
        if (!dispatchGesture(gesture, new GestureResultCallback() {
            @Override public void onCompleted(GestureDescription description) { result.complete(true); }
            @Override public void onCancelled(GestureDescription description) { result.complete(false); }
        }, null)) result.complete(false);
    }
}
