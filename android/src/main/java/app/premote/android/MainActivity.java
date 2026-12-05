package app.premote.android;

import android.Manifest;
import android.app.Activity;
import android.app.AlertDialog;
import android.app.Dialog;
import android.app.KeyguardManager;
import android.content.ClipboardManager;
import android.content.ClipData;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.ActivityInfo;
import android.content.pm.PackageManager;
import android.content.res.Configuration;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Color;
import android.graphics.Insets;
import android.graphics.Matrix;
import android.graphics.Rect;
import android.graphics.SurfaceTexture;
import android.graphics.Typeface;
import android.graphics.drawable.ColorDrawable;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.hardware.biometrics.BiometricManager;
import android.hardware.biometrics.BiometricPrompt;
import android.net.ConnectivityManager;
import android.net.Network;
import android.os.Bundle;
import android.os.CancellationSignal;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.view.Choreographer;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.Surface;
import android.view.TextureView;
import android.view.View;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.view.animation.DecelerateInterpolator;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputConnection;
import android.view.inputmethod.InputConnectionWrapper;
import android.view.inputmethod.InputMethodManager;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import com.google.zxing.BinaryBitmap;
import com.google.zxing.RGBLuminanceSource;
import com.google.zxing.common.HybridBinarizer;
import com.google.zxing.qrcode.QRCodeReader;
import java.io.InputStream;
import java.util.UUID;
import okhttp3.Response;
import okhttp3.WebSocket;
import okhttp3.WebSocketListener;
import okio.ByteString;
import org.json.JSONObject;

public final class MainActivity extends Activity implements TextureView.SurfaceTextureListener, RemoteTouch.Listener {
    private static final int PHOTO = 2, CAMERA = 3, REQUEST_CAMERA = 4;
    private static final int STAGE_BACKGROUND = 0xFF0C0D10;
    private static final long PRIVATE_NETWORK_GRACE_MS = 1_800_000;
    private static final long QUICK_START_MS = 6_000;
    private static final long QUICK_POLL_MS = 150;

    private final Handler main = new Handler(Looper.getMainLooper());
    private final DirectConnection tailnet = new DirectConnection();
    private final Video video = new Video();
    private DeviceKeys device;
    private DeviceKeys.Invitation invite;
    private DeviceKeys.Channel channel;
    private ConnectivityManager connectivity;
    private Network activeNetwork;
    private boolean foreground, authorizedLocally, paired, connected, idle, keyboard, firstFrame;
    private boolean suppressReconnect, imeShown;
    private boolean routeUpdatePending;
    private CancellationSignal verification;
    private Surface videoSurface;
    private Video.Frame shown;
    private String session, confirmationCode, tapRequest;
    private String lastStatusText = "";
    private String hostPlatform = "computer";
    private long lastRecovery;
    private long unlockAuthorizationUntil;
    private long privateNetworkKeepUntil;
    private long connectionRequestedAt;
    private int fullWidth, fullHeight, keyboardBottom;
    private int sentWidth, sentHeight;
    private boolean sentKeyboard;
    private boolean landscape, changingOrientation, openOnLayout;

    private FrameLayout root, stage, gearContainer;
    private ScrollView welcomeScroll;
    private LinearLayout welcome, noticePill;
    private View noticeDot;
    private TextView welcomeStatus, noticeText;
    private TextureView surface;
    private RemoteTouch touch;
    private FrameLayout gear, sidebar;
    private LinearLayout retry;
    private Editor editor;
    private Insets safe = Insets.NONE;
    private SharedPreferences preferences;
    private boolean gearRight;
    private float gearPosition;

    private final Runnable dismissNotice = () -> fadeOut(noticePill);
    private final Runnable reconnect = this::connect;
    private final Runnable closeBackgroundNetwork = () -> {
        if (!foreground) {
            tailnet.close();
            privateNetworkKeepUntil = 0;
        }
    };
    private final Runnable viewportChanged = this::viewport;
    private final Runnable firstFrameTimeout = () -> {
        if (connected && shown == null && !idle) {
            showNotice("画面加载超时", false);
            retry.setVisibility(View.VISIBLE);
        }
    };
    private final Runnable authTimeout = () -> {
        if (foreground && tailnet.hasSocket() && !connected && confirmationCode == null) {
            disconnect("还在等待直连，正在重试…", false);
            retryConnection(2500);
        }
    };

    private final ConnectivityManager.NetworkCallback networkChanges = new ConnectivityManager.NetworkCallback() {
        @Override public void onAvailable(Network network) {
            main.post(() -> {
                if (!foreground || connectivity == null || !network.equals(connectivity.getActiveNetwork())) return;
                boolean changed = !network.equals(activeNetwork);
                activeNetwork = network;
                if (!changed || suppressReconnect) return;
                if (authorizedLocally) {
                    disconnect("网络已切换，正在恢复直连…", false);
                    tailnet.close();
                    connectionRequestedAt = SystemClock.elapsedRealtime();
                    connect();
                } else {
                    tailnet.close();
                    preparePairedNetwork();
                }
            });
        }
    };

    // Apple Hardware Titanium Minimalism Palette
    static final class Palette {
        final boolean dark;
        final int canvasTop, canvasBottom;
        final int cardFill, cardStroke, sheetFill, divider;
        final int secondaryFill, secondaryStroke;
        final int textPrimary, textSecondary, textTertiary;
        final int accent, accentSoft, emerald, emeraldSoft, amber, coral, coralSoft;

        Palette(boolean dark) {
            this.dark = dark;
            if (dark) {
                canvasTop = 0xFF0E1014;
                canvasBottom = 0xFF171A22;
                cardFill = 0xEB1B1F27;
                cardStroke = 0x29FFFFFF;
                sheetFill = 0xFA171A21;
                divider = 0x1AFFFFFF;
                secondaryFill = 0x16FFFFFF;
                secondaryStroke = 0x24FFFFFF;
                textPrimary = 0xFFF5F6F8;
                textSecondary = 0xFF9CA3B2;
                textTertiary = 0xFF6B7282;
                accent = 0xFF0A84FF;
                accentSoft = 0x260A84FF;
                emerald = 0xFF30D158;
                emeraldSoft = 0x2430D158;
                amber = 0xFFFF9F0A;
                coral = 0xFFFF453A;
                coralSoft = 0x24FF453A;
            } else {
                canvasTop = 0xFFF5F6FA;
                canvasBottom = 0xFFE8EBF2;
                cardFill = 0xF7FFFFFF;
                cardStroke = 0x1418202C;
                sheetFill = 0xFAF4F5F8;
                divider = 0x1218202C;
                secondaryFill = 0xFFFFFFFF;
                secondaryStroke = 0x1C18202C;
                textPrimary = 0xFF111318;
                textSecondary = 0xFF5E6472;
                textTertiary = 0xFF8C92A0;
                accent = 0xFF007AFF;
                accentSoft = 0x16007AFF;
                emerald = 0xFF28CD41;
                emeraldSoft = 0x1828CD41;
                amber = 0xFFE68A00;
                coral = 0xFFFF3B30;
                coralSoft = 0x16FF3B30;
            }
        }
    }

    private boolean isDarkMode() {
        return (getResources().getConfiguration().uiMode & Configuration.UI_MODE_NIGHT_MASK) == Configuration.UI_MODE_NIGHT_YES;
    }

