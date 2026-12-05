#include "panel_win.hpp"
#include "../Resources/resource.h"

#include <dwmapi.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <wtsapi32.h>

#include <algorithm>
#include <cmath>

namespace premote {

namespace {

constexpr UINT WM_APP_STATE = WM_APP + 1;
constexpr UINT WM_APP_TRAY = WM_APP + 2;
constexpr UINT WM_APP_SHOW_EXISTING = WM_APP + 3;
constexpr UINT_PTR kTimerTick = 1;
constexpr UINT_PTR kTimerPulse = 2;
constexpr UINT_PTR kTimerTransport = 3;
constexpr UINT kTrayIconId = 1;

constexpr UINT kCmdTrayOpen = 2001;
constexpr UINT kCmdTrayTogglePause = 2002;
constexpr UINT kCmdTrayQuit = 2003;

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef DWMWA_SYSTEMBACKDROP_TYPE
#define DWMWA_SYSTEMBACKDROP_TYPE 38
#endif
#ifndef DWMWCP_ROUND
#define DWMWCP_ROUND 2
#endif
#ifndef DWMSBT_MAINWINDOW
#define DWMSBT_MAINWINDOW 2
#endif

std::wstring utf8_to_w(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

void add_rounded_rect(Gdiplus::GraphicsPath& path, const Gdiplus::RectF& r, float radius) {
    float d = std::min({radius * 2.0f, r.Width, r.Height});
    if (d <= 0.1f) {
        path.AddRectangle(r);
        return;
    }
    path.AddArc(r.X, r.Y, d, d, 180, 90);
    path.AddArc(r.X + r.Width - d, r.Y, d, d, 270, 90);
    path.AddArc(r.X + r.Width - d, r.Y + r.Height - d, d, d, 0, 90);
    path.AddArc(r.X, r.Y + r.Height - d, d, d, 90, 90);
    path.CloseFigure();
}

void fill_rounded(Gdiplus::Graphics& g, const Gdiplus::RectF& r, float radius, const Gdiplus::Brush& br) {
    Gdiplus::GraphicsPath p;
    add_rounded_rect(p, r, radius);
    g.FillPath(&br, &p);
}

void stroke_rounded(Gdiplus::Graphics& g, const Gdiplus::RectF& r, float radius, const Gdiplus::Pen& pen) {
    Gdiplus::GraphicsPath p;
    add_rounded_rect(p, r, radius);
    g.DrawPath(&pen, &p);
}

struct ThemeColors {
    Gdiplus::Color bg_top;
    Gdiplus::Color bg_bot;
    Gdiplus::Color card_fill;
    Gdiplus::Color card_border_top;
    Gdiplus::Color card_border_bot;
    Gdiplus::Color glass_fill;
    Gdiplus::Color glass_hover;
    Gdiplus::Color glass_press;
    Gdiplus::Color hairline;
    Gdiplus::Color text_primary;
    Gdiplus::Color text_secondary;
    Gdiplus::Color text_tertiary;
    Gdiplus::Color accent;
    Gdiplus::Color accent_dark;
    Gdiplus::Color emerald;
    Gdiplus::Color amber;
    Gdiplus::Color coral;
    Gdiplus::Color box_fill;

    static ThemeColors for_mode(bool dark) {
        if (dark) {
            return {
                Gdiplus::Color(255, 22, 24, 30),
                Gdiplus::Color(255, 14, 16, 21),
                Gdiplus::Color(225, 30, 33, 41),
                Gdiplus::Color(58, 255, 255, 255),
                Gdiplus::Color(16, 255, 255, 255),
                Gdiplus::Color(26, 255, 255, 255),
                Gdiplus::Color(40, 255, 255, 255),
                Gdiplus::Color(54, 255, 255, 255),
                Gdiplus::Color(28, 255, 255, 255),
                Gdiplus::Color(255, 244, 245, 248),
                Gdiplus::Color(255, 154, 160, 171),
                Gdiplus::Color(255, 108, 114, 126),
                Gdiplus::Color(255, 10, 132, 255),
                Gdiplus::Color(255, 0, 112, 232),
                Gdiplus::Color(255, 48, 209, 88),
                Gdiplus::Color(255, 255, 159, 10),
                Gdiplus::Color(255, 255, 69, 58),
                Gdiplus::Color(255, 38, 42, 52),
            };
        }
        return {
            Gdiplus::Color(255, 245, 247, 251),
            Gdiplus::Color(255, 231, 235, 243),
            Gdiplus::Color(232, 255, 255, 255),
            Gdiplus::Color(250, 255, 255, 255),
            Gdiplus::Color(24, 0, 0, 0),
            Gdiplus::Color(215, 255, 255, 255),
            Gdiplus::Color(245, 255, 255, 255),
            Gdiplus::Color(255, 238, 241, 247),
            Gdiplus::Color(20, 0, 0, 0),
            Gdiplus::Color(255, 18, 20, 25),
            Gdiplus::Color(255, 104, 110, 122),
            Gdiplus::Color(255, 146, 152, 164),
            Gdiplus::Color(255, 0, 122, 255),
            Gdiplus::Color(255, 0, 102, 224),
            Gdiplus::Color(255, 40, 205, 65),
            Gdiplus::Color(255, 244, 145, 0),
            Gdiplus::Color(255, 255, 59, 48),
            Gdiplus::Color(255, 250, 251, 254),
        };
    }
};

} // namespace

PanelWindow::PanelWindow(HostWin& host) : host_(host) {}

PanelWindow::~PanelWindow() {
    remove_tray();
    if (hwnd_) WTSUnRegisterSessionNotification(hwnd_);
}

bool PanelWindow::detect_dark_mode() const {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                      0, KEY_READ, &key) != ERROR_SUCCESS) {
        return false;
    }
    DWORD val = 1;
    DWORD sz = sizeof(val);
    RegQueryValueExW(key, L"AppsUseLightTheme", nullptr, nullptr, reinterpret_cast<LPBYTE>(&val), &sz);
    RegCloseKey(key);
    return val == 0;
}

