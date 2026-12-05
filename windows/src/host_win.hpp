#pragma once

#include "capture_win.hpp"
#include "codex_window_win.hpp"
#include "crypto_win.hpp"
#include "qr.hpp"
#include "transport_win.hpp"
#include "vault_win.hpp"

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace premote {

struct HostSnapshot {
    std::string status = "正在准备服务…";
    bool online = false;
    bool tailnet_ready = false;
    bool paired = false;
    bool has_identity = false;
    bool paused = false;
    bool starts_at_login = false;
    bool watchdog = false;
    bool prevent_idle_sleep = false;
    bool invitation_copyable = false;
    std::string login_url;
    std::optional<QrCode> invitation_qr;
    std::optional<std::string> pending_approval;
};

class HostWin {
public:
    HostWin();
    ~HostWin();

    HostWin(const HostWin&) = delete;
    HostWin& operator=(const HostWin&) = delete;

    std::function<void()> on_state_changed;

    void start();
    void stop();
    void tick(); // Called every 400ms on UI thread (or timer)
    void poll_transport();

    HostSnapshot snapshot() const;

    void make_invitation(std::string enrollment_key);
    void close_invitation();
    std::string current_invitation() const;
    void approve_pairing();
    void decline_pairing();
    void forget_phone();
    void set_paused(bool value);
    void set_auto_start(bool value);
    void set_watchdog(bool value);
    void set_prevent_idle_sleep(bool value);

private:
    struct Command {
        std::string type;
        std::optional<std::string> session;
        std::optional<uint64_t> index;
        std::optional<double> x;
        std::optional<double> y;
        std::optional<double> dx;
        std::optional<double> dy;
        std::optional<int> width;
        std::optional<int> height;
        std::optional<std::string> request;
        std::optional<std::string> text;
        std::optional<bool> flag;
        std::optional<bool> keyboard;
        std::optional<std::string> platform;

        Json to_json() const;
        static std::optional<Command> from_json(const Json& j);
    };

    using Clock = std::chrono::steady_clock;

    struct Worker {
        std::shared_ptr<std::atomic_bool> finished;
        std::jthread thread;
    };

    void notify_ui();
    void load_locked();
    void connect_locked();
    bool advance_tailnet_locked();
    void begin_hello_locked();
    void complete_hello_locked(const Json& j);
    void authenticated_locked();
    void receive_ws_locked(const WsMessage& msg);
    void handle_command_locked(const Command& cmd);
    void run_shortcut_locked(const Command& cmd);
    void open_window_locked(int width, int height, bool retrying_capture);
    void announce_window_locked(const std::string& session_id);
    void recover_first_frame_or_report_locked(const std::string& message);
    void resize_window_locked(const Command& cmd, const std::string& session_id);
    void update_size_locked(const std::optional<RectF>& bounds);
    void handle_pointer_locked(const Command& cmd, const std::string& session_id);
    void on_picture(PackedPicture pic, uint64_t capture_gen);
    void flush_video_locked();
    void observe_progress_locked(uint64_t shown, uint64_t sent);
    void send_command_locked(const Command& cmd);
    void send_notice_locked(const std::string& text);
    void clear_invite_locked();
    void reset_peer_locked();
    void stop_capture_locked(bool restore_window);
    void launch_worker_locked(std::function<void()> work);

    mutable std::mutex mu_;
    bool booted_ = false;
    bool shutting_down_ = false;

    std::string status_ = "正在准备服务…";
    bool online_ = false;
    bool paired_ = false;
    std::string tailnet_address_;
    std::string tailnet_login_url_;
    HostSettings settings_{};
    bool starts_at_login_ = false;

    std::optional<VaultRecord> credentials_;
    std::string invitation_;
    bool invitation_contains_enrollment_ = false;
    std::optional<QrCode> invitation_qr_;
    std::optional<Bytes> pairing_secret_;
    std::optional<std::chrono::system_clock::time_point> invite_deadline_;

    std::optional<Bytes> pending_phone_;
    std::optional<std::string> pending_approval_;
    std::optional<WireHello> host_hello_;
    std::optional<EphemeralKeyPair> ephemeral_;
    std::unique_ptr<EncryptedChannel> channel_;

    std::optional<Clock::time_point> authorized_until_;
    std::optional<Clock::time_point> activity_;
    std::optional<Clock::time_point> retry_at_;

    TailnetTransport wire_;
    std::shared_ptr<CodexWindowWin> target_;
    std::shared_ptr<CodexWindowWin> restore_on_unlock_;
    std::unique_ptr<CaptureWin> capture_;
    uint64_t capture_gen_ = 0;
    std::atomic<uint64_t> active_open_gen_{0};
    bool opening_in_flight_ = false;
    bool resize_in_flight_ = false;
    bool pointer_in_flight_ = false;
    bool shortcut_in_flight_ = false;
    std::optional<std::pair<Command, Clock::time_point>> pending_scroll_;

    std::optional<Clock::time_point> first_frame_deadline_;
    bool capture_was_retried_ = false;
    std::optional<std::string> session_id_;
    std::vector<Worker> workers_;
    std::optional<PackedPicture> last_picture_;
    std::optional<PackedPicture> pending_picture_;
    std::mutex capture_updates_mu_;
    std::optional<std::pair<uint64_t, PackedPicture>> captured_picture_;
    std::optional<uint64_t> capture_failure_;
    uint64_t minimum_index_ = 1;
    std::optional<Clock::time_point> last_keyframe_;
    std::optional<std::pair<uint64_t, uint64_t>> last_progress_;
    int pressure_ = 0;
    int healthy_ = 0;
    int quality_ = 0;

    std::optional<std::pair<int, int>> normal_viewport_;
    std::optional<std::tuple<int, int, bool>> resized_viewport_;
    std::optional<std::pair<double, double>> live_size_;
    bool resume_after_unlock_ = false;
    bool editing_ = false;
    bool verified_tap_ = false;
    bool confirmed_editor_ = false;
};

} // namespace premote
