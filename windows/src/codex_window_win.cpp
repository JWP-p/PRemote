#include "codex_window_win.hpp"
#include "desktop_actions_win.hpp"
#include "crypto_win.hpp"
#include "trusted_publishers.hpp"
#include "vault_win.hpp"

#include <dwmapi.h>
#include <objbase.h>
#include <psapi.h>
#include <shellapi.h>
#include <softpub.h>
#include <tlhelp32.h>
#include <uiautomation.h>
#include <wincrypt.h>
#include <wintrust.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <set>
#include <vector>

namespace premote {

namespace {

std::atomic<bool> g_session_locked{false};

std::string wide_to_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

std::wstring to_lower_w(std::wstring s) {
    for (wchar_t& c : s) {
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
    }
    return s;
}

std::optional<std::string> digest_title(const std::wstring& raw_title) {
    std::string u8 = wide_to_utf8(raw_title);
    size_t start = u8.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) return std::nullopt;
    size_t end = u8.find_last_not_of(" \t\r\n");
    std::string trimmed = u8.substr(start, end - start + 1);
    for (char& c : trimmed) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    static const char* kGeneric[] = {
        "", "codex", "chatgpt", "new window", "new chat", "untitled", "新建窗口", "新对话"
    };
    for (const char* g : kGeneric) {
        if (trimmed == g) return std::nullopt;
    }
    auto h = crypto::sha256(str_bytes(trimmed));
    if (!h) return std::nullopt;
    return b64_encode(*h);
}

bool is_window_cloaked(HWND hwnd) {
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked)))) {
        return cloaked != 0;
    }
    return false;
}

double dpi_scale_for_window(HWND hwnd) {
    using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
    static auto fn = reinterpret_cast<GetDpiForWindowFn>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow")));
    if (fn) {
        UINT dpi = fn(hwnd);
        if (dpi >= 96) return static_cast<double>(dpi) / 96.0;
    }
    return 1.0;
}

// Verify Authenticode signature belongs to OpenAI (prevents spoofing Codex.exe)
bool verify_official_codex_binary(const std::wstring& exe_path) {
    if (exe_path.empty()) return false;
    WINTRUST_FILE_INFO file_info{};
    file_info.cbStruct = sizeof(file_info);
    file_info.pcwszFilePath = exe_path.c_str();

    GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    WINTRUST_DATA wt{};
    wt.cbStruct = sizeof(wt);
    wt.dwUIChoice = WTD_UI_NONE;
    wt.fdwRevocationChecks = WTD_REVOKE_NONE;
    wt.dwUnionChoice = WTD_CHOICE_FILE;
    wt.pFile = &file_info;
    wt.dwStateAction = WTD_STATEACTION_VERIFY;
    wt.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL;

    const LONG trust = WinVerifyTrust(nullptr, &action, &wt);
    bool matched_openai = false;
    // Inspect the signer from this successful trust operation before closing
    // its state. Do not independently select an embedded certificate by name.
    if (trust == ERROR_SUCCESS && wt.hWVTStateData) {
        auto* provider = WTHelperProvDataFromStateData(wt.hWVTStateData);
        auto* signer = provider ? WTHelperGetProvSignerFromChain(provider, 0, FALSE, 0) : nullptr;
        if (signer && signer->csCertChain > 0 && signer->pasCertChain && signer->pasCertChain[0].pCert) {
            PCCERT_CONTEXT cert = signer->pasCertChain[0].pCert;
            wchar_t subject[512]{};
            DWORD count = CertGetNameStringW(cert, CERT_NAME_ATTR_TYPE, 0,
                const_cast<char*>(szOID_ORGANIZATION_NAME), subject, static_cast<DWORD>(std::size(subject)));
            if (count <= 1) {
                count = CertGetNameStringW(cert, CERT_NAME_ATTR_TYPE, 0,
                    const_cast<char*>(szOID_COMMON_NAME), subject, static_cast<DWORD>(std::size(subject)));
            }
            if (count > 1 && count <= std::size(subject)) {
                matched_openai = trusted_codex_publisher(std::wstring_view(subject, count - 1));
            }
        }
    }
    wt.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(nullptr, &action, &wt);
    return matched_openai;
}

std::wstring query_process_path(DWORD pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return {};
    wchar_t buf[MAX_PATH * 4] = {};
    DWORD sz = static_cast<DWORD>(std::size(buf));
    std::wstring path;
    if (QueryFullProcessImageNameW(h, 0, buf, &sz)) {
        path.assign(buf, sz);
    }
    CloseHandle(h);
    return path;
}

struct CodexProcess {
    DWORD pid = 0;
    uint64_t created = 0;
    std::wstring exe_path;
};

