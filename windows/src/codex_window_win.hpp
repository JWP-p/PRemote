#pragma once

#include "wire_format.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace premote {

class CodexWindowWin {
public:
    CodexWindowWin(HWND hwnd, DWORD pid, uint64_t creation_time, WindowMarker marker);

    HWND hwnd() const { return hwnd_; }
    DWORD pid() const { return pid_; }
    uint64_t creation_time() const { return creation_time_; }

    bool available() const;
    bool process_alive() const;
    std::optional<RectF> bounds() const;
    std::optional<RectF> client_screen_bounds() const;

    bool resize(int phone_width, int phone_height, bool keyboard, std::string& error_out);
    void restore();

    bool bring_forward(const std::function<bool()>& valid, std::string& error_out);
    bool accepts_keyboard() const;
    bool is_editor_focused() const;

private:
    HWND hwnd_ = nullptr;
    DWORD pid_ = 0;
    uint64_t creation_time_ = 0;
    WindowMarker marker_;
    std::optional<RectF> applied_;
};

class DesktopWin {
public:
    static void set_session_locked(bool locked);
    static bool unlocked();

    static std::optional<RectF> window_bounds(HWND hwnd);
    static std::optional<RectF> visible_frame_bounds(HWND hwnd);
    static std::wstring window_title(HWND hwnd);
    static std::optional<uint64_t> process_creation_time(DWORD pid);

    static std::shared_ptr<CodexWindowWin> select_window(
        int phone_width, int phone_height,
        const std::shared_ptr<CodexWindowWin>& keeping,
        const std::function<bool()>& cancelled,
        std::string& error_out);

    static bool wait_stable_bounds(
        const std::shared_ptr<CodexWindowWin>& target,
        const std::function<bool()>& cancelled,
        RectF& stable_bounds,
        std::string& error_out);

    // Strict dedicated-window input gate
    static bool click(const std::shared_ptr<CodexWindowWin>& target,
                      double norm_x, double norm_y,
                      const std::function<bool()>& valid,
                      std::string& error_out);

    static bool scroll(const std::shared_ptr<CodexWindowWin>& target,
                       double norm_x, double norm_y,
                       int32_t dy_px, int32_t dx_px,
                       const std::function<bool()>& valid);

    static bool type_text(const std::shared_ptr<CodexWindowWin>& target,
                          const std::string& utf8,
                          bool confirmed,
                          std::string& error_out);

    static bool send_key(const std::shared_ptr<CodexWindowWin>& target,
                         const std::string& key_name,
                         bool confirmed,
                         std::string& error_out);
};

} // namespace premote
