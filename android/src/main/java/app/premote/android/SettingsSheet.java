package app.premote.android;

import android.app.Dialog;
import android.graphics.Color;
import android.graphics.Insets;
import android.graphics.Typeface;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.view.Gravity;
import android.view.View;
import android.view.Window;
import android.view.animation.DecelerateInterpolator;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

final class SettingsSheet {
    record State(boolean connected, boolean paired, boolean landscape,
                 boolean hasInvitation, boolean hasUnlockPassword) {}

    private final MainActivity activity;
    private final Insets safe;
    private final State state;

    SettingsSheet(MainActivity activity, Insets safe, State state) {
        this.activity = activity;
        this.safe = safe;
        this.state = state;
    }

    void show() {
        MainActivity.Palette p = activity.palette();
        Dialog sheetDialog = new Dialog(activity);
        sheetDialog.requestWindowFeature(Window.FEATURE_NO_TITLE);

        FrameLayout scrim = new FrameLayout(activity);
        scrim.setBackgroundColor(0x7A000000);
        scrim.setAlpha(0f);
        scrim.setOnClickListener(v -> sheetDialog.dismiss());

        LinearLayout sheet = new LinearLayout(activity);
        sheet.setOrientation(LinearLayout.VERTICAL);
        GradientDrawable sheetBg = new GradientDrawable();
        sheetBg.setColor(p.sheetFill);
        float r = activity.dp(28);
        sheetBg.setCornerRadii(new float[]{r, r, r, r, 0, 0, 0, 0});
        sheetBg.setStroke(activity.dp(1), p.cardStroke);
        sheet.setBackground(sheetBg);
        sheet.setElevation(activity.dp(18));
        sheet.setPadding(activity.dp(20) + safe.left, activity.dp(10), activity.dp(20) + safe.right, activity.dp(22) + safe.bottom);
        sheet.setOnClickListener(v -> {});

        // Grab handle
        View handle = new View(activity);
        handle.setBackground(activity.frostedGlass(p.textTertiary & 0x66FFFFFF, 0, 3));
        LinearLayout.LayoutParams hLp = new LinearLayout.LayoutParams(activity.dp(38), activity.dp(4));
        hLp.gravity = Gravity.CENTER_HORIZONTAL;
        hLp.bottomMargin = activity.dp(16);
        sheet.addView(handle, hLp);

        // Header row
        LinearLayout header = new LinearLayout(activity);
        header.setOrientation(LinearLayout.HORIZONTAL);
        header.setGravity(Gravity.CENTER_VERTICAL);

        ImageView badge = new ImageView(activity);
        badge.setImageResource(R.drawable.ic_brand_badge);
        LinearLayout.LayoutParams bLp = new LinearLayout.LayoutParams(activity.dp(34), activity.dp(34));
        bLp.rightMargin = activity.dp(11);
        header.addView(badge, bLp);

        LinearLayout hTexts = new LinearLayout(activity);
        hTexts.setOrientation(LinearLayout.VERTICAL);
        TextView hTitle = new TextView(activity);
        hTitle.setText("PRemote 设置");
        hTitle.setTextColor(p.textPrimary);
        hTitle.setTextSize(17);
        hTitle.setTypeface(Typeface.DEFAULT_BOLD);
        hTexts.addView(hTitle);

        TextView hSub = new TextView(activity);
        hSub.setText(state.connected() ? "已与电脑建立端到端加密连接" : "已与电脑安全配对");
        hSub.setTextColor(p.textSecondary);
        hSub.setTextSize(12);
        hTexts.addView(hSub);
        header.addView(hTexts, new LinearLayout.LayoutParams(0, -2, 1f));

        // Status pill
        LinearLayout statusChip = new LinearLayout(activity);
        statusChip.setOrientation(LinearLayout.HORIZONTAL);
        statusChip.setGravity(Gravity.CENTER_VERTICAL);
        statusChip.setPadding(activity.dp(10), activity.dp(5), activity.dp(10), activity.dp(5));
        statusChip.setBackground(activity.frostedGlass(state.connected() ? p.emeraldSoft : p.accentSoft, 0, 14));
        View sDot = new View(activity);
        sDot.setBackground(activity.circle(state.connected() ? p.emerald : p.accent, 0));
        LinearLayout.LayoutParams sdLp = new LinearLayout.LayoutParams(activity.dp(6), activity.dp(6));
        sdLp.rightMargin = activity.dp(6);
        statusChip.addView(sDot, sdLp);
        TextView sText = new TextView(activity);
        sText.setText(state.connected() ? "在线" : "已绑定");
        sText.setTextColor(state.connected() ? p.emerald : p.accent);
        sText.setTextSize(11.5f);
        sText.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
        statusChip.addView(sText);
        header.addView(statusChip);

        LinearLayout.LayoutParams hdrLp = new LinearLayout.LayoutParams(-1, -2);
        hdrLp.bottomMargin = activity.dp(18);
        sheet.addView(header, hdrLp);

        TextView direction = new TextView(activity);
        direction.setText("显示方向");
        direction.setTextColor(p.textPrimary);
        direction.setTextSize(15);
        direction.setTypeface(Typeface.DEFAULT_BOLD);
        sheet.addView(direction);
        LinearLayout choices = new LinearLayout(activity);
        LinearLayout.LayoutParams choicesLp = new LinearLayout.LayoutParams(-1, -2);
        choicesLp.topMargin = activity.dp(8);
        choicesLp.bottomMargin = activity.dp(12);
        choices.addView(orientationChoice(p, sheetDialog, "竖屏", false),
                        new LinearLayout.LayoutParams(0, activity.dp(46), 1));
        LinearLayout.LayoutParams horizontalLp = new LinearLayout.LayoutParams(0, activity.dp(46), 1);
        horizontalLp.leftMargin = activity.dp(8);
        choices.addView(orientationChoice(p, sheetDialog, "横屏", true), horizontalLp);
        sheet.addView(choices, choicesLp);

        // Window and session controls
        if (state.connected()) {
            LinearLayout sessionGroup = new LinearLayout(activity);
            sessionGroup.setOrientation(LinearLayout.VERTICAL);
            sessionGroup.setBackground(activity.frostedGlass(p.cardFill, p.cardStroke, 18));

            sessionGroup.addView(sheetRow(p, R.drawable.ic_sidebar, p.accent, p.accentSoft,
                "显示／隐藏标签页", activity.tabsShortcutLabel(), false, () -> {
                    sheetDialog.dismiss();
                    activity.toggleTabs();
                }));

            sessionGroup.addView(sheetRow(p, R.drawable.ic_close_floating_window, p.accent, p.accentSoft,
                "隐藏画中画", "收起当前 Codex 聊天的电脑使用预览", false, () -> {
                    sheetDialog.dismiss();
                    activity.hidePictureInPicture();
                }));

            sessionGroup.addView(sheetRow(p, R.drawable.ic_window_reset, p.accent, p.accentSoft,
                "恢复标准窗口尺寸", "按当前显示方向调整电脑上的 Codex 专用窗", false, () -> {
                    sheetDialog.dismiss();
                    activity.resetWindowSize();
                }));

            View div = new View(activity);
            div.setBackgroundColor(p.divider);
            LinearLayout.LayoutParams dLp = new LinearLayout.LayoutParams(-1, activity.dp(1));
            dLp.leftMargin = activity.dp(58);
            sessionGroup.addView(div, dLp);

            sessionGroup.addView(sheetRow(p, R.drawable.ic_disconnect, p.amber, 0x1FFF9F0A,
                "断开本次连接", "立即停止传屏，电脑后台任务不受影响", false, () -> {
                    sheetDialog.dismiss();
                    activity.disconnect("已断开连接", true);
                }));

            LinearLayout.LayoutParams g1Lp = new LinearLayout.LayoutParams(-1, -2);
            g1Lp.bottomMargin = activity.dp(12);
            sheet.addView(sessionGroup, g1Lp);
        }

        // Device settings
        if (state.paired()) {
            LinearLayout securityGroup = new LinearLayout(activity);
            securityGroup.setOrientation(LinearLayout.VERTICAL);
            securityGroup.setBackground(activity.frostedGlass(p.cardFill, p.cardStroke, 18));

            if (state.hasInvitation()) {
                securityGroup.addView(sheetRow(p, R.drawable.ic_qr_scan, p.accent, p.accentSoft,
                    "更新连接二维码", "Tailscale 私网 · 扫码更新地址",
                    false, () -> { sheetDialog.dismiss(); activity.scanCamera(); }));
            }

            if (activity.canAutoUnlock()) {
                securityGroup.addView(sheetRow(p, R.drawable.ic_window_reset, p.accent, p.accentSoft,
                    "Mac 锁屏密码", state.hasUnlockPassword() ? "已保存 · 可修改或删除" : "验证手机身份后自动解锁 Mac",
                    false, () -> { sheetDialog.dismiss(); activity.showUnlockPassword(); }));
            }

            securityGroup.addView(sheetRow(p, R.drawable.ic_unlink, p.coral, p.coralSoft,
                "解除设备配对", "清除本机配对密钥，下次使用需重新扫码绑定", true, () -> showUnbindConfirmation(sheetDialog)));

            LinearLayout.LayoutParams g2Lp = new LinearLayout.LayoutParams(-1, -2);
            g2Lp.bottomMargin = activity.dp(16);
            sheet.addView(securityGroup, g2Lp);
        }

        LinearLayout doneBtn = activity.secondaryGlassButton(p, 0, "完成", sheetDialog::dismiss);
        sheet.addView(doneBtn, new LinearLayout.LayoutParams(-1, activity.dp(46)));

        ScrollView settingsScroll = new ScrollView(activity);
        settingsScroll.setElevation(activity.dp(18));
        settingsScroll.addView(sheet, new ScrollView.LayoutParams(-1, -2));
        FrameLayout.LayoutParams settingsLp = new FrameLayout.LayoutParams(-1, -2, Gravity.BOTTOM);
        settingsLp.topMargin = safe.top + activity.dp(12);
        scrim.addView(settingsScroll, settingsLp);
        sheetDialog.setContentView(scrim);
        activity.configureOverlayDialog(sheetDialog);
        sheetDialog.show();

        settingsScroll.setTranslationY(activity.dp(260));
        scrim.animate().alpha(1f).setDuration(200).start();
        settingsScroll.animate().translationY(0f).setDuration(260).setInterpolator(new DecelerateInterpolator(2.0f)).start();
    }

