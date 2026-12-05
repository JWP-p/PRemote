#pragma once

#include "host_win.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>

#include <memory>
#include <string>
#include <vector>

namespace premote {

class PanelWindow {
public:
    explicit PanelWindow(HostWin& host);
    ~PanelWindow();

    bool create(HINSTANCE inst, bool start_minimized);
    HWND hwnd() const { return hwnd_; }
    void show_and_focus();

private:
    enum class ActionId {
        None = 0,
        OpenSettings,
        CloseSettings,
        LoginTailnet,
        GenerateInvite,
        CopyInvite,
        CloseInvite,
        ApprovePairing,
        DeclinePairing,
        TogglePause,
        ToggleAutoStart,
        ToggleWatchdog,
        TogglePreventSleep,
        ForgetPhone,
    };

    struct HitRegion {
        Gdiplus::RectF rect;
        ActionId action = ActionId::None;
    };

    static LRESULT CALLBACK wnd_proc_thunk(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT handle_message(UINT msg, WPARAM wp, LPARAM lp);

    void apply_dwm_theme();
    bool detect_dark_mode() const;
    void load_brand_bitmap();
    void setup_tray();
    void remove_tray();
    void show_tray_menu();
    void handle_action(ActionId action);
    void show_pairing_dialog();
    void copy_to_clipboard(const std::string& utf8);
    void paint(HDC hdc);
    void update_window_height_for_state(const HostSnapshot& snap);

    HostWin& host_;
    HINSTANCE inst_ = nullptr;
    HWND hwnd_ = nullptr;
    HICON app_icon_ = nullptr;
    std::unique_ptr<Gdiplus::Bitmap> brand_bmp_;

    bool dark_ = false;
    bool showing_settings_ = false;
    bool copied_banner_ = false;
    DWORD copied_until_tick_ = 0;
    bool quitting_ = false;
    double dpi_scale_ = 1.0;
    float pulse_phase_ = 0.0f;
    ActionId hover_action_ = ActionId::None;
    ActionId pressed_action_ = ActionId::None;
    std::vector<HitRegion> hits_;
};

} // namespace premote