std::optional<CodexProcess> find_running_codex() {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return std::nullopt;

    std::vector<CodexProcess> matches;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            std::wstring exe = to_lower_w(pe.szExeFile);
            if (exe == L"codex.exe") {
                std::wstring full = query_process_path(pe.th32ProcessID);
                if (!full.empty() && verify_official_codex_binary(full)) {
                    auto created = DesktopWin::process_creation_time(pe.th32ProcessID);
                    if (created) {
                        matches.push_back(CodexProcess{pe.th32ProcessID, *created, full});
                    }
                }
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);

    if (matches.empty()) return std::nullopt;
    // Prefer the main Electron browser process (the one owning top-level visible windows, or earliest launched)
    for (const auto& m : matches) {
        struct Probe { DWORD pid; bool found; } probe{m.pid, false};
        EnumWindows([](HWND h, LPARAM lp) -> BOOL {
            auto* p = reinterpret_cast<Probe*>(lp);
            DWORD wpid = 0;
            GetWindowThreadProcessId(h, &wpid);
            if (wpid == p->pid && IsWindowVisible(h) && GetWindow(h, GW_OWNER) == nullptr) {
                auto b = DesktopWin::window_bounds(h);
                if (b && WindowRecoveryPolicy::can_capture(*b)) {
                    p->found = true;
                    return FALSE;
                }
            }
            return TRUE;
        }, reinterpret_cast<LPARAM>(&probe));
        if (probe.found) return m;
    }
    std::sort(matches.begin(), matches.end(),
              [](const CodexProcess& a, const CodexProcess& b) { return a.created < b.created; });
    return matches.front();
}

std::wstring find_installed_codex_exe() {
    wchar_t local_app[MAX_PATH] = {};
    wchar_t prog_files[MAX_PATH] = {};
    GetEnvironmentVariableW(L"LOCALAPPDATA", local_app, MAX_PATH);
    GetEnvironmentVariableW(L"ProgramFiles", prog_files, MAX_PATH);

    std::vector<std::wstring> candidates;
    if (local_app[0]) {
        std::wstring base(local_app);
        candidates.push_back(base + L"\\Programs\\Codex\\Codex.exe");
        candidates.push_back(base + L"\\Programs\\OpenAI Codex\\Codex.exe");
        candidates.push_back(base + L"\\Codex\\Codex.exe");
    }
    if (prog_files[0]) {
        std::wstring base(prog_files);
        candidates.push_back(base + L"\\Codex\\Codex.exe");
        candidates.push_back(base + L"\\OpenAI\\Codex\\Codex.exe");
    }
    for (const auto& path : candidates) {
        DWORD attrs = GetFileAttributesW(path.c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY)) {
            if (verify_official_codex_binary(path)) return path;
        }
    }
    return {};
}

std::vector<HWND> enumerate_codex_windows(DWORD pid, bool only_capturable) {
    struct Ctx {
        DWORD pid;
        bool only_capturable;
        std::vector<HWND> out;
    } ctx{pid, only_capturable, {}};

    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        auto* c = reinterpret_cast<Ctx*>(lp);
        DWORD wpid = 0;
        GetWindowThreadProcessId(h, &wpid);
        if (wpid != c->pid) return TRUE;
        if (GetWindow(h, GW_OWNER) != nullptr) return TRUE;
        LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
        if (ex & WS_EX_TOOLWINDOW) return TRUE;
        if (c->only_capturable) {
            if (!IsWindowVisible(h) || IsIconic(h) || is_window_cloaked(h)) return TRUE;
            auto b = DesktopWin::window_bounds(h);
            if (!b || !WindowRecoveryPolicy::can_capture(*b)) return TRUE;
        }
        c->out.push_back(h);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));
    return ctx.out;
}

bool uia_sees_window(HWND hwnd) {
    if (!IsWindow(hwnd)) return false;
    HRESULT hr_init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool uninit = SUCCEEDED(hr_init);
    IUIAutomation* uia = nullptr;
    bool seen = false;
    if (SUCCEEDED(CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_IUIAutomation, reinterpret_cast<void**>(&uia))) && uia) {
        IUIAutomationElement* el = nullptr;
        if (SUCCEEDED(uia->ElementFromHandle(hwnd, &el)) && el) {
            CONTROLTYPEID ct = 0;
            if (SUCCEEDED(el->get_CurrentControlType(&ct)) && ct == UIA_WindowControlTypeId) {
                seen = true;
            }
            el->Release();
        }
        uia->Release();
    }
    if (uninit) CoUninitialize();
    return seen;
}