    private LinearLayout orientationChoice(MainActivity.Palette p, Dialog dialog, String title, boolean horizontal) {
        boolean selected = state.landscape() == horizontal;
        LinearLayout choice = activity.secondaryGlassButton(p, 0, title, () -> {
            if (state.landscape() == horizontal) return;
            dialog.dismiss();
            activity.changeOrientation(horizontal);
        });
        choice.setSelected(selected);
        if (selected) choice.setBackground(activity.frostedGlass(p.accentSoft, p.accent, 14));
        return choice;
    }

    private LinearLayout sheetRow(MainActivity.Palette p, int iconRes, int iconTint, int badgeBg,
                                  String title, String subtitle, boolean destructive, Runnable action) {
        LinearLayout row = new LinearLayout(activity);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setPadding(activity.dp(14), activity.dp(14), activity.dp(14), activity.dp(14));

        FrameLayout iconBox = new FrameLayout(activity);
        iconBox.setBackground(activity.frostedGlass(badgeBg, 0, 10));
        ImageView iv = new ImageView(activity);
        Drawable d = activity.getDrawable(iconRes);
        if (d != null) {
            d = d.mutate();
            d.setTint(iconTint);
            iv.setImageDrawable(d);
        }
        iconBox.addView(iv, new FrameLayout.LayoutParams(activity.dp(18), activity.dp(18), Gravity.CENTER));
        LinearLayout.LayoutParams ibLp = new LinearLayout.LayoutParams(activity.dp(34), activity.dp(34));
        ibLp.rightMargin = activity.dp(12);
        row.addView(iconBox, ibLp);

        LinearLayout texts = new LinearLayout(activity);
        texts.setOrientation(LinearLayout.VERTICAL);
        TextView tvTitle = new TextView(activity);
        tvTitle.setText(title);
        tvTitle.setTextColor(destructive ? p.coral : p.textPrimary);
        tvTitle.setTextSize(15);
        tvTitle.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
        texts.addView(tvTitle);

        TextView tvSub = new TextView(activity);
        tvSub.setText(subtitle);
        tvSub.setTextColor(p.textSecondary);
        tvSub.setTextSize(12);
        LinearLayout.LayoutParams sLp = new LinearLayout.LayoutParams(-2, -2);
        sLp.topMargin = activity.dp(2);
        texts.addView(tvSub, sLp);
        row.addView(texts, new LinearLayout.LayoutParams(0, -2, 1f));

        ImageView chev = new ImageView(activity);
        Drawable cd = activity.getDrawable(R.drawable.ic_chevron_right);
        if (cd != null) {
            cd = cd.mutate();
            cd.setTint(p.textTertiary);
            chev.setImageDrawable(cd);
        }
        row.addView(chev, new LinearLayout.LayoutParams(activity.dp(16), activity.dp(16)));

        row.setOnClickListener(v -> action.run());
        activity.attachPressScale(row, 0.985f);
        return row;
    }