void PanelWindow::apply_dwm_theme() {
    if (!hwnd_) return;
    dark_ = detect_dark_mode();
    BOOL dark_attr = dark_ ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd_, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark_attr, sizeof(dark_attr));
    DWORD corner = DWMWCP_ROUND;
    DwmSetWindowAttribute(hwnd_, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));
    DWORD backdrop = DWMSBT_MAINWINDOW;
    DwmSetWindowAttribute(hwnd_, DWMWA_SYSTEMBACKDROP_TYPE, &backdrop, sizeof(backdrop));
}

void PanelWindow::load_brand_bitmap() {
    HRSRC res = FindResourceW(inst_, MAKEINTRESOURCEW(IDR_BRAND_PNG), RT_RCDATA);
    if (!res) return;
    HGLOBAL mem = LoadResource(inst_, res);
    if (!mem) return;
    DWORD sz = SizeofResource(inst_, res);
    const BYTE* ptr = static_cast<const BYTE*>(LockResource(mem));
    if (!ptr || sz == 0) return;

    IStream* stream = SHCreateMemStream(ptr, sz);
    if (!stream) return;
    auto bmp = std::unique_ptr<Gdiplus::Bitmap>(Gdiplus::Bitmap::FromStream(stream));
    stream->Release();
    if (bmp && bmp->GetLastStatus() == Gdiplus::Ok) {
        brand_bmp_ = std::move(bmp);
    }
}

bool PanelWindow::create(HINSTANCE inst, bool start_minimized) {
    inst_ = inst;
    app_icon_ = static_cast<HICON>(LoadImageW(inst, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON, 0, 0, LR_DEFAULTSIZE));
    load_brand_bitmap();

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = wnd_proc_thunk;
    wc.hInstance = inst;
    wc.hIcon = app_icon_;
    wc.hIconSm = app_icon_;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"PRemoteTitaniumWindowClass";
    RegisterClassExW(&wc);

    HDC hdc = GetDC(nullptr);
    dpi_scale_ = static_cast<double>(GetDeviceCaps(hdc, LOGPIXELSX)) / 96.0;
    ReleaseDC(nullptr, hdc);

    int cw = static_cast<int>(std::lround(456.0 * dpi_scale_));
    int ch = static_cast<int>(std::lround(430.0 * dpi_scale_));
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT wr{0, 0, cw, ch};
    AdjustWindowRectEx(&wr, style, FALSE, 0);

    int screen_w = GetSystemMetrics(SM_CXSCREEN);
    int screen_h = GetSystemMetrics(SM_CYSCREEN);
    int win_w = wr.right - wr.left;
    int win_h = wr.bottom - wr.top;
    int x = (screen_w - win_w) / 2;
    int y = (screen_h - win_h) / 2;

    hwnd_ = CreateWindowExW(
        0, wc.lpszClassName, L"PRemote",
        style, x, y, win_w, win_h,
        nullptr, nullptr, inst, this);
    if (!hwnd_) return false;

    apply_dwm_theme();
    WTSRegisterSessionNotification(hwnd_, NOTIFY_FOR_THIS_SESSION);
    setup_tray();

    host_.on_state_changed = [this]() {
        if (hwnd_) PostMessageW(hwnd_, WM_APP_STATE, 0, 0);
    };
    host_.start();

    SetTimer(hwnd_, kTimerTick, 400, nullptr);
    SetTimer(hwnd_, kTimerPulse, 60, nullptr);
    SetTimer(hwnd_, kTimerTransport, 15, nullptr);

    if (!start_minimized) {
        ShowWindow(hwnd_, SW_SHOW);
        UpdateWindow(hwnd_);
    }
    return true;
}

void PanelWindow::show_and_focus() {
    if (!hwnd_) return;
    ShowWindow(hwnd_, SW_RESTORE);
    ShowWindow(hwnd_, SW_SHOW);
    SetForegroundWindow(hwnd_);
}

void PanelWindow::setup_tray() {
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = kTrayIconId;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = WM_APP_TRAY;
    nid.hIcon = app_icon_;
    wcsncpy(nid.szTip, L"PRemote · Codex 专属远控主机", ARRAYSIZE(nid.szTip) - 1);
    Shell_NotifyIconW(NIM_ADD, &nid);
}

void PanelWindow::remove_tray() {
    if (!hwnd_) return;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = kTrayIconId;
    Shell_NotifyIconW(NIM_DELETE, &nid);
}

void PanelWindow::show_tray_menu() {
    auto snap = host_.snapshot();
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, kCmdTrayOpen, L"打开 PRemote");
    if (snap.has_identity) {
        AppendMenuW(menu, MF_STRING, kCmdTrayTogglePause, snap.paused ? L"恢复远控连接" : L"暂停远控");
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kCmdTrayQuit, L"退出 PRemote");

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd_);
    UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, hwnd_, nullptr);
    DestroyMenu(menu);

    if (cmd == kCmdTrayOpen) {
        show_and_focus();
    } else if (cmd == kCmdTrayTogglePause) {
        host_.set_paused(!snap.paused);
    } else if (cmd == kCmdTrayQuit) {
        quitting_ = true;
        VaultStore::signal_clean_exit();
        DestroyWindow(hwnd_);
    }
}

void PanelWindow::copy_to_clipboard(const std::string& utf8) {
    if (utf8.empty()) return;
    std::wstring w = utf8_to_w(utf8);
    if (!OpenClipboard(hwnd_)) return;
    EmptyClipboard();
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, (w.size() + 1) * sizeof(wchar_t));
    if (mem) {
        void* p = GlobalLock(mem);
        if (p) {
            memcpy(p, w.c_str(), (w.size() + 1) * sizeof(wchar_t));
            GlobalUnlock(mem);
            SetClipboardData(CF_UNICODETEXT, mem);
        } else {
            GlobalFree(mem);
        }
    }
    CloseClipboard();
    copied_banner_ = true;
    copied_until_tick_ = GetTickCount() + 2000;
    InvalidateRect(hwnd_, nullptr, FALSE);
}