void force_foreground(HWND hwnd) {
    if (!IsWindow(hwnd)) return;
    if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
    else if (!IsWindowVisible(hwnd)) ShowWindow(hwnd, SW_SHOW);

    HWND fg = GetForegroundWindow();
    if (fg == hwnd) return;
    DWORD fg_tid = fg ? GetWindowThreadProcessId(fg, nullptr) : 0;
    DWORD cur_tid = GetCurrentThreadId();
    DWORD tgt_tid = GetWindowThreadProcessId(hwnd, nullptr);

    if (fg_tid && fg_tid != cur_tid) AttachThreadInput(cur_tid, fg_tid, TRUE);
    if (tgt_tid && tgt_tid != cur_tid) AttachThreadInput(cur_tid, tgt_tid, TRUE);
    BringWindowToTop(hwnd);
    SetForegroundWindow(hwnd);
    if (tgt_tid && tgt_tid != cur_tid) AttachThreadInput(cur_tid, tgt_tid, FALSE);
    if (fg_tid && fg_tid != cur_tid) AttachThreadInput(cur_tid, fg_tid, FALSE);
}

void send_ctrl_shift_n(HWND target_hwnd) {
    force_foreground(target_hwnd);
    Sleep(120);
    if (GetForegroundWindow() != target_hwnd) return;
    INPUT inputs[6] = {};
    inputs[0].type = INPUT_KEYBOARD; inputs[0].ki.wVk = VK_CONTROL;
    inputs[1].type = INPUT_KEYBOARD; inputs[1].ki.wVk = VK_SHIFT;
    inputs[2].type = INPUT_KEYBOARD; inputs[2].ki.wVk = 'N';
    inputs[3].type = INPUT_KEYBOARD; inputs[3].ki.wVk = 'N'; inputs[3].ki.dwFlags = KEYEVENTF_KEYUP;
    inputs[4].type = INPUT_KEYBOARD; inputs[4].ki.wVk = VK_SHIFT; inputs[4].ki.dwFlags = KEYEVENTF_KEYUP;
    inputs[5].type = INPUT_KEYBOARD; inputs[5].ki.wVk = VK_CONTROL; inputs[5].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(6, inputs, sizeof(INPUT));
}

} // namespace

// MARK: - CodexWindowWin

CodexWindowWin::CodexWindowWin(HWND hwnd, DWORD pid, uint64_t creation_time, WindowMarker marker)
    : hwnd_(hwnd), pid_(pid), creation_time_(creation_time), marker_(std::move(marker)) {}

bool CodexWindowWin::process_alive() const {
    auto created = DesktopWin::process_creation_time(pid_);
    return created.has_value() && *created == creation_time_;
}

bool CodexWindowWin::available() const {
    if (!IsWindow(hwnd_) || !process_alive()) return false;
    DWORD wpid = 0;
    GetWindowThreadProcessId(hwnd_, &wpid);
    return wpid == pid_ && IsWindowVisible(hwnd_) && !IsIconic(hwnd_) && !is_window_cloaked(hwnd_);
}

std::optional<RectF> CodexWindowWin::bounds() const {
    return DesktopWin::visible_frame_bounds(hwnd_);
}

std::optional<RectF> CodexWindowWin::client_screen_bounds() const {
    if (!IsWindow(hwnd_)) return std::nullopt;
    RECT cr{};
    if (!GetClientRect(hwnd_, &cr)) return std::nullopt;
    POINT tl{cr.left, cr.top};
    POINT br{cr.right, cr.bottom};
    if (!ClientToScreen(hwnd_, &tl) || !ClientToScreen(hwnd_, &br)) return std::nullopt;
    return RectF{static_cast<double>(tl.x), static_cast<double>(tl.y),
                 static_cast<double>(br.x - tl.x), static_cast<double>(br.y - tl.y)};
}

