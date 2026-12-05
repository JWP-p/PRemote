package app.premote.android;

import android.animation.ValueAnimator;
import android.app.Activity;
import android.content.Intent;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.PorterDuff;
import android.graphics.PorterDuffXfermode;
import android.graphics.RectF;
import android.graphics.Shader;
import android.graphics.Typeface;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.hardware.Camera;
import android.os.Bundle;
import android.os.SystemClock;
import android.view.Gravity;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.WindowInsets;
import android.view.WindowManager;
import android.view.animation.AccelerateDecelerateInterpolator;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.TextView;

import com.google.zxing.BinaryBitmap;
import com.google.zxing.PlanarYUVLuminanceSource;
import com.google.zxing.common.HybridBinarizer;
import com.google.zxing.qrcode.QRCodeReader;

@SuppressWarnings("deprecation")
public final class ScannerActivity extends Activity implements SurfaceHolder.Callback {
    public static final int RESULT_PICK_PHOTO = RESULT_FIRST_USER + 1;

    private Camera camera;
    private long last;
    private boolean completed;
    private ScanOverlayView overlay;
    private FrameLayout topBar;
    private LinearLayout bottomControls;

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_SECURE);
        getWindow().setDecorFitsSystemWindows(false);
        WindowManager.LayoutParams attributes = getWindow().getAttributes();
        attributes.layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
        getWindow().setAttributes(attributes);

        FrameLayout frame = new FrameLayout(this);
        frame.setBackgroundColor(0xFF090B0E);
        setContentView(frame);

        SurfaceView view = new SurfaceView(this);
        frame.addView(view, new FrameLayout.LayoutParams(-1, -1));
        view.getHolder().addCallback(this);

        overlay = new ScanOverlayView();
        frame.addView(overlay, new FrameLayout.LayoutParams(-1, -1));

        topBar = new FrameLayout(this);
        FrameLayout backButton = new FrameLayout(this);
        backButton.setBackground(frostedCircle(0x9C1B1E26, 0x45FFFFFF));
        backButton.setContentDescription("返回");
        backButton.setOnClickListener(v -> finish());
        ImageView backIcon = new ImageView(this);
        backIcon.setImageResource(R.drawable.ic_back);
        backButton.addView(backIcon, new FrameLayout.LayoutParams(dp(20), dp(20), Gravity.CENTER));
        topBar.addView(backButton, new FrameLayout.LayoutParams(dp(40), dp(40), Gravity.START | Gravity.CENTER_VERTICAL));

        TextView title = new TextView(this);
        title.setText("扫码配对");
        title.setTextColor(Color.WHITE);
        title.setTextSize(17);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        topBar.addView(title, new FrameLayout.LayoutParams(-2, -2, Gravity.CENTER));

        FrameLayout.LayoutParams topLp = new FrameLayout.LayoutParams(-1, dp(52), Gravity.TOP);
        frame.addView(topBar, topLp);

        bottomControls = new LinearLayout(this);
        bottomControls.setOrientation(LinearLayout.VERTICAL);
        bottomControls.setGravity(Gravity.CENTER_HORIZONTAL);

        TextView instruction = new TextView(this);
        instruction.setText("将 Mac 上显示的配对二维码置于框内");
        instruction.setTextColor(0xF2FFFFFF);
        instruction.setTextSize(13.5f);
        instruction.setPadding(dp(18), dp(10), dp(18), dp(10));
        instruction.setBackground(frostedPill(0xB4161920, 0x38FFFFFF, 22));
        bottomControls.addView(instruction, new LinearLayout.LayoutParams(-2, -2));

        LinearLayout photoPill = new LinearLayout(this);
        photoPill.setOrientation(LinearLayout.HORIZONTAL);
        photoPill.setGravity(Gravity.CENTER);
        photoPill.setPadding(dp(18), dp(11), dp(20), dp(11));
        photoPill.setBackground(frostedPill(0xCC222630, 0x4AFFFFFF, 24));
        photoPill.setOnClickListener(v -> {
            setResult(RESULT_PICK_PHOTO);
            finish();
        });
        ImageView photoIcon = new ImageView(this);
        Drawable photoDrawable = getDrawable(R.drawable.ic_photo);
        if (photoDrawable != null) {
            photoDrawable = photoDrawable.mutate();
            photoDrawable.setTint(0xF2FFFFFF);
            photoIcon.setImageDrawable(photoDrawable);
        }
        LinearLayout.LayoutParams iconLp = new LinearLayout.LayoutParams(dp(18), dp(18));
        iconLp.rightMargin = dp(8);
        photoPill.addView(photoIcon, iconLp);

        TextView photoLabel = new TextView(this);
        photoLabel.setText("从相册选取二维码");
        photoLabel.setTextColor(Color.WHITE);
        photoLabel.setTextSize(14);
        photoLabel.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
        photoPill.addView(photoLabel);

        LinearLayout.LayoutParams photoLp = new LinearLayout.LayoutParams(-2, -2);
        photoLp.topMargin = dp(18);
        bottomControls.addView(photoPill, photoLp);

        frame.addView(bottomControls, new FrameLayout.LayoutParams(-1, -2, Gravity.BOTTOM | Gravity.CENTER_HORIZONTAL));

        frame.setOnApplyWindowInsetsListener((v, insets) -> {
            android.graphics.Insets safe = insets.getInsets(WindowInsets.Type.systemBars() | WindowInsets.Type.displayCutout());
            FrameLayout.LayoutParams tp = (FrameLayout.LayoutParams) topBar.getLayoutParams();
            tp.topMargin = safe.top + dp(8);
            tp.leftMargin = safe.left + dp(16);
            tp.rightMargin = safe.right + dp(16);
            topBar.setLayoutParams(tp);

            FrameLayout.LayoutParams bp = (FrameLayout.LayoutParams) bottomControls.getLayoutParams();
            bp.bottomMargin = safe.bottom + dp(38);
            bp.leftMargin = safe.left + dp(20);
            bp.rightMargin = safe.right + dp(20);
            bottomControls.setLayoutParams(bp);
            return insets;
        });
        frame.requestApplyInsets();
    }

    private GradientDrawable frostedPill(int fill, int stroke, int radiusDp) {
        GradientDrawable d = new GradientDrawable();
        d.setColor(fill);
        d.setCornerRadius(dp(radiusDp));
        d.setStroke(dp(1), stroke);
        return d;
    }

    private GradientDrawable frostedCircle(int fill, int stroke) {
        GradientDrawable d = new GradientDrawable();
        d.setShape(GradientDrawable.OVAL);
        d.setColor(fill);
        d.setStroke(dp(1), stroke);
        return d;
    }

    private int dp(float v) { return Math.round(v * getResources().getDisplayMetrics().density); }

    @Override public void surfaceCreated(SurfaceHolder holder) {
        try {
            camera = Camera.open();
            camera.setDisplayOrientation(90);
            Camera.Parameters params = camera.getParameters();
            if (params.getSupportedFocusModes().contains(Camera.Parameters.FOCUS_MODE_CONTINUOUS_PICTURE)) {
                params.setFocusMode(Camera.Parameters.FOCUS_MODE_CONTINUOUS_PICTURE);
                camera.setParameters(params);
            }
            Camera.Size size = camera.getParameters().getPreviewSize();
            camera.setPreviewDisplay(holder);
            camera.setPreviewCallback((bytes, source) -> scan(bytes, size.width, size.height));
            camera.startPreview();
        } catch (Exception unavailable) {
            release();
            android.widget.Toast.makeText(this, "暂时无法启动相机，可从相册选取二维码。", android.widget.Toast.LENGTH_LONG).show();
            finish();
        }
    }

    private void scan(byte[] pixels, int width, int height) {
        long current = SystemClock.uptimeMillis();
        if (completed || current - last < 130) return;
        last = current;
        try {
            String data = new QRCodeReader().decode(new BinaryBitmap(new HybridBinarizer(
                new PlanarYUVLuminanceSource(pixels, width, height, 0, 0, width, height, false)))).getText();
            if (data.startsWith("PRemote2:")) {
                completed = true;
                setResult(RESULT_OK, new Intent().putExtra(Intent.EXTRA_TEXT, data));
                finish();
            }
        } catch (com.google.zxing.ReaderException ignored) {}
    }

    private void release() {
        if (camera != null) {
            camera.setPreviewCallback(null);
            camera.release();
            camera = null;
        }
    }

    @Override public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {}
    @Override public void surfaceDestroyed(SurfaceHolder holder) { release(); }
    @Override protected void onStart() {
        super.onStart();
        if (overlay != null) overlay.startBeam();
    }
    @Override protected void onStop() {
        if (overlay != null) overlay.stopBeam();
        release();
        super.onStop();
    }

    private final class ScanOverlayView extends View {
        private final Paint scrimPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint clearPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint borderPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint cornerPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint beamPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final RectF box = new RectF();
        private ValueAnimator animator;
        private float progress = 0f;

        ScanOverlayView() {
            super(ScannerActivity.this);
            setLayerType(LAYER_TYPE_SOFTWARE, null);
            scrimPaint.setColor(0x9607090D);
            clearPaint.setXfermode(new PorterDuffXfermode(PorterDuff.Mode.CLEAR));
            borderPaint.setStyle(Paint.Style.STROKE);
            borderPaint.setStrokeWidth(dp(1));
            borderPaint.setColor(0x45FFFFFF);
            cornerPaint.setStyle(Paint.Style.STROKE);
            cornerPaint.setStrokeWidth(dp(3.2f));
            cornerPaint.setStrokeCap(Paint.Cap.ROUND);
            cornerPaint.setStrokeJoin(Paint.Join.ROUND);
            cornerPaint.setColor(0xFFF5F7FA);
        }

        void startBeam() {
            stopBeam();
            animator = ValueAnimator.ofFloat(0f, 1f);
            animator.setDuration(2200);
            animator.setRepeatCount(ValueAnimator.INFINITE);
            animator.setRepeatMode(ValueAnimator.REVERSE);
            animator.setInterpolator(new AccelerateDecelerateInterpolator());
            animator.addUpdateListener(a -> {
                progress = (float) a.getAnimatedValue();
                invalidate();
            });
            animator.start();
        }

        void stopBeam() {
            if (animator != null) {
                animator.cancel();
                animator = null;
            }
        }

        @Override protected void onDraw(Canvas canvas) {
            int w = getWidth(), h = getHeight();
            if (w <= 0 || h <= 0) return;
            float side = Math.min(dp(256), w * 0.72f);
            float left = (w - side) / 2f;
            float top = (h - side) * 0.43f;
            float r = dp(24);
            box.set(left, top, left + side, top + side);

            canvas.drawRect(0, 0, w, h, scrimPaint);
            canvas.drawRoundRect(box, r, r, clearPaint);
            canvas.drawRoundRect(box, r, r, borderPaint);

            // Subtle Apple System Blue titanium scan beam
            float beamY = top + dp(20) + (side - dp(40)) * progress;
            beamPaint.setShader(new LinearGradient(left + dp(18), beamY, left + side - dp(18), beamY,
                new int[]{0x000A84FF, 0xD80A84FF, 0xFF7EC2FF, 0xD80A84FF, 0x000A84FF},
                new float[]{0f, 0.25f, 0.5f, 0.75f, 1f}, Shader.TileMode.CLAMP));
            beamPaint.setStrokeWidth(dp(2));
            canvas.drawLine(left + dp(18), beamY, left + side - dp(18), beamY, beamPaint);

            // Crisp corner brackets
            float arm = dp(22);
            float inset = dp(1);
            RectF arc = new RectF();
            // Top-left
            arc.set(left + inset, top + inset, left + inset + r * 2, top + inset + r * 2);
            canvas.drawArc(arc, 180, 90, false, cornerPaint);
            canvas.drawLine(left + inset + r, top + inset, left + inset + r + arm * 0.55f, top + inset, cornerPaint);
            canvas.drawLine(left + inset, top + inset + r, left + inset, top + inset + r + arm * 0.55f, cornerPaint);
            // Top-right
            arc.set(left + side - inset - r * 2, top + inset, left + side - inset, top + inset + r * 2);
            canvas.drawArc(arc, 270, 90, false, cornerPaint);
            canvas.drawLine(left + side - inset - r - arm * 0.55f, top + inset, left + side - inset - r, top + inset, cornerPaint);
            canvas.drawLine(left + side - inset, top + inset + r, left + side - inset, top + inset + r + arm * 0.55f, cornerPaint);
            // Bottom-left
            arc.set(left + inset, top + side - inset - r * 2, left + inset + r * 2, top + side - inset);
            canvas.drawArc(arc, 90, 90, false, cornerPaint);
            canvas.drawLine(left + inset + r, top + side - inset, left + inset + r + arm * 0.55f, top + side - inset, cornerPaint);
            canvas.drawLine(left + inset, top + side - inset - r - arm * 0.55f, left + inset, top + side - inset - r, cornerPaint);
            // Bottom-right
            arc.set(left + side - inset - r * 2, top + side - inset - r * 2, left + side - inset, top + side - inset);
            canvas.drawArc(arc, 0, 90, false, cornerPaint);
            canvas.drawLine(left + side - inset - r - arm * 0.55f, top + side - inset, left + side - inset - r, top + side - inset, cornerPaint);
            canvas.drawLine(left + side - inset, top + side - inset - r - arm * 0.55f, left + side - inset, top + side - inset - r, cornerPaint);
        }
    }
}
