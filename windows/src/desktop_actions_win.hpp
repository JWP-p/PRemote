#pragma once

#include "codex_window_win.hpp"

namespace premote {

class DesktopActionsWin {
public:
    static bool shortcut(const std::shared_ptr<CodexWindowWin>& target,
                         const std::string& name, const std::function<bool()>& valid,
                         std::string& error);
    static bool focused_editor(HWND window);
    static bool wake_display();
};

} // namespace premote