bool CodexWindowWin::resize(int phone_width, int phone_height, bool keyboard, std::string& error_out) {
    if (phone_width < 150 || phone_width > 10000 || phone_height < 150 || phone_height > 10000 || !available()) {
        error_out = "暂时无法调整专用窗口尺寸";
        return false;
    }
    if (IsZoomed(hwnd_)) {
        ShowWindow(hwnd_, SW_RESTORE);
        Sleep(80);
    }
    auto cur_opt = DesktopWin::visible_frame_bounds(hwnd_);
    if (!cur_opt) {
        error_out = "暂时无法读取专用窗口位置";
        return false;
    }
    RectF current = *cur_opt;

    HMONITOR mon = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) {
        error_out = "没有可用的显示器";
        return false;
    }
    RectF area{
        static_cast<double>(mi.rcWork.left),
        static_cast<double>(mi.rcWork.top),
        static_cast<double>(mi.rcWork.right - mi.rcWork.left),
        static_cast<double>(mi.rcWork.bottom - mi.rcWork.top)
    };
    double scale = dpi_scale_for_window(hwnd_);
    RectF target = WindowRecoveryPolicy::compute_target_rect(area, current, phone_width, phone_height, keyboard, scale);

    if (!WindowRecoveryPolicy::approximately(current, target, 2.0)) {
        // Compensate for invisible DWM drop-shadow frame margins so visible frame lands exactly on target
        RECT win_r{}, vis_r{};
        GetWindowRect(hwnd_, &win_r);
        if (FAILED(DwmGetWindowAttribute(hwnd_, DWMWA_EXTENDED_FRAME_BOUNDS, &vis_r, sizeof(vis_r)))) {
            vis_r = win_r;
        }
        int pad_l = vis_r.left - win_r.left;
        int pad_t = vis_r.top - win_r.top;
        int pad_r = win_r.right - vis_r.right;
        int pad_b = win_r.bottom - vis_r.bottom;

        int nx = static_cast<int>(std::lround(target.x)) - pad_l;
        int ny = static_cast<int>(std::lround(target.y)) - pad_t;
        int nw = static_cast<int>(std::lround(target.w)) + pad_l + pad_r;
        int nh = static_cast<int>(std::lround(target.h)) + pad_t + pad_b;
        SetWindowPos(hwnd_, nullptr, nx, ny, nw, nh, SWP_NOZORDER | SWP_NOACTIVATE);
        Sleep(100);
    }

    auto actual = DesktopWin::visible_frame_bounds(hwnd_);
    if (!actual || !WindowRecoveryPolicy::can_capture(*actual) || !available()) {
        error_out = "暂时无法调整专用窗口尺寸";
        return false;
    }
    applied_ = *actual;
    if (!keyboard) {
        marker_.phone_size = std::make_pair(actual->w, actual->h);
        VaultStore::save_window_marker(marker_);
    }
    return true;
}

void CodexWindowWin::restore() {
    if (!DesktopWin::unlocked() || !available() || !applied_ || !marker_.desktop) return;
    auto current = DesktopWin::visible_frame_bounds(hwnd_);
    if (!current || !WindowRecoveryPolicy::approximately(*current, *applied_, 5.0)) return;

    RECT win_r{}, vis_r{};
    GetWindowRect(hwnd_, &win_r);
    if (FAILED(DwmGetWindowAttribute(hwnd_, DWMWA_EXTENDED_FRAME_BOUNDS, &vis_r, sizeof(vis_r)))) {
        vis_r = win_r;
    }
    int pad_l = vis_r.left - win_r.left;
    int pad_t = vis_r.top - win_r.top;
    int pad_r = win_r.right - vis_r.right;
    int pad_b = win_r.bottom - vis_r.bottom;

    const RectF& d = *marker_.desktop;
    SetWindowPos(hwnd_, nullptr,
                 static_cast<int>(std::lround(d.x)) - pad_l,
                 static_cast<int>(std::lround(d.y)) - pad_t,
                 static_cast<int>(std::lround(d.w)) + pad_l + pad_r,
                 static_cast<int>(std::lround(d.h)) + pad_t + pad_b,
                 SWP_NOZORDER | SWP_NOACTIVATE);
}

bool CodexWindowWin::bring_forward(const std::function<bool()>& valid, std::string& error_out) {
    if (!valid() || !available()) {
        error_out = "专用窗口已不可用";
        return false;
    }
    force_foreground(hwnd_);
    for (int i = 0; i < 18; ++i) {
        if (!valid() || !DesktopWin::unlocked()) {
            error_out = "会话已失效";
            return false;
        }
        if (GetForegroundWindow() == hwnd_ && available()) return true;
        if (i == 6) force_foreground(hwnd_);
        Sleep(60);
    }
    error_out = "Windows 暂未切回 Codex 专用窗";
    return false;
}

bool CodexWindowWin::accepts_keyboard() const {
    return DesktopWin::unlocked() && available() && GetForegroundWindow() == hwnd_;
}

bool CodexWindowWin::is_editor_focused() const {
    return accepts_keyboard() && DesktopActionsWin::focused_editor(hwnd_);
}

// MARK: - DesktopWin

void DesktopWin::set_session_locked(bool locked) {
    g_session_locked.store(locked, std::memory_order_release);
}

bool DesktopWin::unlocked() {
    if (g_session_locked.load(std::memory_order_acquire)) return false;
    HDESK desk = OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
    if (!desk) return false;
    wchar_t name[64] = {};
    DWORD needed = 0;
    bool is_default = GetUserObjectInformationW(desk, UOI_NAME, name, sizeof(name), &needed) &&
                      _wcsicmp(name, L"Default") == 0;
    CloseDesktop(desk);
    return is_default;
}