    Palette palette() {
        return new Palette(isDarkMode());
    }

    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_SECURE);
        getWindow().setDecorFitsSystemWindows(false);
        WindowManager.LayoutParams attributes = getWindow().getAttributes();
        attributes.layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
        getWindow().setAttributes(attributes);
        getWindow().setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_ADJUST_RESIZE);
        preferences = getSharedPreferences("appearance", MODE_PRIVATE);
        hostPlatform = preferences.getString("host-platform", "computer");
        gearRight = preferences.getBoolean("right", true);
        gearPosition = preferences.getFloat("height", .035f);
        landscape = preferences.getBoolean("landscape", false);
        applyOrientation();
        setupViews();
        try {
            device = new DeviceKeys(this);
            invite = device.load();
            paired = invite != null;
        } catch (Exception failure) {
            lastStatusText = "暂时无法读取本机加密凭据";
        }
        panels();
    }

    @Override public void onConfigurationChanged(Configuration newConfig) {
        super.onConfigurationChanged(newConfig);
        root.requestApplyInsets();
        panels();
    }

    private void applyOrientation() {
        setRequestedOrientation(landscape ? ActivityInfo.SCREEN_ORIENTATION_LANDSCAPE
                                          : ActivityInfo.SCREEN_ORIENTATION_PORTRAIT);
    }

    private boolean matchesOrientation(int width, int height) {
        return width >= 150 && height >= 150 && (landscape ? width > height : height >= width);
    }

    void changeOrientation(boolean horizontal) {
        if (landscape == horizontal) return;
        landscape = horizontal;
        preferences.edit().putBoolean("landscape", horizontal).apply();
        hideKeyboard();
        tapRequest = null;
        changingOrientation = connected;
        openOnLayout = connected && session == null;
        sentWidth = sentHeight = 0;
        touch.layout(null, false);
        if (connected) showNotice("正在调整窗口方向…", false);
        applyOrientation();
    }

    private void updateSystemBars() {
        WindowInsetsController controller = getWindow().getInsetsController();
        if (controller == null) return;
        boolean lightBars = !connected && !isDarkMode();
        int mask = WindowInsetsController.APPEARANCE_LIGHT_STATUS_BARS | WindowInsetsController.APPEARANCE_LIGHT_NAVIGATION_BARS;
        controller.setSystemBarsAppearance(lightBars ? mask : 0, mask);
    }

    private void setupViews() {
        root = new FrameLayout(this);
        root.setBackgroundColor(STAGE_BACKGROUND);
        setContentView(root);

        stage = new FrameLayout(this);
        stage.setBackgroundColor(STAGE_BACKGROUND);
        root.addView(stage, new FrameLayout.LayoutParams(-1, -1));

        surface = new TextureView(this);
        surface.setSurfaceTextureListener(this);
        surface.setAlpha(0);
        stage.addView(surface, new FrameLayout.LayoutParams(-1, -1));

        touch = new RemoteTouch(this, this);
        stage.addView(touch, new FrameLayout.LayoutParams(-1, -1));

        // Center Frosted Glass Status Pill (non-blocking, taps pass through to Codex)
        noticePill = new LinearLayout(this);
        noticePill.setOrientation(LinearLayout.HORIZONTAL);
        noticePill.setGravity(Gravity.CENTER_VERTICAL);
        noticePill.setPadding(dp(16), dp(10), dp(18), dp(10));
        noticePill.setBackground(frostedGlass(0xD215181F, 0x3CFFFFFF, 24));
        noticePill.setElevation(dp(8));
        noticePill.setVisibility(View.GONE);
        noticePill.setClickable(false);
        noticePill.setFocusable(false);
        noticePill.setAccessibilityLiveRegion(View.ACCESSIBILITY_LIVE_REGION_POLITE);

        noticeDot = new View(this);
        noticeDot.setBackground(circle(0xFF0A84FF, 0));
        LinearLayout.LayoutParams dotLp = new LinearLayout.LayoutParams(dp(7), dp(7));
        dotLp.rightMargin = dp(9);
        noticePill.addView(noticeDot, dotLp);

        noticeText = new TextView(this);
        noticeText.setTextColor(0xF5FFFFFF);
        noticeText.setTextSize(13.5f);
        noticeText.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
        noticePill.addView(noticeText);

        stage.addView(noticePill, new FrameLayout.LayoutParams(-2, -2, Gravity.CENTER));

        retry = floatingActionPill("重新连接窗口", this::openWindow);
        FrameLayout.LayoutParams retryLayout = new FrameLayout.LayoutParams(-2, -2, Gravity.CENTER);
        retryLayout.topMargin = dp(108);
        stage.addView(retry, retryLayout);
        retry.setVisibility(View.GONE);

        // Phone controls above the remote window.
        gearContainer = new FrameLayout(this);
        root.addView(gearContainer, new FrameLayout.LayoutParams(-1, -1));

        gear = controlOrb(R.drawable.ic_settings, "设置，可拖动", this::showSettings);
        gear.setBackground(circle(0xBA181B22, 0x4DFFFFFF));
        gear.setElevation(dp(6));
        gearContainer.addView(gear, new FrameLayout.LayoutParams(dp(42), dp(42)));
        gear.setOnTouchListener(new GearDrag());

        sidebar = controlOrb(R.drawable.ic_sidebar, "显示／隐藏侧边栏", () -> sendShortcut("toggle-sidebar"));
        gearContainer.addView(sidebar, new FrameLayout.LayoutParams(dp(42), dp(42)));

        // Titanium Welcome / Pairing / Auth Screen
        welcomeScroll = new ScrollView(this);
        welcomeScroll.setFillViewport(true);
        welcomeScroll.setVerticalScrollBarEnabled(false);
        welcome = new LinearLayout(this);
        welcome.setOrientation(LinearLayout.VERTICAL);
        welcome.setGravity(Gravity.CENTER_VERTICAL | Gravity.CENTER_HORIZONTAL);
        welcomeScroll.addView(welcome, new ScrollView.LayoutParams(-1, -2));
        root.addView(welcomeScroll, new FrameLayout.LayoutParams(-1, -1));

        editor = new Editor();
        root.addView(editor, new FrameLayout.LayoutParams(1, 1, Gravity.BOTTOM | Gravity.START));

        root.setOnApplyWindowInsetsListener((view, insets) -> {
            safe = insets.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
            keyboardBottom = insets.getInsets(WindowInsets.Type.ime()).bottom;
            boolean active = insets.isVisible(WindowInsets.Type.ime());
            if (!active && imeShown && keyboard) finishEditing();
            imeShown = active;
            welcome.setPadding(dp(24) + safe.left, dp(28) + safe.top, dp(24) + safe.right, dp(28) + safe.bottom);
            updateStage();
            return insets;
        });
        root.addOnLayoutChangeListener((v, l, t, r, b, ol, ot, or, ob) -> {
            if (keyboardBottom == 0 && r > l && b > t) { fullWidth = r - l; fullHeight = b - t; }
            updateStage();
        });
        stage.addOnLayoutChangeListener((v, l, t, r, b, ol, ot, or, ob) -> {
            layoutPicture();
            main.removeCallbacks(viewportChanged);
            main.postDelayed(viewportChanged, 100);
        });
        root.requestApplyInsets();
    }

    private FrameLayout controlOrb(int iconRes, String description, Runnable action) {
        FrameLayout orb = new FrameLayout(this);
        orb.setContentDescription(description);
        orb.setFocusable(true);
        ImageView icon = new ImageView(this);
        icon.setImageResource(iconRes);
        orb.addView(icon, new FrameLayout.LayoutParams(dp(20), dp(20), Gravity.CENTER));
        orb.setOnClickListener(v -> action.run());
        attachPressScale(orb, 0.91f);
        return orb;
    }

    private LinearLayout floatingActionPill(String title, Runnable action) {
        LinearLayout pill = new LinearLayout(this);
        pill.setOrientation(LinearLayout.HORIZONTAL);
        pill.setGravity(Gravity.CENTER);
        pill.setPadding(dp(20), dp(11), dp(20), dp(11));
        pill.setBackground(frostedGlass(0xE01F242E, 0x4DFFFFFF, 24));
        pill.setElevation(dp(8));
        TextView tv = new TextView(this);
        tv.setText(title);
        tv.setTextColor(Color.WHITE);
        tv.setTextSize(14);
        tv.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
        pill.addView(tv);
        pill.setOnClickListener(v -> action.run());
        attachPressScale(pill, 0.96f);
        return pill;
    }

    void attachPressScale(View view, float pressedScale) {
        view.setOnTouchListener((v, event) -> {
            int action = event.getActionMasked();
            if (action == MotionEvent.ACTION_DOWN) {
                v.animate().scaleX(pressedScale).scaleY(pressedScale).setDuration(90).start();
            } else if (action == MotionEvent.ACTION_UP || action == MotionEvent.ACTION_CANCEL) {
                v.animate().scaleX(1f).scaleY(1f).setDuration(140).start();
            }
            return false;
        });
    }

    private void updateStage() {
        if (root.getHeight() <= 0) return;
        int occupied = Math.max(0, keyboardBottom - Math.max(0, fullHeight - root.getHeight()));
        FrameLayout.LayoutParams params = (FrameLayout.LayoutParams) stage.getLayoutParams();
        if (params.bottomMargin != occupied) {
            params.bottomMargin = occupied;
            stage.setLayoutParams(params);
        }
        placeControls(false);
        main.removeCallbacks(viewportChanged);
        main.postDelayed(viewportChanged, 100);
    }

    private float controlEdge(boolean right) {
        return right ? root.getWidth() - dp(50) - safe.right : dp(8) + safe.left;
    }

    private void placeControls(boolean animate) {
        if (root.getWidth() == 0) return;
        float available = Math.max(1, root.getHeight() - Math.min(keyboardBottom, root.getHeight() / 2) - safe.bottom - safe.top - dp(60));
        float y = safe.top + dp(6) + available * gearPosition;
        placeControl(gear, controlEdge(gearRight), y, animate);
        placeControl(sidebar, controlEdge(!gearRight), y, animate);
    }

    private void placeControl(View control, float x, float y, boolean animate) {
        if (animate) {
            control.animate().x(x).y(y).setDuration(220).setInterpolator(new DecelerateInterpolator(1.8f)).start();
        } else {
            control.animate().cancel();
            control.setX(x);
            control.setY(y);
        }
    }

    private final class GearDrag implements View.OnTouchListener {
        private float x, y, startX, startY;
        private boolean moving;
        @Override public boolean onTouch(View v, MotionEvent event) {
            switch (event.getActionMasked()) {
                case MotionEvent.ACTION_DOWN:
                    x = event.getRawX(); y = event.getRawY(); startX = v.getX(); startY = v.getY(); moving = false;
                    v.animate().scaleX(0.92f).scaleY(0.92f).setDuration(90).start();
                    return true;
                case MotionEvent.ACTION_MOVE:
                    float dx = event.getRawX() - x, dy = event.getRawY() - y;
                    if (Math.hypot(dx, dy) > dp(5)) moving = true;
                    if (moving) {
                        v.setX(Math.max(safe.left, Math.min(root.getWidth() - safe.right - v.getWidth(), startX + dx)));
                        v.setY(Math.max(safe.top, Math.min(stage.getHeight() - safe.bottom - v.getHeight(), startY + dy)));
                        boolean right = v.getX() + v.getWidth() / 2f > root.getWidth() / 2f;
                        placeControl(sidebar, controlEdge(!right), v.getY(), false);
                    }
                    return true;
                case MotionEvent.ACTION_UP:
                    v.animate().scaleX(1f).scaleY(1f).setDuration(140).start();
                    if (moving) {
                        gearRight = v.getX() + v.getWidth() / 2f > root.getWidth() / 2f;
                        float span = Math.max(1, root.getHeight() - Math.min(keyboardBottom, root.getHeight() / 2) - safe.bottom - safe.top - dp(60));
                        gearPosition = Math.max(0, Math.min(1, (v.getY() - safe.top - dp(6)) / span));
                        preferences.edit().putBoolean("right", gearRight).putFloat("height", gearPosition).apply();
                        placeControls(true);
                    } else {
                        v.performClick();
                    }
                    return true;
                case MotionEvent.ACTION_CANCEL:
                    v.animate().scaleX(1f).scaleY(1f).setDuration(140).start();
                    placeControls(true);
                    return true;
                default: return true;
            }
        }
    }

    GradientDrawable frostedGlass(int fill, int stroke, int radiusDp) {
        GradientDrawable d = new GradientDrawable();
        d.setColor(fill);
        d.setCornerRadius(dp(radiusDp));
        if (stroke != 0) d.setStroke(dp(1), stroke);
        return d;
    }

    GradientDrawable circle(int fill, int stroke) {
        GradientDrawable d = new GradientDrawable();
        d.setShape(GradientDrawable.OVAL);
        d.setColor(fill);
        if (stroke != 0) d.setStroke(dp(1), stroke);
        return d;
    }

    private GradientDrawable verticalGradient(int top, int bottom, int radiusDp, int stroke) {
        GradientDrawable d = new GradientDrawable(GradientDrawable.Orientation.TOP_BOTTOM, new int[]{top, bottom});
        if (radiusDp > 0) d.setCornerRadius(dp(radiusDp));
        if (stroke != 0) d.setStroke(dp(1), stroke);
        return d;
    }

    int dp(float points) { return Math.round(points * getResources().getDisplayMetrics().density); }

    private void panels() {
        Palette p = palette();
        updateSystemBars();

        welcomeScroll.setVisibility(connected ? View.GONE : View.VISIBLE);
        welcomeScroll.setBackground(verticalGradient(p.canvasTop, p.canvasBottom, 0, 0));
        gearContainer.bringToFront();
        gearContainer.setVisibility(connected || paired ? View.VISIBLE : View.GONE);
        sidebar.setVisibility(connected ? View.VISIBLE : View.GONE);
        welcome.removeAllViews();

        // Brand Header
        LinearLayout brand = new LinearLayout(this);
        brand.setOrientation(LinearLayout.VERTICAL);
        brand.setGravity(Gravity.CENTER_HORIZONTAL);

        ImageView emblem = new ImageView(this);
        emblem.setImageResource(R.drawable.ic_brand_badge);
        emblem.setScaleType(ImageView.ScaleType.FIT_CENTER);
        emblem.setElevation(dp(10));
        LinearLayout.LayoutParams emblemLp = new LinearLayout.LayoutParams(dp(74), dp(74));
        emblemLp.bottomMargin = dp(16);
        brand.addView(emblem, emblemLp);

        TextView title = new TextView(this);
        title.setText("PRemote");
        title.setTextColor(p.textPrimary);
        title.setTextSize(28);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        title.setLetterSpacing(-0.025f);
        brand.addView(title);

        TextView subtitle = new TextView(this);
        subtitle.setText("电脑端 Codex 远控");
        subtitle.setTextColor(p.textSecondary);
        subtitle.setTextSize(13.5f);
        LinearLayout.LayoutParams subLp = new LinearLayout.LayoutParams(-2, -2);
        subLp.topMargin = dp(4);
        brand.addView(subtitle, subLp);

        LinearLayout.LayoutParams brandLp = new LinearLayout.LayoutParams(-1, -2);
        brandLp.bottomMargin = dp(28);
        welcome.addView(brand, brandLp);

        // Main Frosted Titanium Card
        LinearLayout card = new LinearLayout(this);
        card.setOrientation(LinearLayout.VERTICAL);
        card.setPadding(dp(22), dp(24), dp(22), dp(22));
        card.setBackground(frostedGlass(p.cardFill, p.cardStroke, 24));
        card.setElevation(p.dark ? dp(2) : dp(8));


        if (!paired && invite == null) {
            TextView heading = new TextView(this);
            heading.setText("配对你的电脑");
            heading.setTextColor(p.textPrimary);
            heading.setTextSize(19);
            heading.setTypeface(Typeface.DEFAULT_BOLD);
            card.addView(heading);

            TextView desc = new TextView(this);
            desc.setText("打开电脑上的 PRemote，扫描配对二维码即可建立一对一端到端加密连接。");
            desc.setTextColor(p.textSecondary);
            desc.setTextSize(13.5f);
            desc.setLineSpacing(dp(3), 1f);
            LinearLayout.LayoutParams descLp = new LinearLayout.LayoutParams(-1, -2);
            descLp.topMargin = dp(6);
            descLp.bottomMargin = dp(20);
            card.addView(desc, descLp);

            LinearLayout scanBtn = primaryPillButton(p, R.drawable.ic_qr_scan, "扫描配对二维码", this::scanCamera);
            card.addView(scanBtn, new LinearLayout.LayoutParams(-1, dp(50)));

            LinearLayout secondaryRow = new LinearLayout(this);
            secondaryRow.setOrientation(LinearLayout.HORIZONTAL);
            LinearLayout.LayoutParams rowLp = new LinearLayout.LayoutParams(-1, dp(46));
            rowLp.topMargin = dp(12);

            LinearLayout photoBtn = secondaryGlassButton(p, R.drawable.ic_photo, "相册识别", this::selectPhoto);
            LinearLayout.LayoutParams leftLp = new LinearLayout.LayoutParams(0, -1, 1f);
            leftLp.rightMargin = dp(6);
            secondaryRow.addView(photoBtn, leftLp);

            LinearLayout pasteBtn = secondaryGlassButton(p, R.drawable.ic_paste, "粘贴邀请码", this::pasteInvitation);
            LinearLayout.LayoutParams rightLp = new LinearLayout.LayoutParams(0, -1, 1f);
            rightLp.leftMargin = dp(6);
            secondaryRow.addView(pasteBtn, rightLp);

            card.addView(secondaryRow, rowLp);
        } else if (!paired || routeUpdatePending) {
            if (confirmationCode != null && confirmationCode.length() == 6) {
                TextView heading = new TextView(this);
                heading.setText("核对 6 位配对码");
                heading.setTextColor(p.textPrimary);
                heading.setTextSize(18);
                heading.setTypeface(Typeface.DEFAULT_BOLD);
                heading.setGravity(Gravity.CENTER_HORIZONTAL);
                card.addView(heading, new LinearLayout.LayoutParams(-1, -2));

                TextView desc = new TextView(this);
                desc.setText("请确认电脑上显示相同数字并点击「确认配对」");
                desc.setTextColor(p.textSecondary);
                desc.setTextSize(13);
                desc.setGravity(Gravity.CENTER_HORIZONTAL);
                LinearLayout.LayoutParams descLp = new LinearLayout.LayoutParams(-1, -2);
                descLp.topMargin = dp(5);
                descLp.bottomMargin = dp(18);
                card.addView(desc, descLp);

                LinearLayout codeRow = new LinearLayout(this);
                codeRow.setOrientation(LinearLayout.HORIZONTAL);
                codeRow.setGravity(Gravity.CENTER);
                for (int i = 0; i < 6; i++) {
                    TextView digit = new TextView(this);
                    digit.setText(String.valueOf(confirmationCode.charAt(i)));
                    digit.setTextColor(p.textPrimary);
                    digit.setTextSize(22);
                    digit.setTypeface(Typeface.MONOSPACE, Typeface.BOLD);
                    digit.setGravity(Gravity.CENTER);
                    digit.setBackground(frostedGlass(p.secondaryFill, p.dark ? 0x590A84FF : 0x45007AFF, 12));
                    LinearLayout.LayoutParams dLp = new LinearLayout.LayoutParams(0, dp(48), 1f);
                    if (i > 0) dLp.leftMargin = dp(6);
                    codeRow.addView(digit, dLp);
                }
                LinearLayout.LayoutParams codeLp = new LinearLayout.LayoutParams(-1, -2);
                codeLp.bottomMargin = dp(18);
                card.addView(codeRow, codeLp);
            } else {
                TextView heading = new TextView(this);
                heading.setText("等待与电脑配对");
                heading.setTextColor(p.textPrimary);
                heading.setTextSize(19);
                heading.setTypeface(Typeface.DEFAULT_BOLD);
                card.addView(heading);

                TextView desc = new TextView(this);
                desc.setText("完成手机身份验证后，请在电脑端核对 6 位配对码。");
                desc.setTextColor(p.textSecondary);
                desc.setTextSize(13.5f);
                desc.setLineSpacing(dp(3), 1f);
                LinearLayout.LayoutParams descLp = new LinearLayout.LayoutParams(-1, -2);
                descLp.topMargin = dp(6);
                descLp.bottomMargin = dp(20);
                card.addView(desc, descLp);
            }

            boolean busy = tailnet.hasSocket() || verification != null;
            LinearLayout verifyButton = primaryPillButton(p, R.drawable.ic_biometric, busy ? "正在验证配对…" : "验证并配对", this::verify);
            setPillEnabled(verifyButton, !busy);
            card.addView(verifyButton, new LinearLayout.LayoutParams(-1, dp(50)));

            if (!tailnet.hasSocket()) {
                LinearLayout rescan = secondaryGlassButton(p, R.drawable.ic_qr_scan, "重新扫码", () -> {
                    invite = null;
                    confirmationCode = null;
                    lastStatusText = "";
                    panels();
                });
                LinearLayout.LayoutParams rsLp = new LinearLayout.LayoutParams(-1, dp(44));
                rsLp.topMargin = dp(10);
                card.addView(rescan, rsLp);
            }
        } else {
            // Paired daily authentication card
            LinearLayout badgeRow = new LinearLayout(this);
            badgeRow.setOrientation(LinearLayout.HORIZONTAL);
            badgeRow.setGravity(Gravity.CENTER_VERTICAL);

            FrameLayout shieldBox = new FrameLayout(this);
            shieldBox.setBackground(frostedGlass(p.emeraldSoft, 0, 12));
            ImageView shieldIcon = new ImageView(this);
            Drawable sd = getDrawable(R.drawable.ic_shield_lock);
            if (sd != null) {
                sd = sd.mutate();
                sd.setTint(p.emerald);
                shieldIcon.setImageDrawable(sd);
            }
            shieldBox.addView(shieldIcon, new FrameLayout.LayoutParams(dp(20), dp(20), Gravity.CENTER));
            LinearLayout.LayoutParams sbLp = new LinearLayout.LayoutParams(dp(40), dp(40));
            sbLp.rightMargin = dp(12);
            badgeRow.addView(shieldBox, sbLp);

            LinearLayout texts = new LinearLayout(this);
            texts.setOrientation(LinearLayout.VERTICAL);
            TextView heading = new TextView(this);
            heading.setText("已与电脑安全配对");
            heading.setTextColor(p.textPrimary);
            heading.setTextSize(17);
            heading.setTypeface(Typeface.DEFAULT_BOLD);
            texts.addView(heading);

            TextView desc = new TextView(this);
            desc.setText("P-256 端到端加密 · 仅操控 Codex 专用窗");
            desc.setTextColor(p.textSecondary);
            desc.setTextSize(12);
            LinearLayout.LayoutParams dLp = new LinearLayout.LayoutParams(-2, -2);
            dLp.topMargin = dp(2);
            texts.addView(desc, dLp);

            badgeRow.addView(texts, new LinearLayout.LayoutParams(0, -2, 1f));
            card.addView(badgeRow, new LinearLayout.LayoutParams(-1, -2));

            View divider = new View(this);
            divider.setBackgroundColor(p.divider);
            LinearLayout.LayoutParams divLp = new LinearLayout.LayoutParams(-1, dp(1));
            divLp.topMargin = dp(18);
            divLp.bottomMargin = dp(18);
            card.addView(divider, divLp);

            boolean busy = tailnet.hasSocket() || verification != null;
            LinearLayout verifyButton = primaryPillButton(p, R.drawable.ic_biometric, busy ? "正在建立加密连接…" : "验证并连接", this::verify);
            setPillEnabled(verifyButton, !busy);
            card.addView(verifyButton, new LinearLayout.LayoutParams(-1, dp(52)));
        }

        LinearLayout.LayoutParams cardLp = new LinearLayout.LayoutParams(-1, -2);
        welcome.addView(card, cardLp);

        // Subtle status caption beneath main card
        welcomeStatus = new TextView(this);
        welcomeStatus.setText(connected ? "" : lastStatusText);
        welcomeStatus.setTextColor(p.textSecondary);
        welcomeStatus.setTextSize(13);
        welcomeStatus.setGravity(Gravity.CENTER_HORIZONTAL);
        welcomeStatus.setPadding(dp(12), dp(14), dp(12), dp(6));
        welcomeStatus.setVisibility((connected || lastStatusText.isEmpty()) ? View.INVISIBLE : View.VISIBLE);
        welcome.addView(welcomeStatus, new LinearLayout.LayoutParams(-1, -2));
    }

    private LinearLayout primaryPillButton(Palette p, int iconRes, String text, Runnable action) {
        LinearLayout btn = new LinearLayout(this);
        btn.setOrientation(LinearLayout.HORIZONTAL);
        btn.setGravity(Gravity.CENTER);
        btn.setPadding(dp(18), 0, dp(18), 0);
        btn.setBackground(frostedGlass(p.accent, 0x33FFFFFF, 26));
        btn.setElevation(dp(4));

        if (iconRes != 0) {
            ImageView iv = new ImageView(this);
            Drawable d = getDrawable(iconRes);
            if (d != null) {
                d = d.mutate();
                d.setTint(Color.WHITE);
                iv.setImageDrawable(d);
            }
            LinearLayout.LayoutParams ivLp = new LinearLayout.LayoutParams(dp(19), dp(19));
            ivLp.rightMargin = dp(8);
            btn.addView(iv, ivLp);
        }

        TextView tv = new TextView(this);
        tv.setText(text);
        tv.setTextColor(Color.WHITE);
        tv.setTextSize(15);
        tv.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
        btn.addView(tv);

        btn.setOnClickListener(v -> {
            if (v.isEnabled()) action.run();
        });
        attachPressScale(btn, 0.975f);
        return btn;
    }

    LinearLayout secondaryGlassButton(Palette p, int iconRes, String text, Runnable action) {
        LinearLayout btn = new LinearLayout(this);
        btn.setOrientation(LinearLayout.HORIZONTAL);
        btn.setGravity(Gravity.CENTER);
        btn.setPadding(dp(12), 0, dp(12), 0);
        btn.setBackground(frostedGlass(p.secondaryFill, p.secondaryStroke, 16));

        if (iconRes != 0) {
            ImageView iv = new ImageView(this);
            Drawable d = getDrawable(iconRes);
            if (d != null) {
                d = d.mutate();
                d.setTint(p.textPrimary);
                iv.setImageDrawable(d);
            }
            LinearLayout.LayoutParams ivLp = new LinearLayout.LayoutParams(dp(17), dp(17));
            ivLp.rightMargin = dp(7);
            btn.addView(iv, ivLp);
        }

        TextView tv = new TextView(this);
        tv.setText(text);
        tv.setTextColor(p.textPrimary);
        tv.setTextSize(13.5f);
        tv.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
        btn.addView(tv);

        btn.setOnClickListener(v -> action.run());
        attachPressScale(btn, 0.97f);
        return btn;
    }

    private void setPillEnabled(View pill, boolean enabled) {
        pill.setEnabled(enabled);
        pill.setAlpha(enabled ? 1f : 0.52f);
    }

    private void pasteInvitation() {
        Palette p = palette();
        Dialog dialog = new Dialog(this);
        dialog.requestWindowFeature(Window.FEATURE_NO_TITLE);

        FrameLayout scrim = new FrameLayout(this);
        scrim.setBackgroundColor(0x7A000000);
        scrim.setPadding(dp(24), dp(24), dp(24), dp(24));
        scrim.setOnClickListener(v -> dialog.dismiss());

        LinearLayout card = new LinearLayout(this);
        card.setOrientation(LinearLayout.VERTICAL);
        card.setPadding(dp(22), dp(22), dp(22), dp(18));
        card.setBackground(frostedGlass(p.sheetFill, p.cardStroke, 24));
        card.setElevation(dp(16));
        card.setOnClickListener(v -> {});

        TextView title = new TextView(this);
        title.setText("粘贴配对邀请码");
        title.setTextColor(p.textPrimary);
        title.setTextSize(17.5f);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        card.addView(title);

        TextView sub = new TextView(this);
        sub.setText("在电脑上点击「复制邀请码」后粘贴于此。");
        sub.setTextColor(p.textSecondary);
        sub.setTextSize(12.5f);
        LinearLayout.LayoutParams subLp = new LinearLayout.LayoutParams(-1, -2);
        subLp.topMargin = dp(4);
        subLp.bottomMargin = dp(14);
        card.addView(sub, subLp);

        EditText field = new EditText(this);
        field.setSingleLine(true);
        field.setHint("PRemote2:…");
        field.setHintTextColor(p.textTertiary);
        field.setTextColor(p.textPrimary);
        field.setTextSize(14);
        field.setPadding(dp(14), dp(12), dp(14), dp(12));
        field.setBackground(frostedGlass(p.secondaryFill, p.secondaryStroke, 14));
        card.addView(field, new LinearLayout.LayoutParams(-1, -2));

        // Convenience paste-from-clipboard button
        TextView pasteChip = new TextView(this);
        pasteChip.setText("从剪贴板填入");
        pasteChip.setTextColor(p.accent);
        pasteChip.setTextSize(13);
        pasteChip.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
        pasteChip.setPadding(dp(2), dp(10), dp(8), dp(6));
        pasteChip.setOnClickListener(v -> {
            ClipboardManager cm = getSystemService(ClipboardManager.class);
            if (cm != null && cm.hasPrimaryClip()) {
                ClipData clip = cm.getPrimaryClip();
                if (clip != null && clip.getItemCount() > 0 && clip.getItemAt(0).getText() != null) {
                    field.setText(clip.getItemAt(0).getText().toString().trim());
                    field.setSelection(field.getText().length());
                }
            }
        });
        card.addView(pasteChip, new LinearLayout.LayoutParams(-2, -2));

        LinearLayout actions = new LinearLayout(this);
        actions.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams actLp = new LinearLayout.LayoutParams(-1, dp(44));
        actLp.topMargin = dp(12);

        LinearLayout cancel = secondaryGlassButton(p, 0, "取消", dialog::dismiss);
        LinearLayout.LayoutParams cLp = new LinearLayout.LayoutParams(0, -1, 1f);
        cLp.rightMargin = dp(6);
        actions.addView(cancel, cLp);

        LinearLayout confirm = primaryPillButton(p, 0, "导入邀请", () -> {
            String text = field.getText().toString();
            dialog.dismiss();
            importInvite(text);
        });
        LinearLayout.LayoutParams okLp = new LinearLayout.LayoutParams(0, -1, 1f);
        okLp.leftMargin = dp(6);
        actions.addView(confirm, okLp);

        card.addView(actions, actLp);
        scrim.addView(card, new FrameLayout.LayoutParams(-1, -2, Gravity.CENTER));
        dialog.setContentView(scrim);
        configureOverlayDialog(dialog);
        dialog.show();
    }

    void scanCamera() {
        if (checkSelfPermission(Manifest.permission.CAMERA) != PackageManager.PERMISSION_GRANTED) {
            requestPermissions(new String[]{Manifest.permission.CAMERA}, REQUEST_CAMERA);
            return;
        }
        startActivityForResult(new Intent(this, ScannerActivity.class), CAMERA);
    }

    @Override public void onRequestPermissionsResult(int request, String[] permissions, int[] results) {
        super.onRequestPermissionsResult(request, permissions, results);
        if (request == REQUEST_CAMERA && results.length > 0 && results[0] == PackageManager.PERMISSION_GRANTED) scanCamera();
    }

    private void selectPhoto() {
        startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT).setType("image/*")
            .addCategory(Intent.CATEGORY_OPENABLE), PHOTO);
    }

    @Override protected void onActivityResult(int request, int result, Intent value) {
        super.onActivityResult(request, result, value);
        if (request == CAMERA && result == ScannerActivity.RESULT_PICK_PHOTO) {
            selectPhoto();
            return;
        }
        if (result != RESULT_OK || value == null) return;
        if (request == CAMERA) importInvite(value.getStringExtra(Intent.EXTRA_TEXT));
        if (request == PHOTO && value.getData() != null) {
            try {
                BitmapFactory.Options options = new BitmapFactory.Options();
                options.inJustDecodeBounds = true;
                try (InputStream stream = getContentResolver().openInputStream(value.getData())) { BitmapFactory.decodeStream(stream, null, options); }
                options.inJustDecodeBounds = false;
                options.inSampleSize = 1;
                while (Math.max(options.outWidth, options.outHeight) / options.inSampleSize > 1900) options.inSampleSize *= 2;
                try (InputStream stream = getContentResolver().openInputStream(value.getData())) {
                    Bitmap image = BitmapFactory.decodeStream(stream, null, options);
                    if (image == null) throw new IllegalArgumentException();
                    int width = image.getWidth(), height = image.getHeight();
                    int[] pixels = new int[width * height];
                    image.getPixels(pixels, 0, width, 0, 0, width, height);
                    image.recycle();
                    importInvite(new QRCodeReader().decode(new BinaryBitmap(new HybridBinarizer(
                        new RGBLuminanceSource(width, height, pixels)))).getText());
                }
            } catch (Exception failure) { showNotice("未识别到有效的 PRemote 二维码", false); }
        }
    }

    private void importInvite(String source) {
        if (device == null) return;
        try {
            var next = DeviceKeys.Invitation.parse(source == null ? null : source.trim(), true);
            if (paired && (invite == null || !invite.canUpdateRoute(next))) {
                showNotice("请扫描当前已绑定电脑的连接二维码", false);
                return;
            }
            disconnect("", false);
            WirelessDebugBridge.stop(this);
            CellularDiagnosticsBridge.stop(this);
            tailnet.close();
            authorizedLocally = false;
            unlockAuthorizationUntil = 0;
            routeUpdatePending = paired;
            suppressReconnect = false;
            invite = next;
            panels();
            showNotice(paired ? "已读取连接地址，正在准备验证…" : "已读取配对邀请，正在准备验证…", false);
            if (foreground) verify();
        } catch (Exception error) { showNotice("请刷新电脑上的 Tailscale 私网二维码后重扫", false); }
    }

    @Override protected void onStart() {
        super.onStart();
        foreground = true;
        suppressReconnect = false;
        main.removeCallbacks(closeBackgroundNetwork);
        connectivity = getSystemService(ConnectivityManager.class);
        Network network = connectivity == null ? null : connectivity.getActiveNetwork();
        boolean reuse = network != null && network.equals(activeNetwork)
            && SystemClock.elapsedRealtime() < privateNetworkKeepUntil;
        if (!reuse) tailnet.close();
        privateNetworkKeepUntil = 0;
        activeNetwork = network;
        if (connectivity != null) connectivity.registerDefaultNetworkCallback(networkChanges);
        preparePairedNetwork();
        if (paired && !routeUpdatePending) {
            WirelessDebugBridge.startIfEnabled(this);
            CellularDiagnosticsBridge.startIfConfigured(this);
        }
    }

    private void preparePairedNetwork() {
        if (!paired || routeUpdatePending || invite == null || activeNetwork == null || tailnet.isStarted()) return;
        var target = invite.directTarget();
        if (target == null) return;
        try {
            // The native node can join while Android verifies the user. The
            // remote session opens only from connect() after verification.
            tailnet.start(this, target, invite.token(), "");
        } catch (Exception failure) {
            // connect() will retry startup and surface any persistent failure.
            tailnet.close();
        }
    }

    @Override protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        if (foreground && paired && !routeUpdatePending) CellularDiagnosticsBridge.startIfConfigured(this);
    }

    @Override protected void onResume() {
        super.onResume();
        if (invite != null && !tailnet.hasSocket() && verification == null && !suppressReconnect) main.post(this::verify);
    }
    @Override protected void onStop() {
        if (connected) send("stop", obj());
        foreground = false;
        authorizedLocally = false;
        unlockAuthorizationUntil = 0;
        connectionRequestedAt = 0;
        disconnect("", false);
        if (paired && !routeUpdatePending && !suppressReconnect && !isFinishing()
            && activeNetwork != null && tailnet.isStarted()) {
            privateNetworkKeepUntil = SystemClock.elapsedRealtime() + PRIVATE_NETWORK_GRACE_MS;
            main.postDelayed(closeBackgroundNetwork, PRIVATE_NETWORK_GRACE_MS);
        } else {
            tailnet.close();
            privateNetworkKeepUntil = 0;
        }
        if (connectivity != null) connectivity.unregisterNetworkCallback(networkChanges);
        connectivity = null;
        super.onStop();
    }

    @Override protected void onDestroy() {
        main.removeCallbacks(closeBackgroundNetwork);
        tailnet.close();
        super.onDestroy();
    }

    private JSONObject obj() { return new JSONObject(); }
    private JSONObject fields(Object... pairs) {
        JSONObject values = obj();
        try { for (int n = 0; n < pairs.length; n += 2) if (pairs[n + 1] != null) values.put((String) pairs[n], pairs[n + 1]); }
        catch (Exception badFields) { throw new IllegalArgumentException(badFields); }
        return values;
    }

    private void verify() {
        if (!foreground || invite == null || tailnet.hasSocket() || verification != null || device == null) return;
        if (!getSystemService(KeyguardManager.class).isDeviceSecure()) {
            showNotice("请先在系统设置中开启锁屏密码或生物识别。", false);
            return;
        }
        CancellationSignal attempt = new CancellationSignal();
        verification = attempt;
        BiometricPrompt prompt = new BiometricPrompt.Builder(this)
            .setTitle("验证身份以连接电脑")
            .setSubtitle("确认本人操作后建立加密远控")
            .setAllowedAuthenticators(BiometricManager.Authenticators.BIOMETRIC_STRONG | BiometricManager.Authenticators.DEVICE_CREDENTIAL)
            .build();
        try {
            prompt.authenticate(attempt, getMainExecutor(), new BiometricPrompt.AuthenticationCallback() {
                @Override public void onAuthenticationSucceeded(BiometricPrompt.AuthenticationResult result) {
                    if (verification != attempt) return;
                    verification = null;
                    if (foreground) {
                        authorizedLocally = true;
                        suppressReconnect = false;
                        connectionRequestedAt = SystemClock.elapsedRealtime();
                        unlockAuthorizationUntil = connectionRequestedAt + 40_000;
                        connect();
                    }
                }
                @Override public void onAuthenticationError(int error, CharSequence message) {
                    if (verification != attempt) return;
                    verification = null;
                    if (foreground) { panels(); showNotice("身份验证已取消，轻点按钮可重新验证。", false); }
                }
            });
        } catch (Exception error) { verification = null; showNotice("暂时无法启动系统身份验证", false); }
        panels();
    }

    private void connect() {
        if (!foreground || !authorizedLocally || invite == null || tailnet.hasSocket() || suppressReconnect) return;
        if (connectionRequestedAt == 0) connectionRequestedAt = SystemClock.elapsedRealtime();
        try {
            var target = invite.directTarget();
            if (target == null) { disconnect("请扫描电脑新版的内置直连二维码", true); return; }
            if (!DirectConnection.available()) { disconnect("内置 Tailscale 组件未能加载", true); return; }
            if (!tailnet.start(this, target, invite.token(), invite.activeEnrollmentKey())) {
                if (!"正在启动内置 Tailscale…".equals(lastStatusText)) showNotice("正在启动内置 Tailscale…", false);
                retryConnection(startupPollDelay());
                return;
            }
            String phase = tailnet.phase();
            if (!"ready".equals(phase)) {
                String message;
                long delay = 1000;
                switch (phase) {
                    case "error":
                        tailnet.close();
                        message = "内置 Tailscale 正在重试…";
                        break;
                    case "approval":
                        message = "等待在 Tailscale 批准这部手机";
                        break;
                    case "login":
                        if (invite.activeEnrollmentKey().isEmpty() && tailnet.ageMillis() > 15_000) {
                            disconnect("请扫包含一次性入网密钥的配对二维码", true);
                            return;
                        }
                        message = "正在加入 PRemote 私网…";
                        break;
                    default:
                        message = "正在启动内置 Tailscale…";
                        delay = startupPollDelay();
                }
                if (!message.equals(lastStatusText)) showNotice(message, false);
                retryConnection(delay);
                return;
            }
            tailnet.openSocket(invite.token(), new Receiver());
            android.util.Log.i("PRemote", "Private network ready after " + connectionElapsed() + " ms");
            main.postDelayed(authTimeout, 20_000);
            panels();
            showNotice("正在连接 Tailscale 私网…", false);
        } catch (Exception failure) {
            disconnect("内置 Tailscale 启动失败，正在重试…", false);
            tailnet.close();
            retryConnection(2500);
        }
    }

    private long connectionElapsed() { return SystemClock.elapsedRealtime() - connectionRequestedAt; }

    private long startupPollDelay() { return connectionElapsed() < QUICK_START_MS ? QUICK_POLL_MS : 1000; }

    private void retryConnection(long delay) {
        main.removeCallbacks(reconnect);
        if (foreground && authorizedLocally && !suppressReconnect) main.postDelayed(reconnect, delay);
    }

    private final class Receiver extends WebSocketListener {
        @Override public void onMessage(WebSocket link, String text) { main.post(() -> {
            if (!tailnet.isCurrent(link) || !foreground) return;
            try {
                if (text.length() > 4096) throw new SecurityException();
                JSONObject message = new JSONObject(text);
                String op = message.optString("op");
                if ("peer".equals(op)) {
                    if (!message.optBoolean("online")) {
                        channel = null;
                        connected = false;
                        clearWindow();
                        panels();
                        showNotice("等待电脑上线…", false);
                        main.removeCallbacks(authTimeout);
                        main.postDelayed(authTimeout, 20_000);
                    }
                } else if ("hello".equals(op)) {
                    if (channel != null) throw new SecurityException();
                    DeviceKeys.Reply reply = device.answer(message, invite, !paired || routeUpdatePending);
                    channel = reply.channel();
                    confirmationCode = reply.code();
                    if (!link.send(reply.hello().toString())) throw new SecurityException();
                }
            } catch (Exception failure) { disconnect("电脑身份校验未通过", true); }
        }); }
        @Override public void onMessage(WebSocket link, ByteString ciphertext) { main.post(() -> {
            if (!tailnet.isCurrent(link) || !foreground || channel == null) return;
            try {
                byte[] clear = channel.open(ciphertext.toByteArray());
                if (clear[0] == 0 && clear.length <= 32768) {
                    control(new JSONObject(new String(clear, 1, clear.length - 1, java.nio.charset.StandardCharsets.UTF_8)));
                } else if (clear[0] == 1 && session != null) {
                    try { video.add(clear, videoSurface); }
                    catch (java.io.IOException | IllegalArgumentException | IllegalStateException decoder) {
                        video.close();
                        video.needsKeyframe = true;
                    }
                } else { throw new SecurityException(); }
            } catch (Exception failure) { disconnect("加密通道校验异常，已安全断开", true); }
        }); }
        @Override public void onFailure(WebSocket link, Throwable failure, Response response) { main.post(() -> {
            if (!tailnet.isCurrent(link)) return;
            if (response != null && response.code() == 403) { disconnect("设备验证失败，请重新扫描电脑的二维码", true); return; }
            if (response != null && response.code() == 503) {
                disconnect("正在恢复直连…", false);
                retryConnection(startupPollDelay());
                return;
            }
            disconnect("Tailscale 私网未接通，正在重试…", false);
            retryConnection(2500);
        }); }
        @Override public void onClosing(WebSocket link, int code, String reason) {
            link.close(1000, null);
            main.post(() -> {
                if (!tailnet.isCurrent(link)) return;
                disconnect("Tailscale 私网已断开，正在重连…", false);
                retryConnection(2500);
            });
        }
    }

    private void control(JSONObject message) throws Exception {
        String type = message.getString("type");
        switch (type) {
            case "pair-check":
                if ((!paired || routeUpdatePending) && confirmationCode != null && confirmationCode.equals(message.optString("text"))) {
                    main.removeCallbacks(authTimeout);
                    panels();
                    showNotice("请在电脑上核对配对码 " + confirmationCode, false);
                } else throw new SecurityException();
                return;
            case "denied": disconnect("电脑已取消本次配对", true); return;
            case "accepted":
                // This field arrives inside the device-authenticated channel.
                // Older Mac hosts did not advertise their platform.
                hostPlatform = message.optString("platform", "macos");
                if (!hostPlatform.equals("windows") && !hostPlatform.equals("macos")) hostPlatform = "computer";
                preferences.edit().putString("host-platform", hostPlatform).apply();
                main.removeCallbacks(authTimeout);
                if (!paired || routeUpdatePending) {
                    device.save(invite);
                    invite = device.load();
                    paired = true;
                    routeUpdatePending = false;
                    WirelessDebugBridge.startIfEnabled(this);
                    CellularDiagnosticsBridge.startIfConfigured(this);
                }
                connected = true;
                confirmationCode = null;
                panels();
                android.util.Log.i("PRemote", "Tailscale session authenticated after " + connectionElapsed() + " ms");
                main.removeCallbacks(lease);
                lease.run();
                openWindow();
                return;
            default:
                if (!connected) throw new SecurityException();
        }
        switch (type) {
            case "opening":
                showNotice("正在唤起 Codex…", false);
                if (!firstFrame) {
                    main.removeCallbacks(firstFrameTimeout);
                    main.postDelayed(firstFrameTimeout, 13_000);
                }
                break;
            case "window":
                clearWindow();
                session = UUID.fromString(message.getString("session")).toString().toUpperCase(java.util.Locale.ROOT);
                showNotice("正在同步画面…", false);
                main.postDelayed(firstFrameTimeout, 12_000);
                Choreographer.getInstance().postFrameCallback(draw);
                break;
            case "idle":
                clearWindow();
                idle = true;
                touch.layout(null, true);
                showNotice("已省流暂停 · 轻触恢复", false);
                break;
            case "locked":
                clearWindow();
                String lockNotice = "电脑已锁屏 · 解锁后自动恢复";
                if (message.has("flag")) {
                    lockNotice = message.optBoolean("flag")
                            ? "已请求点亮电脑· 等待解锁"
                            : "电脑已锁屏 · 点亮请求未完成";
                }
                if (message.has("text")) lockNotice = message.optString("text");
                showNotice(lockNotice, false);
                if (message.has("request")) submitUnlock(message.optString("request"));
                break;
            case "unavailable":
                clearWindow();
                retry.setVisibility(View.VISIBLE);
                break;
            case "notice": showNotice(message.optString("text"), shown != null); break;
            case "tap-result":
                if (tapRequest != null && tapRequest.equals(message.optString("request"))) {
                    tapRequest = null;
                    boolean shouldOpen = message.optBoolean("keyboard");
                    if (shouldOpen) showKeyboard();
                    else hideKeyboard();
                }
                break;
            default: break;
        }
    }

    private final Runnable lease = new Runnable() {
        @Override public void run() {
            if (!foreground || !connected) return;
            send("lease", fields("session", session, "index", shown == null ? null : shown.index()));
            main.postDelayed(this, 2000);
        }
    };

    private final Choreographer.FrameCallback draw = new Choreographer.FrameCallback() {
        @Override public void doFrame(long time) {
            if (!foreground || session == null) return;
            try {
                Video.Frame available = video.showLatest();
                if (available != null) {
                    shown = available;
                    layoutPicture();
                    if (!firstFrame) {
                        firstFrame = true;
                        surface.setAlpha(1);
                        if (!changingOrientation) fadeOut(noticePill);
                        retry.setVisibility(View.GONE);
                        main.removeCallbacks(firstFrameTimeout);
                        if (connectionRequestedAt != 0) {
                            android.util.Log.i("PRemote", "已显示 Codex 首帧，耗时 " + connectionElapsed() + " ms");
                            connectionRequestedAt = 0;
                        } else {
                            android.util.Log.i("PRemote", "已显示 Codex 首帧");
                        }
                        viewport();
                    }
                }
            } catch (IllegalStateException failure) { video.close(); video.needsKeyframe = true; }
            if (video.needsKeyframe && SystemClock.uptimeMillis() - lastRecovery >= 350) {
                lastRecovery = SystemClock.uptimeMillis();
                send("keyframe", fields("session", session));
            }
            if (session != null) Choreographer.getInstance().postFrameCallback(this);
        }
    };

    private void openWindow() {
        if (!connected) return;
        clearWindow();
        int width = fullWidth > 0 ? fullWidth : getWindowManager().getCurrentWindowMetrics().getBounds().width();
        int height = fullHeight > 0 ? fullHeight : getWindowManager().getCurrentWindowMetrics().getBounds().height();
        if (!matchesOrientation(width, height)) {
            openOnLayout = true;
            return;
        }
        boolean unlock = unlockAuthorizationUntil > SystemClock.elapsedRealtime() && device.hasUnlockPassword();
        send("open", fields("width", width, "height", height, "flag", unlock ? true : null));
        showNotice("正在唤起 Codex…", false);
        main.postDelayed(firstFrameTimeout, 13_000);
    }

    private void submitUnlock(String request) {
        if (!canAutoUnlock()) return;
        if (!foreground || !authorizedLocally || !paired || !device.hasUnlockPassword()
            || unlockAuthorizationUntil <= SystemClock.elapsedRealtime()) return;
        try { UUID.fromString(request); }
        catch (IllegalArgumentException invalid) { return; }
        unlockAuthorizationUntil = 0;
        byte[] password = null;
        try {
            password = device.unlockPassword(invite);
            send("unlock", fields("request", request, "text", new String(password, java.nio.charset.StandardCharsets.US_ASCII)));
        } catch (Exception failure) {
            showNotice("无法读取解锁密码，请重新验证身份或更新设置", false);
        } finally {
            if (password != null) java.util.Arrays.fill(password, (byte) 0);
        }
    }

    void resetWindowSize() {
        if (!connected) return;
        if (session == null || shown == null) {
            openWindow();
            return;
        }
        hideKeyboard();
        int width = fullWidth > 0 ? fullWidth : getWindowManager().getCurrentWindowMetrics().getBounds().width();
        int height = fullHeight > 0 ? fullHeight : getWindowManager().getCurrentWindowMetrics().getBounds().height();
        if (!matchesOrientation(width, height)) return;
        sentWidth = width;
        sentHeight = height;
        sentKeyboard = false;
        send("viewport", fields("session", session, "width", width, "height", height, "keyboard", false, "flag", true));
    }

    private void clearWindow() {
        hideKeyboard();
        openOnLayout = false;
        idle = false;
        firstFrame = false;
        shown = null;
        tapRequest = null;
        session = null;
        sentWidth = sentHeight = 0;
        video.close();
        if (surface != null) surface.setAlpha(0);
        if (touch != null) touch.layout(null, false);
        if (retry != null) retry.setVisibility(View.GONE);
        Choreographer.getInstance().removeFrameCallback(draw);
        main.removeCallbacks(firstFrameTimeout);
        main.removeCallbacks(viewportChanged);
    }

    void disconnect(String text, boolean revoke) {
        if (revoke) {
            authorizedLocally = false;
            unlockAuthorizationUntil = 0;
            connectionRequestedAt = 0;
            suppressReconnect = true;
        }
        CancellationSignal pending = verification;
        verification = null;
        if (pending != null) pending.cancel();
        if (revoke) tailnet.close();
        else tailnet.closeSocket();
        channel = null;
        connected = false;
        changingOrientation = false;
        confirmationCode = null;
        main.removeCallbacks(lease);
        main.removeCallbacks(authTimeout);
        main.removeCallbacks(reconnect);
        clearWindow();
        lastStatusText = text;
        panels();
        showNotice(text, false);
    }

    private int noticeDotColor(String text) {
        if (text.contains("暂停") || text.contains("锁屏")) return 0xFFFF9F0A;
        if (text.contains("超时") || text.contains("失败") || text.contains("未通过") || text.contains("拒绝")
            || text.contains("异常") || text.contains("无效") || text.contains("无法") || text.contains("变化")) {
            return 0xFFFF453A;
        }
        return 0xFF0A84FF;
    }

    void showNotice(String text, boolean temporary) {
        main.removeCallbacks(dismissNotice);
        lastStatusText = text == null ? "" : text;
        if (welcomeStatus != null) {
            welcomeStatus.setText(connected ? "" : lastStatusText);
            welcomeStatus.setVisibility((connected || lastStatusText.isEmpty()) ? View.INVISIBLE : View.VISIBLE);
        }
        if (lastStatusText.isEmpty() || !connected) {
            noticePill.animate().cancel();
            noticePill.setVisibility(View.GONE);
            return;
        }
        noticeDot.setBackground(circle(noticeDotColor(lastStatusText), 0));
        noticeText.setText(lastStatusText);
        if (noticePill.getVisibility() != View.VISIBLE) {
            noticePill.setAlpha(0f);
            noticePill.setVisibility(View.VISIBLE);
        }
        noticePill.animate().cancel();
        noticePill.animate().alpha(1f).setDuration(160).start();
        if (temporary) main.postDelayed(dismissNotice, 2300);
    }

    private void fadeOut(View view) {
        if (view.getVisibility() != View.VISIBLE) return;
        view.animate().cancel();
        view.animate().alpha(0f).setDuration(180).withEndAction(() -> view.setVisibility(View.GONE)).start();
    }

    private void send(String type, JSONObject command) {
        if (!foreground || !connected || !tailnet.hasSocket() || channel == null) return;
        try {
            if (!tailnet.canSend(512_000) || !tailnet.send(ByteString.of(channel.seal(DeviceKeys.combine(new byte[]{0},
                DeviceKeys.utf8(command.put("type", type).toString())))))) throw new IllegalStateException();
        } catch (Exception failure) { disconnect("连接状态异常，请重新连接", true); }
    }

    private void layoutPicture() {
        if (shown == null || stage.getWidth() == 0 || stage.getHeight() == 0 || surface.getWidth() == 0 || surface.getHeight() == 0) return;
        RemoteTouch.Layout layout = RemoteTouch.Layout.fit(stage.getWidth(), stage.getHeight(), shown);
        Matrix transform = new Matrix();
        transform.setValues(new float[]{layout.canvasWidth() / surface.getWidth(), 0, layout.canvasLeft(),
                                        0, layout.canvasHeight() / surface.getHeight(), layout.canvasTop(), 0, 0, 1});
        surface.setTransform(transform);
        surface.setClipBounds(new Rect((int) Math.floor(layout.left()), (int) Math.floor(layout.top()),
            (int) Math.ceil(layout.left() + layout.width()), (int) Math.ceil(layout.top() + layout.height())));
        if (changingOrientation) {
            if (!matchesOrientation(fullWidth, fullHeight) || !matchesOrientation(sentWidth, sentHeight)
                || (layout.width() > layout.height()) != landscape) return;
            changingOrientation = false;
            fadeOut(noticePill);
        }
        touch.layout(layout, false);
    }

    @Override public void tap(double x, double y) {
        if (changingOrientation || shown == null || session == null) return;
        tapRequest = UUID.randomUUID().toString();
        send("tap", fields("session", session, "index", shown.index(), "x", x, "y", y, "request", tapRequest));
    }
    @Override public void scroll(double x, double y, double delta, boolean horizontal) {
        if (changingOrientation || shown == null || session == null || !tailnet.canSend(10_000)) return;
        send("scroll", fields("session", session, "index", shown.index(), "x", x, "y", y, horizontal ? "dx" : "dy", delta));
    }
    @Override public void wake() { if (idle) openWindow(); }

    private void sendShortcut(String shortcut) {
        touch.stop();
        send("shortcut", fields("session", session, "text", shortcut));
    }

    void hidePictureInPicture() { sendShortcut("hide-picture-in-picture"); }

    void toggleTabs() { sendShortcut("toggle-tabs"); }

    private void showSettings() {
        touch.stop();
        var state = new SettingsSheet.State(connected, paired, landscape, invite != null,
                                            device != null && device.hasUnlockPassword());
        new SettingsSheet(this, safe, state).show();
    }

    boolean canAutoUnlock() { return "macos".equals(hostPlatform); }

    String tabsShortcutLabel() { return "windows".equals(hostPlatform) ? "Ctrl + Shift + B" : "⌘ + Shift + B"; }

    void forgetPairing() throws Exception {
        device.forget();
        hostPlatform = "computer";
        preferences.edit().remove("host-platform").apply();
        WirelessDebugBridge.stop(this);
        DiagnosticsBootstrap.disable(this);
        CellularDiagnosticsBridge.stop(this);
        paired = false;
        routeUpdatePending = false;
        invite = null;
    }

    void showUnlockPassword() {
        if (!canAutoUnlock()) { showNotice("请在电脑上完成 Windows 登录或解锁", false); return; }
        EditText entry = new EditText(this);
        entry.setSingleLine(true);
        entry.setImportantForAutofill(View.IMPORTANT_FOR_AUTOFILL_NO);
        entry.setInputType(android.text.InputType.TYPE_CLASS_TEXT | android.text.InputType.TYPE_TEXT_VARIATION_PASSWORD);
        entry.setImeOptions(EditorInfo.IME_FLAG_NO_PERSONALIZED_LEARNING);
        entry.setHint("Mac 用户的锁屏密码");
        FrameLayout field = new FrameLayout(this);
        field.setPadding(dp(22), 0, dp(22), 0);
        field.addView(entry, new FrameLayout.LayoutParams(-1, -2));
        AlertDialog.Builder builder = new AlertDialog.Builder(this)
            .setTitle("Mac 自动解锁")
            .setMessage("输入你平时解锁 Mac 用的密码。密码由这部手机的系统密钥库保护。")
            .setView(field).setPositiveButton("验证并保存", null).setNegativeButton("取消", null);
        if (device.hasUnlockPassword()) builder.setNeutralButton("删除密码", (dialog, which) -> {
            try {
                device.eraseUnlockPassword();
                showNotice("已删除 Mac 锁屏密码", true);
            } catch (Exception failure) { showNotice("密码暂未删除，请重试", true); }
        });
        AlertDialog dialog = builder.create();
        if (dialog.getWindow() != null) dialog.getWindow().addFlags(WindowManager.LayoutParams.FLAG_SECURE);
        dialog.show();
        dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener(view -> {
            android.text.Editable value = entry.getText();
            if (value.length() == 0 || value.length() > 128) {
                entry.setError("请输入 Mac 锁屏密码");
                return;
            }
            byte[] password = new byte[value.length()];
            for (int i = 0; i < password.length; i++) {
                char character = value.charAt(i);
                if (character < 32 || character > 126) {
                    java.util.Arrays.fill(password, (byte) 0);
                    entry.setError("此版本支持英文键盘可输入的密码");
                    return;
                }
                password[i] = (byte) character;
            }
            value.clear();
            dialog.dismiss();
            saveUnlockPassword(password);
        });
        dialog.setOnDismissListener(ignored -> entry.getText().clear());
    }

    private void saveUnlockPassword(byte[] password) {
        if (!foreground || !paired || verification != null) {
            java.util.Arrays.fill(password, (byte) 0);
            return;
        }
        try {
            device.prepareUnlockKey();
            verification = new CancellationSignal();
            new BiometricPrompt.Builder(this).setTitle("验证身份以保存 Mac 密码")
                .setAllowedAuthenticators(BiometricManager.Authenticators.BIOMETRIC_STRONG |
                                          BiometricManager.Authenticators.DEVICE_CREDENTIAL)
                .build().authenticate(verification, getMainExecutor(), new BiometricPrompt.AuthenticationCallback() {
                    @Override public void onAuthenticationSucceeded(BiometricPrompt.AuthenticationResult result) {
                        verification = null;
                        try {
                            if (!foreground || !paired) return;
                            device.saveUnlockPassword(invite, password);
                            showNotice("Mac 锁屏密码已保存 · 下次连接时生效", true);
                        } catch (Exception failure) { showNotice("系统未能保存密码，请重试", true); }
                        finally { java.util.Arrays.fill(password, (byte) 0); }
                    }

                    @Override public void onAuthenticationError(int error, CharSequence message) {
                        verification = null;
                        java.util.Arrays.fill(password, (byte) 0);
                        if (foreground) showNotice("身份验证已取消，密码未保存", true);
                    }
                });
        } catch (Exception failure) {
            verification = null;
            java.util.Arrays.fill(password, (byte) 0);
            showNotice("无法启用密码保存，请确认手机已设置锁屏验证", true);
        }
    }

    void configureOverlayDialog(Dialog dialog) {
        Window w = dialog.getWindow();
        if (w == null) return;
        w.addFlags(WindowManager.LayoutParams.FLAG_SECURE);
        w.setBackgroundDrawable(new ColorDrawable(Color.TRANSPARENT));
        w.setLayout(WindowManager.LayoutParams.MATCH_PARENT, WindowManager.LayoutParams.MATCH_PARENT);
        w.setDecorFitsSystemWindows(false);
        WindowManager.LayoutParams lp = w.getAttributes();
        lp.dimAmount = 0f;
        lp.layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
        w.setAttributes(lp);
    }

    private void showKeyboard() {
        if (!firstFrame || editor == null) return;
        keyboard = true;
        editor.requestFocus();
        editor.post(() -> {
            if (!keyboard || !editor.hasFocus()) return;
            getSystemService(InputMethodManager.class).showSoftInput(editor, InputMethodManager.SHOW_IMPLICIT);
            if (editor.getWindowInsetsController() != null) editor.getWindowInsetsController().show(WindowInsets.Type.ime());
        });
    }
    private void hideKeyboard() {
        if (editor == null || !editor.hasFocus()) return;
        getSystemService(InputMethodManager.class).hideSoftInputFromWindow(editor.getWindowToken(), 0);
        finishEditing();
    }
    private void finishEditing() {
        if (keyboard && session != null) send("keyboard-end", fields("session", session));
        keyboard = false;
        editor.clearFocus();
    }
    private void viewport() {
        if (!connected || !matchesOrientation(fullWidth, fullHeight)) return;
        if (openOnLayout) {
            openWindow();
            return;
        }
        if (session == null || !firstFrame) return;
        boolean typing = keyboard && keyboardBottom > 0;
        int width = typing ? stage.getWidth() : fullWidth, height = typing ? stage.getHeight() : fullHeight;
        if (width < 150 || height < 150 || (width == sentWidth && height == sentHeight && typing == sentKeyboard)) return;
        sentWidth = width; sentHeight = height; sentKeyboard = typing;
        send("viewport", fields("session", session, "width", width, "height", height, "keyboard", typing,
                                "flag", changingOrientation && !typing ? true : null));
    }

    private final class Editor extends EditText {
        Editor() {
            super(MainActivity.this);
            setAlpha(0);
            setFocusableInTouchMode(true);
            setShowSoftInputOnFocus(true);
            setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
            setSingleLine(false);
            setImeOptions(EditorInfo.IME_FLAG_NO_EXTRACT_UI | EditorInfo.IME_FLAG_NO_FULLSCREEN);
            setInputType(android.text.InputType.TYPE_CLASS_TEXT | android.text.InputType.TYPE_TEXT_FLAG_MULTI_LINE);
        }
        @Override public InputConnection onCreateInputConnection(EditorInfo info) {
            InputConnection base = super.onCreateInputConnection(info);
            if (base == null) return null;
            return new InputConnectionWrapper(base, false) {
                private void flush() {
                    String value = getText().toString();
                    if (keyboard && !value.isEmpty() && DeviceKeys.utf8(value).length <= 20000) {
                        send("text", fields("session", session, "text", value));
                    }
                    getText().clear();
                }
                @Override public boolean commitText(CharSequence text, int cursor) {
                    boolean accepted = super.commitText(text, cursor);
                    flush();
                    return accepted;
                }
                @Override public boolean finishComposingText() {
                    boolean accepted = super.finishComposingText();
                    flush();
                    return accepted;
                }
                @Override public boolean deleteSurroundingText(int before, int after) {
                    if (getText().length() > 0) return super.deleteSurroundingText(before, after);
                    if (keyboard && before > 0) send("key", fields("session", session, "text", "delete"));
                    return true;
                }
                @Override public boolean deleteSurroundingTextInCodePoints(int before, int after) {
                    return deleteSurroundingText(before, after);
                }
                @Override public boolean sendKeyEvent(KeyEvent event) {
                    int key = event.getKeyCode();
                    if (keyboard && getText().length() == 0 && (key == KeyEvent.KEYCODE_DEL || key == KeyEvent.KEYCODE_ENTER)) {
                        if (event.getAction() == KeyEvent.ACTION_DOWN) send("key", fields("session", session, "text", key == KeyEvent.KEYCODE_DEL ? "delete" : "return"));
                        return true;
                    }
                    return super.sendKeyEvent(event);
                }
            };
        }
    }

    @Override public void onSurfaceTextureAvailable(SurfaceTexture texture, int width, int height) {
        videoSurface = new Surface(texture);
        if (session != null) video.needsKeyframe = true;
    }
    @Override public void onSurfaceTextureSizeChanged(SurfaceTexture texture, int width, int height) { layoutPicture(); }
    @Override public boolean onSurfaceTextureDestroyed(SurfaceTexture texture) {
        video.close();
        if (videoSurface != null) videoSurface.release();
        videoSurface = null;
        return true;
    }
    @Override public void onSurfaceTextureUpdated(SurfaceTexture texture) {}
}
