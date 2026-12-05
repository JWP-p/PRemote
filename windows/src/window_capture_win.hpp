#pragma once

#include "wire_format.hpp"
#include <windows.h>
#include <memory>

namespace premote {

// Owns a Windows Graphics Capture session for one HWND. Never captures a monitor.
// All calls, including destruction, belong to the same WinRT MTA capture thread.
class WindowCaptureWin {
public:
    WindowCaptureWin();
    ~WindowCaptureWin();
    bool start(HWND window);
    // 1: a fresh BGRA frame, 0: no frame yet, -1: session/device failure.
    int read(Bytes& pixels, int& width, int& height);
private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace premote