std::optional<RectF> DesktopWin::window_bounds(HWND hwnd) {
    if (!IsWindow(hwnd)) return std::nullopt;
    RECT r{};
    if (!GetWindowRect(hwnd, &r)) return std::nullopt;
    return RectF{static_cast<double>(r.left), static_cast<double>(r.top),
                 static_cast<double>(r.right - r.left), static_cast<double>(r.bottom - r.top)};
}

std::optional<RectF> DesktopWin::visible_frame_bounds(HWND hwnd) {
    if (!IsWindow(hwnd)) return std::nullopt;
    RECT r{};
    if (FAILED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof(r)))) {
        if (!GetWindowRect(hwnd, &r)) return std::nullopt;
    }
    return RectF{static_cast<double>(r.left), static_cast<double>(r.top),
                 static_cast<double>(r.right - r.left), static_cast<double>(r.bottom - r.top)};
}

std::wstring DesktopWin::window_title(HWND hwnd) {
    if (!IsWindow(hwnd)) return {};
    int len = GetWindowTextLengthW(hwnd);
    if (len <= 0) return {};
    std::wstring s(static_cast<size_t>(len + 1), L'\0');
    int copied = GetWindowTextW(hwnd, s.data(), len + 1);
    s.resize(static_cast<size_t>(std::max(0, copied)));
    return s;
}

std::optional<uint64_t> DesktopWin::process_creation_time(DWORD pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return std::nullopt;
    FILETIME create_ft{}, exit_ft{}, kern_ft{}, user_ft{};
    DWORD exit_code = 0;
    bool ok = GetProcessTimes(h, &create_ft, &exit_ft, &kern_ft, &user_ft) &&
              GetExitCodeProcess(h, &exit_code) && exit_code == STILL_ACTIVE;
    CloseHandle(h);
    if (!ok) return std::nullopt;
    ULARGE_INTEGER ui{};
    ui.LowPart = create_ft.dwLowDateTime;
    ui.HighPart = create_ft.dwHighDateTime;
    return ui.QuadPart;
}

static std::optional<HWND> wait_for_recorded_hwnd(HWND target_hwnd, DWORD pid,
                                                  const std::function<bool()>& cancelled,
                                                  std::string& error_out) {
    int absent = 0;
    for (int attempt = 0; attempt < 15; ++attempt) {
        if (cancelled()) return std::nullopt;
        if (!DesktopWin::unlocked()) {
            error_out = "Windows 已锁屏";
            return std::nullopt;
        }
        auto all_wins = enumerate_codex_windows(pid, false);
        bool in_capture = false;
        for (HWND h : all_wins) {
            if (h == target_hwnd) {
                auto b = DesktopWin::visible_frame_bounds(h);
                if (IsWindowVisible(h) && !IsIconic(h) && !is_window_cloaked(h) &&
                    b && WindowRecoveryPolicy::can_capture(*b)) {
                    return h;
                }
                in_capture = true;
            }
        }
        bool win32_exists = false;
        if (IsWindow(target_hwnd)) {
            DWORD wpid = 0;
            GetWindowThreadProcessId(target_hwnd, &wpid);
            win32_exists = (wpid == pid);
        }
        bool uia_exists = win32_exists && uia_sees_window(target_hwnd);
        if (WindowRecoveryPolicy::new_window_allowed(in_capture, win32_exists, uia_exists)) {
            ++absent;
            if (absent >= 4) return std::nullopt;
        } else {
            absent = 0;
        }
        if ((attempt == 0 || attempt == 7) && win32_exists) {
            force_foreground(target_hwnd);
        }
        Sleep(120);
    }
    error_out = "已找到原专用窗，正在等待它恢复为可采集大小，请重试";
    return std::nullopt;
}