namespace {

INT_PTR CALLBACK pairing_dialog(HWND dialog, UINT message, WPARAM command, LPARAM parameter) {
    if (message == WM_INITDIALOG) {
        SetWindowLongPtrW(dialog, DWLP_USER, parameter);
        SendDlgItemMessageW(dialog, IDC_AUTH_KEY, EM_SETLIMITTEXT, 250, 0);
        return TRUE;
    }
    if (message != WM_COMMAND) return FALSE;
    switch (LOWORD(command)) {
        case IDC_OPEN_KEYS:
            ShellExecuteW(dialog, L"open", L"https://login.tailscale.com/admin/settings/keys",
                          nullptr, nullptr, SW_SHOWNORMAL);
            return TRUE;
        case IDOK: {
            wchar_t buffer[251]{};
            GetDlgItemTextW(dialog, IDC_AUTH_KEY, buffer, static_cast<int>(std::size(buffer)));
            std::wstring_view supplied(buffer);
            auto first = supplied.find_first_not_of(L" \t\r\n");
            if (first == std::wstring_view::npos) supplied = {};
            else supplied = supplied.substr(first, supplied.find_last_not_of(L" \t\r\n") - first + 1);
            std::string key;
            for (wchar_t c : supplied) {
                if (c > 127) { key = "!"; break; }
                key.push_back(static_cast<char>(c));
            }
            SecureZeroMemory(buffer, sizeof(buffer));
            if (!valid_enrollment_key(key)) {
                SecureZeroMemory(key.data(), key.size());
                MessageBoxW(dialog, L"请输入以 tskey-auth- 开头的一次性入网密钥。",
                            L"入网密钥格式无效", MB_OK | MB_ICONINFORMATION);
                return TRUE;
            }
            auto* result = reinterpret_cast<std::string*>(GetWindowLongPtrW(dialog, DWLP_USER));
            *result = std::move(key);
            SetDlgItemTextW(dialog, IDC_AUTH_KEY, L"");
            EndDialog(dialog, IDOK);
            return TRUE;
        }
        case IDCANCEL:
            EndDialog(dialog, IDCANCEL);
            return TRUE;
        default:
            return FALSE;
    }
}

} // namespace

void PanelWindow::show_pairing_dialog() {
    std::string key;
    if (DialogBoxParamW(inst_, MAKEINTRESOURCEW(IDD_PAIRING), hwnd_, pairing_dialog,
                        reinterpret_cast<LPARAM>(&key)) == IDOK) {
        showing_settings_ = false;
        host_.make_invitation(std::move(key));
    }
}

