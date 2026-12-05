#pragma once

#include "wire_format.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>

namespace premote {

class CaptureWin {
public:
    using OutputCallback = std::function<void(PackedPicture)>;
    using FailedCallback = std::function<void()>;

    CaptureWin(OutputCallback output, FailedCallback failed);
    ~CaptureWin();

    CaptureWin(const CaptureWin&) = delete;
    CaptureWin& operator=(const CaptureWin&) = delete;

    bool start(HWND hwnd, DWORD pid, const RectF& frame);
    void stop();

    void ready();
    void interact();
    void request_keyframe();
    void set_quality(int level); // 0 = 450kbps/30fps, 1 = 300kbps/30fps, 2 = 300kbps/24fps

private:
    void capture_loop(HWND hwnd, DWORD pid, int out_w, int out_h);

    OutputCallback output_;
    FailedCallback failed_;

    std::mutex mu_;
    std::condition_variable cv_;
    std::atomic<bool> stopped_{false};
    bool waiting_ = false;
    bool force_key_ = true;
    int quality_ = 0;
    std::chrono::steady_clock::time_point motion_until_{};
    std::thread worker_;
};

} // namespace premote