std::shared_ptr<CodexWindowWin> DesktopWin::select_window(
    int phone_width, int phone_height,
    const std::shared_ptr<CodexWindowWin>& keeping,
    const std::function<bool()>& cancelled,
    std::string& error_out) {

    if (!unlocked()) {
        error_out = "请先解锁 Windows 屏幕";
        return nullptr;
    }

    // 1. Reuse active dedicated window if still alive
    if (keeping && keeping->process_alive()) {
        std::string wait_err;
        auto found = wait_for_recorded_hwnd(keeping->hwnd(), keeping->pid(), cancelled, wait_err);
        if (cancelled()) return nullptr;
        if (found) {
            if (keeping->available()) {
                if (!keeping->resize(phone_width, phone_height, false, error_out)) return nullptr;
                return keeping;
            }
        } else if (!wait_err.empty()) {
            error_out = wait_err;
            return nullptr;
        }
    }

    // 2. Find or launch official Codex process
    auto proc = find_running_codex();
    if (!proc) {
        std::wstring exe = find_installed_codex_exe();
        if (exe.empty()) {
            error_out = "未在此 Windows 电脑上检测到官方 Codex";
            return nullptr;
        }
        HINSTANCE hi = ShellExecuteW(nullptr, L"open", exe.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        if (reinterpret_cast<intptr_t>(hi) <= 32) {
            error_out = "未能启动官方 Codex";
            return nullptr;
        }
        for (int i = 0; i < 30; ++i) {
            if (cancelled()) return nullptr;
            Sleep(250);
            proc = find_running_codex();
            if (proc) break;
        }
        if (!proc) {
            error_out = "官方 Codex 启动超时，请确认其正常运行";
            return nullptr;
        }
    }

    // 3. Check persisted WindowMarker
    auto saved = VaultStore::load_window_marker();
    HWND candidate = nullptr;

    if (saved && saved->pid == proc->pid && saved->creation_time_100ns == proc->created) {
        std::string wait_err;
        auto found = wait_for_recorded_hwnd(reinterpret_cast<HWND>(static_cast<uintptr_t>(saved->hwnd_id)),
                                            proc->pid, cancelled, wait_err);
        if (cancelled()) return nullptr;
        if (found) {
            candidate = *found;
        } else if (!wait_err.empty()) {
            error_out = wait_err;
            return nullptr;
        }
    } else if (saved) {
        auto wins = enumerate_codex_windows(proc->pid, true);
        if (saved->phone_size) {
            std::vector<HWND> portrait;
            for (HWND h : wins) {
                auto b = visible_frame_bounds(h);
                if (b && WindowRecoveryPolicy::can_capture(*b) && (b->w / b->h) < 0.8 &&
                    std::fabs(b->w - saved->phone_size->first) <= 8.0 &&
                    std::fabs(b->h - saved->phone_size->second) <= 8.0) {
                    portrait.push_back(h);
                }
            }
            if (portrait.size() == 1) candidate = portrait.front();
        }
        if (!candidate && saved->title_hash_b64 && saved->desktop) {
            std::vector<HWND> matched;
            for (HWND h : wins) {
                auto b = visible_frame_bounds(h);
                if (b && digest_title(window_title(h)) == saved->title_hash_b64 &&
                    WindowRecoveryPolicy::approximately(*b, *saved->desktop)) {
                    matched.push_back(h);
                }
            }
            if (matched.size() == 1) candidate = matched.front();
        }
    }

    // 4. Create dedicated window if none recorded or surviving
    if (!candidate) {
        saved.reset();
        auto existing = enumerate_codex_windows(proc->pid, false);
        auto capturable = enumerate_codex_windows(proc->pid, true);

        if (capturable.empty() && existing.size() == 1) {
            force_foreground(existing.front());
            Sleep(180);
            auto b = visible_frame_bounds(existing.front());
            if (b && WindowRecoveryPolicy::can_capture(*b)) {
                candidate = existing.front();
            }
        } else if (!capturable.empty()) {
            // Request a new Codex window via Ctrl+Shift+N on an existing window, recording previous set first
            std::set<HWND> prev_set(existing.begin(), existing.end());
            send_ctrl_shift_n(capturable.front());
            for (int i = 0; i < 24; ++i) {
                if (cancelled()) return nullptr;
                Sleep(125);
                auto now_wins = enumerate_codex_windows(proc->pid, true);
                std::vector<HWND> added;
                for (HWND h : now_wins) {
                    if (prev_set.find(h) == prev_set.end()) added.push_back(h);
                }
                if (added.size() == 1) {
                    candidate = added.front();
                    break;
                }
            }
            // A failed new-window request must not silently adopt a different chat.
            if (!candidate) {
                error_out = "Codex 未建立专用窗口，请在电脑上新开一个 Codex 窗口后重试";
                return nullptr;
            }
        }
    }

    if (!candidate) {
        error_out = "暂未找到可用的 Codex 专用窗";
        return nullptr;
    }

    // 5. Persist WindowMarker immediately before calibration/resize (build 7 early registration!)
    auto cur_bounds = visible_frame_bounds(candidate);
    WindowMarker marker;
    marker.hwnd_id = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(candidate));
    marker.pid = proc->pid;
    marker.creation_time_100ns = proc->created;
    marker.phone_size = saved ? saved->phone_size : std::nullopt;
    marker.desktop = (saved && saved->desktop) ? saved->desktop : cur_bounds;
    marker.title_hash_b64 = digest_title(window_title(candidate));
    if (!marker.title_hash_b64 && saved) marker.title_hash_b64 = saved->title_hash_b64;
    VaultStore::save_window_marker(marker);

    force_foreground(candidate);
    auto result = std::make_shared<CodexWindowWin>(candidate, proc->pid, proc->created, marker);
    if (!result->resize(phone_width, phone_height, false, error_out)) {
        return nullptr;
    }
    return result;
}