void PanelWindow::update_window_height_for_state(const HostSnapshot& snap) {
    if (!hwnd_) return;
    double target_h = 386.0;
    if (showing_settings_) target_h = 480.0;
    else if (snap.pending_approval) target_h = 376.0;
    else if (snap.invitation_qr) target_h = 588.0;
    else if (snap.paired && (snap.tailnet_ready || snap.paused)) target_h = 408.0;

    RECT cr{};
    GetClientRect(hwnd_, &cr);
    int want_h = static_cast<int>(std::lround(target_h * dpi_scale_));
    if (std::abs((cr.bottom - cr.top) - want_h) <= 4) return;

    DWORD style = static_cast<DWORD>(GetWindowLongPtrW(hwnd_, GWL_STYLE));
    RECT wr{0, 0, cr.right - cr.left, want_h};
    AdjustWindowRectEx(&wr, style, FALSE, 0);
    SetWindowPos(hwnd_, nullptr, 0, 0, wr.right - wr.left, wr.bottom - wr.top,
                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

void PanelWindow::handle_action(ActionId action) {
    auto snap = host_.snapshot();
    switch (action) {
        case ActionId::OpenSettings:
            showing_settings_ = true;
            update_window_height_for_state(snap);
            InvalidateRect(hwnd_, nullptr, FALSE);
            break;
        case ActionId::CloseSettings:
            showing_settings_ = false;
            update_window_height_for_state(snap);
            InvalidateRect(hwnd_, nullptr, FALSE);
            break;
        case ActionId::LoginTailnet:
            if (!snap.login_url.empty()) {
                auto url = utf8_to_w(snap.login_url);
                ShellExecuteW(hwnd_, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            }
            break;
        case ActionId::GenerateInvite:
            if (snap.tailnet_ready) show_pairing_dialog();
            break;
        case ActionId::CloseInvite:
            host_.close_invitation();
            break;
        case ActionId::CopyInvite:
            copy_to_clipboard(host_.current_invitation());
            break;
        case ActionId::ApprovePairing:
            host_.approve_pairing();
            break;
        case ActionId::DeclinePairing:
            host_.decline_pairing();
            break;
        case ActionId::TogglePause:
            host_.set_paused(!snap.paused);
            break;
        case ActionId::ToggleAutoStart:
            host_.set_auto_start(!snap.starts_at_login);
            break;
        case ActionId::ToggleWatchdog:
            host_.set_watchdog(!snap.watchdog);
            break;
        case ActionId::TogglePreventSleep:
            host_.set_prevent_idle_sleep(!snap.prevent_idle_sleep);
            break;
        case ActionId::ForgetPhone: {
            int res = MessageBoxW(
                hwnd_,
                L"解除后将清除本机配对记录，下次使用需重新扫码绑定。\n\n确定要解除这部手机的配对吗？",
                L"解除手机配对",
                MB_OKCANCEL | MB_ICONWARNING);
            if (res == IDOK) {
                showing_settings_ = false;
                host_.forget_phone();
            }
            break;
        }
        default:
            break;
    }
}

void PanelWindow::paint(HDC hdc) {
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    int cw = std::max(1, static_cast<int>(rc.right - rc.left));
    int ch = std::max(1, static_cast<int>(rc.bottom - rc.top));

    HDC mem_dc = CreateCompatibleDC(hdc);
    HBITMAP mem_bmp = CreateCompatibleBitmap(hdc, cw, ch);
    HGDIOBJ old_bmp = SelectObject(mem_dc, mem_bmp);

    Gdiplus::Graphics g(mem_dc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetTextRenderingHint(Gdiplus::TextRenderingHintClearTypeGridFit);
    g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);

    auto sc = [&](float v) { return static_cast<float>(v * dpi_scale_); };
    ThemeColors th = ThemeColors::for_mode(dark_);
    HostSnapshot snap = host_.snapshot();
    hits_.clear();

    // 1. Titanium Background Gradient
    Gdiplus::LinearGradientBrush bg_brush(
        Gdiplus::PointF(0, 0), Gdiplus::PointF(0, static_cast<float>(ch)),
        th.bg_top, th.bg_bot);
    g.FillRectangle(&bg_brush, 0, 0, cw, ch);

    // Fonts
    Gdiplus::FontFamily ui_fam(L"Microsoft YaHei UI");
    Gdiplus::FontFamily mono_fam(L"Consolas");
    Gdiplus::Font f_brand(&ui_fam, sc(18.5f), Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
    Gdiplus::Font f_title(&ui_fam, sc(15.5f), Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
    Gdiplus::Font f_hero(&ui_fam, sc(17.5f), Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
    Gdiplus::Font f_body(&ui_fam, sc(13.0f), Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    Gdiplus::Font f_body_med(&ui_fam, sc(13.5f), Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
    Gdiplus::Font f_sub(&ui_fam, sc(11.8f), Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    Gdiplus::Font f_pill(&ui_fam, sc(11.5f), Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
    Gdiplus::Font f_code(&mono_fam, sc(24.0f), Gdiplus::FontStyleBold, Gdiplus::UnitPixel);

    Gdiplus::SolidBrush br_primary(th.text_primary);
    Gdiplus::SolidBrush br_secondary(th.text_secondary);
    Gdiplus::SolidBrush br_tertiary(th.text_tertiary);
    Gdiplus::SolidBrush br_white(Gdiplus::Color(255, 255, 255, 255));

    Gdiplus::StringFormat sf_left;
    sf_left.SetAlignment(Gdiplus::StringAlignmentNear);
    sf_left.SetLineAlignment(Gdiplus::StringAlignmentCenter);

    Gdiplus::StringFormat sf_top;
    sf_top.SetAlignment(Gdiplus::StringAlignmentNear);
    sf_top.SetLineAlignment(Gdiplus::StringAlignmentNear);

    Gdiplus::StringFormat sf_center;
    sf_center.SetAlignment(Gdiplus::StringAlignmentCenter);
    sf_center.SetLineAlignment(Gdiplus::StringAlignmentCenter);

    auto draw_card = [&](const Gdiplus::RectF& r, float radius = 18.0f) {
        // Subtle drop shadow
        Gdiplus::RectF sh = r;
        sh.Y += sc(3);
        Gdiplus::SolidBrush sh_br(Gdiplus::Color(dark_ ? 48 : 14, 0, 0, 0));
        fill_rounded(g, sh, sc(radius), sh_br);

        Gdiplus::SolidBrush fill(th.card_fill);
        fill_rounded(g, r, sc(radius), fill);

        Gdiplus::LinearGradientBrush rim_br(
            Gdiplus::PointF(r.X, r.Y), Gdiplus::PointF(r.X, r.Y + r.Height),
            th.card_border_top, th.card_border_bot);
        Gdiplus::Pen rim(&rim_br, sc(1.0f));
        stroke_rounded(g, r, sc(radius), rim);
    };

    auto draw_primary_btn = [&](const Gdiplus::RectF& r, const std::wstring& label, ActionId act) {
        hits_.push_back({r, act});
        bool hov = (hover_action_ == act);
        bool prs = (pressed_action_ == act);
        Gdiplus::Color top = prs ? th.accent_dark : th.accent;
        Gdiplus::Color bot = th.accent_dark;
        if (hov && !prs) {
            top = Gdiplus::Color(255, std::min(255, top.GetR() + 14), std::min(255, top.GetG() + 14), 255);
        }
        Gdiplus::LinearGradientBrush br(Gdiplus::PointF(r.X, r.Y), Gdiplus::PointF(r.X, r.Y + r.Height), top, bot);
        fill_rounded(g, r, r.Height * 0.5f, br);
        Gdiplus::Pen rim(Gdiplus::Color(70, 255, 255, 255), sc(0.8f));
        stroke_rounded(g, r, r.Height * 0.5f, rim);
        g.DrawString(label.c_str(), -1, &f_body_med, r, &sf_center, &br_white);
    };

    auto draw_glass_btn = [&](const Gdiplus::RectF& r, const std::wstring& label, ActionId act, bool destructive = false) {
        hits_.push_back({r, act});
        Gdiplus::Color fill_c = (pressed_action_ == act) ? th.glass_press
                                : (hover_action_ == act ? th.glass_hover : th.glass_fill);
        Gdiplus::SolidBrush br(fill_c);
        fill_rounded(g, r, r.Height * 0.5f, br);
        Gdiplus::Pen rim(th.hairline, sc(1.0f));
        stroke_rounded(g, r, r.Height * 0.5f, rim);
        Gdiplus::SolidBrush txt(destructive ? th.coral : th.text_primary);
        g.DrawString(label.c_str(), -1, &f_body, r, &sf_center, &txt);
    };

    auto draw_switch = [&](const Gdiplus::RectF& r, bool on, ActionId act) {
        hits_.push_back({r, act});
        Gdiplus::SolidBrush track(on ? th.accent : Gdiplus::Color(dark_ ? 48 : 36, 128, 134, 145));
        fill_rounded(g, r, r.Height * 0.5f, track);
        float pad = sc(2.5f);
        float knob_d = r.Height - pad * 2.0f;
        float kx = on ? (r.X + r.Width - pad - knob_d) : (r.X + pad);
        Gdiplus::RectF knob(kx, r.Y + pad, knob_d, knob_d);
        g.FillEllipse(&br_white, knob);
    };

    const float pad_x = sc(22);
    const float content_w = static_cast<float>(cw) - pad_x * 2.0f;

    // 2. Top Header Bar
    float y = sc(20);
    if (showing_settings_) {
        Gdiplus::RectF title_r(pad_x, y, content_w - sc(86), sc(34));
        g.DrawString(L"设置", -1, &f_brand, title_r, &sf_left, &br_primary);
        Gdiplus::RectF done_r(pad_x + content_w - sc(74), y + sc(1), sc(74), sc(32));
        draw_primary_btn(done_r, L"完成", ActionId::CloseSettings);
        y += sc(50);

        // Background Running Card
        Gdiplus::RectF c1(pad_x, y, content_w, sc(212));
        draw_card(c1, 16);
        float iy = c1.Y + sc(16);
        g.DrawString(L"后台运行", -1, &f_sub, Gdiplus::RectF(c1.X + sc(16), iy, content_w - sc(32), sc(18)), &sf_left, &br_secondary);
        iy += sc(26);

        auto draw_toggle_row = [&](const std::wstring& t, const std::wstring& sub, bool val, ActionId act, bool sep) {
            g.DrawString(t.c_str(), -1, &f_body_med, Gdiplus::RectF(c1.X + sc(16), iy, content_w - sc(90), sc(20)), &sf_left, &br_primary);
            g.DrawString(sub.c_str(), -1, &f_sub, Gdiplus::RectF(c1.X + sc(16), iy + sc(20), content_w - sc(90), sc(18)), &sf_left, &br_secondary);
            draw_switch(Gdiplus::RectF(c1.X + c1.Width - sc(58), iy + sc(8), sc(42), sc(24)), val, act);
            iy += sc(46);
            if (sep) {
                Gdiplus::Pen hp(th.hairline, sc(1.0f));
                g.DrawLine(&hp, c1.X + sc(16), iy, c1.X + c1.Width - sc(16), iy);
                iy += sc(10);
            }
        };

        draw_toggle_row(L"登录时自动启动", L"登录 Windows 后自动在后台保持待命", snap.starts_at_login, ActionId::ToggleAutoStart, true);
        draw_toggle_row(L"异常退出自动恢复", L"进程意外中断时由守护进程自动拉起", snap.watchdog, ActionId::ToggleWatchdog, true);
        draw_toggle_row(L"接电时防止系统睡眠", L"保持网络连接在线，不影响熄屏与锁屏", snap.prevent_idle_sleep, ActionId::TogglePreventSleep, false);

        y += c1.Height + sc(14);

        // Device & Connection Card
        Gdiplus::RectF c2(pad_x, y, content_w, sc(snap.tailnet_ready ? 140 : 94));
        draw_card(c2, 16);
        float dy = c2.Y + sc(16);
        g.DrawString(L"设备与连接", -1, &f_sub, Gdiplus::RectF(c2.X + sc(16), dy, content_w - sc(32), sc(18)), &sf_left, &br_secondary);
        dy += sc(24);

        auto draw_action_row = [&](const std::wstring& label, ActionId act, bool destructive, bool sep) {
            Gdiplus::RectF rr(c2.X + sc(8), dy, c2.Width - sc(16), sc(38));
            hits_.push_back({rr, act});
            if (hover_action_ == act || pressed_action_ == act) {
                Gdiplus::SolidBrush hb(pressed_action_ == act ? th.glass_press : th.glass_hover);
                fill_rounded(g, rr, sc(10), hb);
            }
            Gdiplus::SolidBrush tb(destructive ? th.coral : th.text_primary);
            g.DrawString(label.c_str(), -1, &f_body_med, Gdiplus::RectF(rr.X + sc(10), rr.Y, rr.Width - sc(40), rr.Height), &sf_left, &tb);
            g.DrawString(L"›", -1, &f_title, Gdiplus::RectF(rr.X + rr.Width - sc(28), rr.Y - sc(1), sc(20), rr.Height), &sf_center, &br_tertiary);
            dy += sc(40);
            if (sep) {
                Gdiplus::Pen hp(th.hairline, sc(1.0f));
                g.DrawLine(&hp, c2.X + sc(16), dy + sc(3), c2.X + c2.Width - sc(16), dy + sc(3));
                dy += sc(8);
            }
        };

        if (snap.tailnet_ready) {
            draw_action_row(L"生成连接二维码…", ActionId::GenerateInvite, false, true);
        }
        draw_action_row(L"解除手机配对…", ActionId::ForgetPhone, true, false);

    } else {
        // Brand Icon + Title + Status Pill + Settings Gear
        float icon_sz = sc(38);
        Gdiplus::RectF icon_r(pad_x, y, icon_sz, icon_sz);
        if (brand_bmp_) {
            g.DrawImage(brand_bmp_.get(), icon_r);
        } else {
            Gdiplus::SolidBrush ib(th.accent);
            fill_rounded(g, icon_r, sc(9), ib);
        }

        g.DrawString(L"PRemote", -1, &f_brand, Gdiplus::RectF(pad_x + icon_sz + sc(12), y - sc(1), sc(140), sc(22)), &sf_left, &br_primary);
        g.DrawString(L"Codex 专属远控主机", -1, &f_sub, Gdiplus::RectF(pad_x + icon_sz + sc(12), y + sc(21), sc(160), sc(16)), &sf_left, &br_secondary);

        // Status badge
        std::wstring badge_label = L"连接中";
        Gdiplus::Color badge_col = th.amber;
        bool badge_pulse = true;
        if (snap.online) { badge_label = L"已连接"; badge_col = th.emerald; badge_pulse = true; }
        else if (snap.paused) { badge_label = L"已暂停"; badge_col = th.amber; badge_pulse = false; }
        else if (!snap.has_identity) { badge_label = L"未就绪"; badge_col = th.text_tertiary; badge_pulse = false; }
        else if (snap.tailnet_ready) { badge_label = snap.paired ? L"待命中" : L"待配对"; badge_col = th.accent; badge_pulse = true; }

        float right_edge = pad_x + content_w;
        if (snap.paired) {
            float gsz = sc(30);
            Gdiplus::RectF gear_r(right_edge - gsz, y + sc(4), gsz, gsz);
            hits_.push_back({gear_r, ActionId::OpenSettings});
            Gdiplus::SolidBrush gb(hover_action_ == ActionId::OpenSettings ? th.glass_hover : th.glass_fill);
            g.FillEllipse(&gb, gear_r);
            Gdiplus::Pen gp(th.hairline, sc(1.0f));
            g.DrawEllipse(&gp, gear_r);
            g.DrawString(L"⚙", -1, &f_body, gear_r, &sf_center, &br_primary);
            right_edge -= gsz + sc(8);
        }

        float pill_w = sc(74);
        float pill_h = sc(26);
        Gdiplus::RectF pill_r(right_edge - pill_w, y + sc(6), pill_w, pill_h);
        Gdiplus::SolidBrush pb(th.glass_fill);
        fill_rounded(g, pill_r, pill_h * 0.5f, pb);
        Gdiplus::Pen pp(th.hairline, sc(0.9f));
        stroke_rounded(g, pill_r, pill_h * 0.5f, pp);

        float dot_cx = pill_r.X + sc(14);
        float dot_cy = pill_r.Y + pill_h * 0.5f;
        if (badge_pulse) {
            float glow_r = sc(4.0f + 2.5f * (0.5f + 0.5f * std::sin(pulse_phase_)));
            Gdiplus::SolidBrush halo(Gdiplus::Color(70, badge_col.GetR(), badge_col.GetG(), badge_col.GetB()));
            g.FillEllipse(&halo, dot_cx - glow_r, dot_cy - glow_r, glow_r * 2.0f, glow_r * 2.0f);
        }
        Gdiplus::SolidBrush dot_b(badge_col);
        float dr = sc(3.3f);
        g.FillEllipse(&dot_b, dot_cx - dr, dot_cy - dr, dr * 2.0f, dr * 2.0f);
        g.DrawString(badge_label.c_str(), -1, &f_pill,
                     Gdiplus::RectF(pill_r.X + sc(22), pill_r.Y, pill_w - sc(26), pill_h), &sf_left, &br_primary);

        y += sc(56);

        if (!snap.paired || snap.invitation_qr || snap.pending_approval || (!snap.tailnet_ready && !snap.paused)) {
            if (!snap.tailnet_ready) {
                Gdiplus::RectF card(pad_x, y, content_w, sc(170));
                draw_card(card);
                const wchar_t* title = snap.paused ? L"远控已暂停" : L"内置 Tailscale 私网";
                g.DrawString(title, -1, &f_title,
                             Gdiplus::RectF(card.X + sc(22), card.Y + sc(22), content_w - sc(44), sc(24)), &sf_left, &br_primary);
                auto details = utf8_to_w(snap.status);
                g.DrawString(details.c_str(), -1, &f_body,
                             Gdiplus::RectF(card.X + sc(22), card.Y + sc(52), content_w - sc(44), sc(42)), &sf_top, &br_secondary);
                if (!snap.login_url.empty()) {
                    draw_primary_btn(Gdiplus::RectF(card.X + sc(22), card.Y + sc(108), sc(160), sc(38)),
                                     L"登录 Tailscale", ActionId::LoginTailnet);
                } else if (snap.paused && snap.has_identity) {
                    draw_primary_btn(Gdiplus::RectF(card.X + sc(22), card.Y + sc(108), sc(148), sc(38)),
                                     L"恢复远控", ActionId::TogglePause);
                }
                y += card.Height + sc(16);
            } else if (snap.pending_approval) {
                Gdiplus::RectF card(pad_x, y, content_w, sc(232));
                draw_card(card);
                g.DrawString(L"核对 6 位配对码", -1, &f_title,
                             Gdiplus::RectF(card.X + sc(22), card.Y + sc(20), content_w - sc(44), sc(24)), &sf_left, &br_primary);
                g.DrawString(L"请确认手机上显示相同的 6 位数字，确认后将建立永久专属绑定。", -1, &f_sub,
                             Gdiplus::RectF(card.X + sc(22), card.Y + sc(48), content_w - sc(44), sc(34)), &sf_top, &br_secondary);

                float gap = sc(8);
                float bx = card.X + sc(22);
                float bw = (content_w - sc(44) - gap * 5.0f) / 6.0f;
                float by = card.Y + sc(94);
                float bh = sc(54);
                const std::string& code = *snap.pending_approval;
                for (int i = 0; i < 6; ++i) {
                    Gdiplus::RectF br_box(bx + i * (bw + gap), by, bw, bh);
                    Gdiplus::SolidBrush fill(th.box_fill);
                    fill_rounded(g, br_box, sc(12), fill);
                    Gdiplus::Pen bp(Gdiplus::Color(100, th.accent.GetR(), th.accent.GetG(), th.accent.GetB()), sc(1.2f));
                    stroke_rounded(g, br_box, sc(12), bp);
                    wchar_t ch_s[2] = {i < static_cast<int>(code.size()) ? static_cast<wchar_t>(code[i]) : L'0', L'\0'};
                    g.DrawString(ch_s, -1, &f_code, br_box, &sf_center, &br_primary);
                }

                draw_glass_btn(Gdiplus::RectF(card.X + sc(22), card.Y + sc(170), sc(92), sc(38)), L"拒绝", ActionId::DeclinePairing);
                draw_primary_btn(Gdiplus::RectF(card.X + sc(126), card.Y + sc(170), sc(124), sc(38)), L"确认配对", ActionId::ApprovePairing);
                y += card.Height + sc(16);
            } else if (snap.invitation_qr) {
                Gdiplus::RectF card(pad_x, y, content_w, sc(445));
                draw_card(card);
                g.DrawString(snap.paired ? L"更新手机连接地址" : L"扫描二维码配对", -1, &f_title,
                             Gdiplus::RectF(card.X + sc(22), card.Y + sc(18), content_w - sc(44), sc(24)), &sf_left, &br_primary);
                g.DrawString(L"打开 Android 端 PRemote 扫描 · 5 分钟内有效", -1, &f_sub,
                             Gdiplus::RectF(card.X + sc(22), card.Y + sc(44), content_w - sc(44), sc(20)), &sf_left, &br_secondary);

                const QrCode& qr = *snap.invitation_qr;
                constexpr int quiet_modules = 4;
                float cell = std::max(1.0f, std::floor(sc(314) / (qr.size + quiet_modules * 2)));
                float edge = cell * (qr.size + quiet_modules * 2);
                float qr_x = std::round(card.X + (card.Width - edge) * 0.5f);
                float qr_y = std::round(card.Y + sc(70));
                g.SetSmoothingMode(Gdiplus::SmoothingModeNone);
                g.FillRectangle(&br_white, qr_x, qr_y, edge, edge);
                Gdiplus::SolidBrush black(Gdiplus::Color(255, 0, 0, 0));
                for (int row = 0; row < qr.size; ++row) {
                    for (int column = 0; column < qr.size; ++column) {
                        if (qr.get(column, row)) {
                            g.FillRectangle(&black, qr_x + (column + quiet_modules) * cell,
                                            qr_y + (row + quiet_modules) * cell, cell, cell);
                        }
                    }
                }
                g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);

                float button_y = card.Y + sc(390);
                float center = card.X + card.Width * 0.5f;
                if (snap.invitation_copyable) {
                    draw_glass_btn(Gdiplus::RectF(center - sc(134), button_y, sc(136), sc(38)),
                                   copied_banner_ ? L"已复制邀请码" : L"复制邀请码", ActionId::CopyInvite);
                }
                draw_glass_btn(Gdiplus::RectF(center + sc(snap.invitation_copyable ? 14 : -60), button_y, sc(120), sc(38)),
                               L"关闭二维码", ActionId::CloseInvite);
                y += card.Height + sc(16);
            } else {
                Gdiplus::RectF card(pad_x, y, content_w, sc(182));
                draw_card(card);
                g.DrawString(L"配对你的手机", -1, &f_title,
                             Gdiplus::RectF(card.X + sc(22), card.Y + sc(22), content_w - sc(44), sc(24)), &sf_left, &br_primary);
                g.DrawString(L"使用内置 Tailscale 私网配对。手机保存配对后，打开 PRemote 验证身份即可重连。", -1, &f_body,
                             Gdiplus::RectF(card.X + sc(22), card.Y + sc(52), content_w - sc(44), sc(48)), &sf_top, &br_secondary);
                draw_primary_btn(Gdiplus::RectF(card.X + sc(22), card.Y + sc(118), sc(158), sc(38)),
                                 L"生成配对二维码", ActionId::GenerateInvite);
                y += card.Height + sc(16);
            }
        } else {
            // Paired Daily Minimal Hub
            Gdiplus::RectF card(pad_x, y, content_w, sc(248));
            draw_card(card);

            Gdiplus::Color tint = snap.online ? th.emerald : (snap.paused ? th.text_tertiary : th.accent);

            // PC <-> Lock <-> Phone Bridge Graphic
            float cy = card.Y + sc(56);
            float cx = card.X + card.Width * 0.5f;
            float node_sz = sc(54);
            auto draw_node = [&](float nx, bool active, bool is_pc) {
                Gdiplus::RectF nr(nx - node_sz * 0.5f, cy - node_sz * 0.5f, node_sz, node_sz);
                Gdiplus::SolidBrush nb(th.box_fill);
                fill_rounded(g, nr, sc(14), nb);
                Gdiplus::Pen np(active ? Gdiplus::Color(115, tint.GetR(), tint.GetG(), tint.GetB()) : th.hairline, sc(1.2f));
                stroke_rounded(g, nr, sc(14), np);
                Gdiplus::Pen ip(active ? th.text_primary : th.text_secondary, sc(1.7f));
                if (is_pc) {
                    Gdiplus::RectF scr(nx - sc(12), cy - sc(9), sc(24), sc(15));
                    stroke_rounded(g, scr, sc(2.5f), ip);
                    g.DrawLine(&ip, nx - sc(15), cy + sc(9), nx + sc(15), cy + sc(9));
                } else {
                    Gdiplus::RectF ph(nx - sc(7.5f), cy - sc(12), sc(15), sc(24));
                    stroke_rounded(g, ph, sc(3.5f), ip);
                    g.DrawLine(&ip, nx - sc(2.5f), cy + sc(8.5f), nx + sc(2.5f), cy + sc(8.5f));
                }
            };
            draw_node(cx - sc(82), !snap.paused, true);
            draw_node(cx + sc(82), snap.online, false);

            // Center lock badge + bridge dots
            Gdiplus::SolidBrush lock_bg(Gdiplus::Color(snap.paused ? 26 : 42, tint.GetR(), tint.GetG(), tint.GetB()));
            float lr = sc(15);
            g.FillEllipse(&lock_bg, cx - lr, cy - lr, lr * 2.0f, lr * 2.0f);
            Gdiplus::SolidBrush lock_fg(tint);
            g.DrawString(snap.paused ? L"⏸" : L"🔒", -1, &f_pill,
                         Gdiplus::RectF(cx - lr, cy - lr, lr * 2.0f, lr * 2.0f), &sf_center, &lock_fg);

            auto draw_dots = [&](float x0, bool active) {
                Gdiplus::SolidBrush db(active ? Gdiplus::Color(150, tint.GetR(), tint.GetG(), tint.GetB())
                                              : Gdiplus::Color(65, 130, 136, 148));
                for (int i = 0; i < 3; ++i) {
                    float dx = x0 + i * sc(8);
                    g.FillEllipse(&db, dx - sc(1.8f), cy - sc(1.8f), sc(3.6f), sc(3.6f));
                }
            };
            draw_dots(cx - sc(44), snap.online || snap.tailnet_ready);
            draw_dots(cx + sc(28), snap.online);

            std::wstring hero_t = L"正在连接私网";
            std::wstring hero_s = utf8_to_w(snap.status);
            if (snap.online) {
                hero_t = L"手机已加密连接";
                hero_s = L"正在安全共享本机 Codex 专用窗口";
            } else if (snap.paused) {
                hero_t = L"远控已暂停";
                hero_s = L"点击恢复后可从已配对的手机连接";
            } else if (snap.tailnet_ready) {
                hero_t = L"在线待命";
                hero_s = L"已与手机安全配对，随时可从手机唤起 Codex";
            }

            g.DrawString(hero_t.c_str(), -1, &f_hero,
                         Gdiplus::RectF(card.X + sc(16), card.Y + sc(102), card.Width - sc(32), sc(26)), &sf_center, &br_primary);
            g.DrawString(hero_s.c_str(), -1, &f_sub,
                         Gdiplus::RectF(card.X + sc(20), card.Y + sc(132), card.Width - sc(40), sc(34)), &sf_center, &br_secondary);

            Gdiplus::RectF toggle_r(cx - sc(70), card.Y + sc(182), sc(140), sc(40));
            if (snap.paused) draw_primary_btn(toggle_r, L"▶ 恢复连接", ActionId::TogglePause);
            else draw_glass_btn(toggle_r, L"⏸ 暂停远控", ActionId::TogglePause);

            y += card.Height + sc(16);
        }

        // Footer status line
        std::wstring footer = L"🔒  " + utf8_to_w(snap.status);
        g.DrawString(footer.c_str(), -1, &f_sub,
                     Gdiplus::RectF(pad_x + sc(4), y, content_w - sc(8), sc(22)), &sf_left, &br_secondary);
    }

    BitBlt(hdc, 0, 0, cw, ch, mem_dc, 0, 0, SRCCOPY);
    SelectObject(mem_dc, old_bmp);
    DeleteObject(mem_bmp);
    DeleteDC(mem_dc);
}

LRESULT CALLBACK PanelWindow::wnd_proc_thunk(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    PanelWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<PanelWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<PanelWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) return self->handle_message(msg, wp, lp);
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT PanelWindow::handle_message(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC hdc = BeginPaint(hwnd_, &ps);
            paint(hdc);
            EndPaint(hwnd_, &ps);
            return 0;
        }
        case WM_APP_STATE: {
            auto snap = host_.snapshot();
            if (!snap.paired) showing_settings_ = false;
            update_window_height_for_state(snap);
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        }
        case WM_APP_SHOW_EXISTING:
            show_and_focus();
            return 0;
        case WM_APP_TRAY:
            if (lp == WM_LBUTTONUP || lp == WM_LBUTTONDBLCLK) {
                show_and_focus();
            } else if (lp == WM_RBUTTONUP || lp == WM_CONTEXTMENU) {
                show_tray_menu();
            }
            return 0;
        case WM_TIMER:
            if (wp == kTimerTick) {
                host_.tick();
                if (copied_banner_ && GetTickCount() >= copied_until_tick_) {
                    copied_banner_ = false;
                    InvalidateRect(hwnd_, nullptr, FALSE);
                }
            } else if (wp == kTimerTransport) {
                host_.poll_transport();
            } else if (wp == kTimerPulse) {
                pulse_phase_ += 0.16f;
                if (IsWindowVisible(hwnd_)) InvalidateRect(hwnd_, nullptr, FALSE);
            }
            return 0;
        case WM_SETTINGCHANGE:
            apply_dwm_theme();
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        case WM_WTSSESSION_CHANGE:
            if (wp == WTS_SESSION_LOCK) DesktopWin::set_session_locked(true);
            else if (wp == WTS_SESSION_UNLOCK) DesktopWin::set_session_locked(false);
            return 0;
        case WM_MOUSEMOVE: {
            float mx = static_cast<float>(static_cast<short>(LOWORD(lp)));
            float my = static_cast<float>(static_cast<short>(HIWORD(lp)));
            ActionId found = ActionId::None;
            for (const auto& h : hits_) {
                if (h.rect.Contains(mx, my)) { found = h.action; break; }
            }
            if (found != hover_action_) {
                hover_action_ = found;
                SetCursor(LoadCursorW(nullptr, found != ActionId::None ? IDC_HAND : IDC_ARROW));
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            return 0;
        }
        case WM_LBUTTONDOWN: {
            float mx = static_cast<float>(static_cast<short>(LOWORD(lp)));
            float my = static_cast<float>(static_cast<short>(HIWORD(lp)));
            for (const auto& h : hits_) {
                if (h.rect.Contains(mx, my)) {
                    pressed_action_ = h.action;
                    SetCapture(hwnd_);
                    InvalidateRect(hwnd_, nullptr, FALSE);
                    break;
                }
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            if (pressed_action_ != ActionId::None) {
                ReleaseCapture();
                float mx = static_cast<float>(static_cast<short>(LOWORD(lp)));
                float my = static_cast<float>(static_cast<short>(HIWORD(lp)));
                ActionId act = pressed_action_;
                pressed_action_ = ActionId::None;
                InvalidateRect(hwnd_, nullptr, FALSE);
                for (const auto& h : hits_) {
                    if (h.action == act && h.rect.Contains(mx, my)) {
                        handle_action(act);
                        break;
                    }
                }
            }
            return 0;
        }
        case WM_CLOSE:
            if (!quitting_) {
                // Close to system tray so Codex remote stays online cleanly
                ShowWindow(hwnd_, SW_HIDE);
                return 0;
            }
            break;
        case WM_DESTROY:
            KillTimer(hwnd_, kTimerTick);
            KillTimer(hwnd_, kTimerPulse);
            KillTimer(hwnd_, kTimerTransport);
            remove_tray();
            host_.stop();
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}

} // namespace premote