    private void showUnbindConfirmation(Dialog parentSheet) {
        MainActivity.Palette p = activity.palette();
        Dialog confirm = new Dialog(activity);
        confirm.requestWindowFeature(Window.FEATURE_NO_TITLE);

        FrameLayout scrim = new FrameLayout(activity);
        scrim.setBackgroundColor(0x88000000);
        scrim.setPadding(activity.dp(28), activity.dp(24), activity.dp(28), activity.dp(24));
        scrim.setOnClickListener(v -> confirm.dismiss());

        LinearLayout card = new LinearLayout(activity);
        card.setOrientation(LinearLayout.VERTICAL);
        card.setPadding(activity.dp(22), activity.dp(22), activity.dp(22), activity.dp(18));
        card.setBackground(activity.frostedGlass(p.sheetFill, p.cardStroke, 24));
        card.setElevation(activity.dp(18));
        card.setOnClickListener(v -> {});

        TextView title = new TextView(activity);
        title.setText("解除这部手机的配对？");
        title.setTextColor(p.textPrimary);
        title.setTextSize(17.5f);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        card.addView(title);

        TextView message = new TextView(activity);
        message.setText("将清除本机保存的加密凭据。请同时在电脑端 PRemote 中解除绑定，再重新扫码配对。");
        message.setTextColor(p.textSecondary);
        message.setTextSize(13.5f);
        message.setLineSpacing(activity.dp(3), 1f);
        LinearLayout.LayoutParams mLp = new LinearLayout.LayoutParams(-1, -2);
        mLp.topMargin = activity.dp(8);
        mLp.bottomMargin = activity.dp(20);
        card.addView(message, mLp);

        LinearLayout actions = new LinearLayout(activity);
        actions.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout keep = activity.secondaryGlassButton(p, 0, "保留配对", confirm::dismiss);
        LinearLayout.LayoutParams kLp = new LinearLayout.LayoutParams(0, activity.dp(44), 1f);
        kLp.rightMargin = activity.dp(6);
        actions.addView(keep, kLp);

        LinearLayout remove = new LinearLayout(activity);
        remove.setOrientation(LinearLayout.HORIZONTAL);
        remove.setGravity(Gravity.CENTER);
        remove.setBackground(activity.frostedGlass(p.coral, 0x30FFFFFF, 22));
        TextView rText = new TextView(activity);
        rText.setText("确认解除");
        rText.setTextColor(Color.WHITE);
        rText.setTextSize(14.5f);
        rText.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
        remove.addView(rText);
        remove.setOnClickListener(v -> {
            try {
                activity.forgetPairing();
                confirm.dismiss();
                parentSheet.dismiss();
                activity.disconnect("已解除设备配对", true);
            } catch (Exception failure) {
                confirm.dismiss();
                activity.showNotice("未能清除本机加密凭据", false);
            }
        });
        activity.attachPressScale(remove, 0.97f);
        LinearLayout.LayoutParams rmLp = new LinearLayout.LayoutParams(0, activity.dp(44), 1f);
        rmLp.leftMargin = activity.dp(6);
        actions.addView(remove, rmLp);

        card.addView(actions, new LinearLayout.LayoutParams(-1, -2));
        scrim.addView(card, new FrameLayout.LayoutParams(-1, -2, Gravity.CENTER));
        confirm.setContentView(scrim);
        activity.configureOverlayDialog(confirm);
        confirm.show();
    }
}