bool DesktopWin::wait_stable_bounds(const std::shared_ptr<CodexWindowWin>& target,
                                    const std::function<bool()>& cancelled,
                                    RectF& stable_bounds,
                                    std::string& error_out) {
    std::optional<RectF> prev;
    for (int i = 0; i < 18; ++i) {
        if (cancelled()) return false;
        if (!unlocked()) {
            error_out = "Windows 已锁屏";
            return false;
        }
        auto cur = target->bounds();
        if (target->available() && cur && WindowRecoveryPolicy::can_capture(*cur)) {
            if (prev && WindowRecoveryPolicy::approximately(*prev, *cur, 2.0)) {
                stable_bounds = *cur;
                return true;
            }
            prev = cur;
        } else {
            prev.reset();
            if (i == 2 && IsWindow(target->hwnd())) force_foreground(target->hwnd());
        }
        Sleep(100);
    }
    error_out = "原专用窗的尺寸尚未稳定，请重试";
    return false;
}

bool DesktopWin::click(const std::shared_ptr<CodexWindowWin>& target,
                       double norm_x, double norm_y,
                       const std::function<bool()>& valid,
                       std::string& error_out) {
    if (!valid() || !unlocked() || !target || !target->available()) {
        error_out = "窗口状态已变化，请轻触重试";
        return false;
    }
    auto b = target->bounds();
    if (!b) {
        error_out = "窗口状态已变化，请轻触重试";
        return false;
    }
    int sx = static_cast<int>(std::lround(b->x + std::clamp(norm_x, 0.0, 0.9999) * b->w));
    int sy = static_cast<int>(std::lround(b->y + std::clamp(norm_y, 0.0, 0.9999) * b->h));

    // Strict Dedicated-Window Gate: verify target HWND is foreground AND directly under target point
    POINT pt{sx, sy};
    HWND under = GetAncestor(WindowFromPoint(pt), GA_ROOT);
    if (GetForegroundWindow() != target->hwnd() || under != target->hwnd()) {
        error_out = "窗口状态已变化，请轻触重试";
        return false;
    }

    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vw = std::max(1, GetSystemMetrics(SM_CXVIRTUALSCREEN));
    int vh = std::max(1, GetSystemMetrics(SM_CYVIRTUALSCREEN));
    LONG ax = static_cast<LONG>(((sx - vx) * 65535LL) / std::max(1, vw - 1));
    LONG ay = static_cast<LONG>(((sy - vy) * 65535LL) / std::max(1, vh - 1));

    INPUT move{};
    move.type = INPUT_MOUSE;
    move.mi.dx = ax;
    move.mi.dy = ay;
    move.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    SendInput(1, &move, sizeof(INPUT));

    // Re-verify right before pressing button
    if (!valid() || GetForegroundWindow() != target->hwnd() ||
        GetAncestor(WindowFromPoint(pt), GA_ROOT) != target->hwnd()) {
        error_out = "窗口状态已变化，请轻触重试";
        return false;
    }

    INPUT click_ev[2] = {};
    click_ev[0].type = INPUT_MOUSE;
    click_ev[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    click_ev[1].type = INPUT_MOUSE;
    click_ev[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
    return SendInput(2, click_ev, sizeof(INPUT)) == 2;
}

bool DesktopWin::scroll(const std::shared_ptr<CodexWindowWin>& target,
                        double norm_x, double norm_y,
                        int32_t dy_px, int32_t dx_px,
                        const std::function<bool()>& valid) {
    if (!valid() || !unlocked() || !target || !target->available()) return false;
    auto b = target->bounds();
    if (!b) return false;
    int sx = static_cast<int>(std::lround(b->x + std::clamp(norm_x, 0.0, 0.9999) * b->w));
    int sy = static_cast<int>(std::lround(b->y + std::clamp(norm_y, 0.0, 0.9999) * b->h));

    POINT pt{sx, sy};
    if (GetForegroundWindow() != target->hwnd() ||
        GetAncestor(WindowFromPoint(pt), GA_ROOT) != target->hwnd()) {
        return false;
    }

    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vw = std::max(1, GetSystemMetrics(SM_CXVIRTUALSCREEN));
    int vh = std::max(1, GetSystemMetrics(SM_CYVIRTUALSCREEN));
    LONG ax = static_cast<LONG>(((sx - vx) * 65535LL) / std::max(1, vw - 1));
    LONG ay = static_cast<LONG>(((sy - vy) * 65535LL) / std::max(1, vh - 1));

    INPUT move{};
    move.type = INPUT_MOUSE;
    move.mi.dx = ax;
    move.mi.dy = ay;
    move.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    SendInput(1, &move, sizeof(INPUT));

    bool delivered = false;
    // Scale pixel delta smoothly to Windows WHEEL_DELTA (120 per ~38px notch)
    if (dy_px != 0) {
        int wheel = static_cast<int>(std::lround(static_cast<double>(dy_px) * (120.0 / 38.0)));
        if (wheel == 0) wheel = dy_px > 0 ? 12 : -12;
        INPUT w{};
        w.type = INPUT_MOUSE;
        w.mi.dwFlags = MOUSEEVENTF_WHEEL;
        w.mi.mouseData = static_cast<DWORD>(wheel);
        delivered = (SendInput(1, &w, sizeof(INPUT)) == 1) || delivered;
    }
    if (dx_px != 0) {
        int hwheel = static_cast<int>(std::lround(static_cast<double>(-dx_px) * (120.0 / 38.0)));
        if (hwheel == 0) hwheel = dx_px > 0 ? -12 : 12;
        INPUT w{};
        w.type = INPUT_MOUSE;
        w.mi.dwFlags = MOUSEEVENTF_HWHEEL;
        w.mi.mouseData = static_cast<DWORD>(hwheel);
        delivered = (SendInput(1, &w, sizeof(INPUT)) == 1) || delivered;
    }
    return delivered;
}

bool DesktopWin::type_text(const std::shared_ptr<CodexWindowWin>& target,
                           const std::string& utf8,
                           bool confirmed,
                           std::string& error_out) {
    if (utf8.size() > 20000 || !target || !target->accepts_keyboard() || (!confirmed && !target->is_editor_focused())) {
        error_out = "请先轻点 Codex 输入框";
        return false;
    }
    std::wstring wide = utf8_to_wide(utf8);
    if (wide.empty()) return true;

    for (int modifier : {VK_SHIFT, VK_CONTROL, VK_MENU, VK_LWIN, VK_RWIN}) {
        if (GetAsyncKeyState(modifier) & 0x8000) {
            error_out = "电脑上的修饰键正在使用，请松开后重试"; return false;
        }
    }
    for (size_t i = 0; i < wide.size(); ++i) {
        if (!target->accepts_keyboard()) {
            error_out = "Codex 输入框尚未获得焦点"; return false;
        }
        wchar_t ch = wide[i];
        if (ch == L'\r' && i + 1 < wide.size() && wide[i + 1] == L'\n') continue;
        INPUT events[4]{};
        UINT count = 2;
        if (ch == L'\n' || ch == L'\r') {
            // Insert a line break in the composer; Return is a separate command.
            WORD keys[4] = {VK_SHIFT, VK_RETURN, VK_RETURN, VK_SHIFT};
            count = 4;
            for (UINT n = 0; n < count; ++n) {
                events[n].type = INPUT_KEYBOARD; events[n].ki.wVk = keys[n];
                if (n >= 2) events[n].ki.dwFlags = KEYEVENTF_KEYUP;
            }
        } else {
            events[0].type = events[1].type = INPUT_KEYBOARD;
            events[0].ki.wScan = events[1].ki.wScan = static_cast<WORD>(ch);
            events[0].ki.dwFlags = KEYEVENTF_UNICODE;
            events[1].ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
        }
        if (SendInput(count, events, sizeof(INPUT)) != count) {
            if (count == 4) SendInput(2, events + 2, sizeof(INPUT));
            error_out = "Windows 阻止了输入，请确认 Codex 没有以管理员身份运行";
            return false;
        }
    }
    return true;
}

bool DesktopWin::send_key(const std::shared_ptr<CodexWindowWin>& target,
                          const std::string& key_name,
                          bool confirmed,
                          std::string& error_out) {
    if (!target || !target->accepts_keyboard() || (!confirmed && !target->is_editor_focused())) {
        error_out = "Codex 输入框尚未获得焦点";
        return false;
    }
    WORD vk = 0;
    if (key_name == "delete") vk = VK_BACK;
    else if (key_name == "return") vk = VK_RETURN;
    else return false;

    INPUT ev[2] = {};
    ev[0].type = INPUT_KEYBOARD; ev[0].ki.wVk = vk;
    ev[1].type = INPUT_KEYBOARD; ev[1].ki.wVk = vk; ev[1].ki.dwFlags = KEYEVENTF_KEYUP;
    return SendInput(2, ev, sizeof(INPUT)) == 2;
}

} // namespace premote
