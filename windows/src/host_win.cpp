#include "host_win.hpp"
#include "desktop_actions_win.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <utility>

namespace premote {

Json HostWin::Command::to_json() const {
    Json j = Json::object();
    j["type"] = type;
    if (session) j["session"] = *session;
    if (index) j["index"] = static_cast<double>(*index);
    if (x) j["x"] = *x;
    if (y) j["y"] = *y;
    if (dx) j["dx"] = *dx;
    if (dy) j["dy"] = *dy;
    if (width) j["width"] = *width;
    if (height) j["height"] = *height;
    if (request) j["request"] = *request;
    if (text) j["text"] = *text;
    if (flag) j["flag"] = *flag;
    if (keyboard) j["keyboard"] = *keyboard;
    if (platform) j["platform"] = *platform;
    return j;
}

std::optional<HostWin::Command> HostWin::Command::from_json(const Json& j) {
    auto type = j.get_string("type");
    if (!type) return std::nullopt;
    Command c;
    c.type = *type;
    c.session = j.get_string("session");
    c.index = j.get_uint64("index");
    c.x = j.get_double("x");
    c.y = j.get_double("y");
    c.dx = j.get_double("dx");
    c.dy = j.get_double("dy");
    if (auto w = j.get_int64("width")) c.width = static_cast<int>(*w);
    if (auto h = j.get_int64("height")) c.height = static_cast<int>(*h);
    c.request = j.get_string("request");
    c.text = j.get_string("text");
    c.flag = j.get_bool("flag");
    c.keyboard = j.get_bool("keyboard");
    return c;
}

HostWin::HostWin() = default;

HostWin::~HostWin() {
    stop();
}

void HostWin::notify_ui() {
    if (on_state_changed) on_state_changed();
}

HostSnapshot HostWin::snapshot() const {
    std::lock_guard<std::mutex> lk(mu_);
    HostSnapshot state;
    state.status = status_;
    state.online = online_;
    state.tailnet_ready = !tailnet_address_.empty();
    state.paired = paired_;
    state.has_identity = credentials_.has_value();
    state.paused = settings_.paused;
    state.starts_at_login = starts_at_login_;
    state.watchdog = settings_.watchdog;
    state.prevent_idle_sleep = settings_.prevent_idle_sleep;
    state.login_url = tailnet_login_url_;
    state.invitation_copyable = !invitation_.empty() && !invitation_contains_enrollment_;
    state.invitation_qr = invitation_qr_;
    state.pending_approval = pending_approval_;
    return state;
}

void HostWin::start() {
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (booted_) return;
        booted_ = true;
        shutting_down_ = false;
        load_locked();
    }
    notify_ui();
}

void HostWin::stop() {
    std::vector<Worker> finishing;
    {
        std::lock_guard<std::mutex> lk(mu_);
        shutting_down_ = true;
        reset_peer_locked();
        wire_.stop();
        finishing.swap(workers_);
    }
    finishing.clear();
    VaultStore::update_power_keepalive(false);
}

void HostWin::launch_worker_locked(std::function<void()> work) {
    std::erase_if(workers_, [](const Worker& worker) { return worker.finished->load(); });
    auto finished = std::make_shared<std::atomic_bool>(false);
    workers_.push_back({finished, std::jthread([finished, work = std::move(work)] {
        work();
        finished->store(true);
    })});
}

void HostWin::load_locked() {
    settings_ = VaultStore::load_settings();
    starts_at_login_ = VaultStore::is_auto_start_enabled();
    VaultStore::start_watchdog_if_needed(settings_.watchdog);
    credentials_ = VaultStore::load();
    if (!credentials_) {
        status_ = "无法读取或初始化本机加密凭据";
        return;
    }
    paired_ = credentials_->paired_phone.has_value();
    if (settings_.paused) status_ = "远控已暂停";
    else connect_locked();
}

void HostWin::make_invitation(std::string enrollment_key) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!credentials_ || settings_.paused || tailnet_address_.empty() || pending_approval_) return;
        if (!valid_enrollment_key(enrollment_key)) {
            status_ = "请输入 Tailscale 的一次性入网密钥";
        } else {
            auto endpoint = TailnetTransport::endpoint(credentials_->transport_seed);
            auto secret = crypto::random_bytes(32);
            auto deadline = std::chrono::system_clock::now() + std::chrono::seconds(300);
            auto expires = std::chrono::duration_cast<std::chrono::seconds>(deadline.time_since_epoch()).count();
            if (endpoint && secret) {
                auto inv = crypto::build_invitation(credentials_->tailnet, *endpoint + "@" + tailnet_address_,
                                                    credentials_->identity, *secret, expires, enrollment_key);
                auto qr = inv ? QrCode::encode_text(*inv) : std::nullopt;
                if (inv && qr) {
                    invitation_ = std::move(*inv);
                    invitation_qr_ = std::move(*qr);
                    pairing_secret_ = std::move(*secret);
                    invite_deadline_ = deadline;
                    invitation_contains_enrollment_ = !enrollment_key.empty();
                    status_ = "请打开手机 PRemote 扫码";
                } else {
                    status_ = "无法生成配对二维码";
                }
            } else {
                status_ = "系统未能生成安全密钥";
            }
        }
    }
    SecureZeroMemory(enrollment_key.data(), enrollment_key.size());
    notify_ui();
}

std::string HostWin::current_invitation() const {
    std::lock_guard<std::mutex> lk(mu_);
    return invitation_contains_enrollment_ ? std::string{} : invitation_;
}

void HostWin::close_invitation() {
    {
        std::lock_guard<std::mutex> lk(mu_);
        clear_invite_locked();
        if (!online_) status_ = paired_ ? "私网就绪，等待手机连接" : "私网就绪，可以配对";
    }
    notify_ui();
}

void HostWin::clear_invite_locked() {
    SecureZeroMemory(invitation_.data(), invitation_.size());
    invitation_.clear();
    invitation_contains_enrollment_ = false;
    invitation_qr_.reset();
    pairing_secret_.reset();
    invite_deadline_.reset();
}

void HostWin::approve_pairing() {
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!pending_phone_ || !credentials_ || !channel_ || !pending_approval_) return;
        auto updated = *credentials_;
        updated.paired_phone = pending_phone_;
        if (!VaultStore::save(updated)) {
            status_ = "未能保存配对凭据";
            return;
        }
        credentials_ = std::move(updated);
        paired_ = true;
        wire_.authorize_phone(credentials_->paired_phone);
        pending_phone_.reset();
        pending_approval_.reset();
        clear_invite_locked();
        authenticated_locked();
    }
    notify_ui();
}

void HostWin::decline_pairing() {
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (pending_approval_) {
            Command c;
            c.type = "denied";
            send_command_locked(c);
        }
        reset_peer_locked();
        connect_locked();
    }
    notify_ui();
}

void HostWin::forget_phone() {
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!credentials_) return;
        auto updated = *credentials_;
        updated.paired_phone.reset();
        if (!VaultStore::save(updated)) {
            status_ = "未能更新本机配对记录";
            return;
        }
        credentials_ = std::move(updated);
        paired_ = false;
        wire_.authorize_phone(std::nullopt);
        clear_invite_locked();
        settings_.paused = false;
        VaultStore::save_settings(settings_);
        connect_locked();
    }
    notify_ui();
}

void HostWin::set_paused(bool value) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        settings_.paused = value;
        VaultStore::save_settings(settings_);
        if (value) {
            retry_at_.reset();
            reset_peer_locked();
            wire_.stop();
            tailnet_address_.clear();
            tailnet_login_url_.clear();
            clear_invite_locked();
            status_ = "远控已暂停";
        } else {
            connect_locked();
        }
    }
    notify_ui();
}

void HostWin::set_auto_start(bool value) {
    VaultStore::set_auto_start(value);
    {
        std::lock_guard<std::mutex> lk(mu_);
        starts_at_login_ = VaultStore::is_auto_start_enabled();
    }
    notify_ui();
}

void HostWin::set_watchdog(bool value) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        settings_.watchdog = value;
        VaultStore::save_settings(settings_);
    }
    VaultStore::start_watchdog_if_needed(value);
    notify_ui();
}

void HostWin::set_prevent_idle_sleep(bool value) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        settings_.prevent_idle_sleep = value;
        VaultStore::save_settings(settings_);
    }
    if (!value) VaultStore::update_power_keepalive(false);
    notify_ui();
}

void HostWin::connect_locked() {
    if (settings_.paused || !credentials_) return;
    retry_at_.reset();
    wire_.close_stream();
    reset_peer_locked();
    if (!wire_.started() &&
        !wire_.start(VaultStore::data_dir() + L"\\Tailnet", credentials_->transport_seed,
                     credentials_->tailnet.phone_token)) {
        status_ = "内置 Tailscale 启动失败，正在重试…";
        retry_at_ = Clock::now() + std::chrono::seconds(2);
        return;
    }
    if (!wire_.authorize_phone(credentials_->paired_phone)) {
        wire_.stop();
        status_ = "本机手机工具通道初始化失败，正在重试…";
        retry_at_ = Clock::now() + std::chrono::seconds(2);
        return;
    }
    status_ = "正在启动内置 Tailscale…";
    advance_tailnet_locked();
}

bool HostWin::advance_tailnet_locked() {
    if (!wire_.started() || settings_.paused) return false;
    auto state = wire_.status();
    const auto old_status = status_;
    const auto old_address = tailnet_address_;
    const auto old_login = tailnet_login_url_;
    if (state.phase == "ready" && !state.address.empty()) {
        if (old_address != state.address && !old_address.empty()) clear_invite_locked();
        tailnet_address_ = std::move(state.address);
        tailnet_login_url_.clear();
        if (!wire_.has_stream()) {
            if (wire_.open_stream()) {
                status_ = paired_ ? "私网就绪，等待手机连接" : "私网就绪，可以配对";
            } else {
                status_ = "私网已就绪，正在准备连接…";
            }
        }
    } else {
        tailnet_address_.clear();
        tailnet_login_url_.clear();
        if (state.phase == "login") {
            if (state.login_url.starts_with("https://login.tailscale.com/")) {
                tailnet_login_url_ = std::move(state.login_url);
            }
            status_ = "登录 Tailscale 以启用内置直连";
        } else if (state.phase == "approval") {
            status_ = "请在 Tailscale 管理页批准这台电脑";
        } else if (state.phase == "error") {
            wire_.stop();
            status_ = "内置 Tailscale 暂时未就绪，正在重试…";
            retry_at_ = Clock::now() + std::chrono::seconds(2);
        }
    }
    return old_status != status_ || old_address != tailnet_address_ || old_login != tailnet_login_url_;
}

void HostWin::begin_hello_locked() {
    reset_peer_locked();
    if (!credentials_) return;
    auto eph = crypto::generate_ephemeral();
    if (!eph) return;
    auto hello = crypto::build_host_hello(credentials_->identity, *eph, credentials_->tailnet.group);
    if (!hello) return;
    ephemeral_ = std::move(*eph);
    host_hello_ = std::move(*hello);
    wire_.put_text(host_hello_->to_json().dump());
    status_ = "正在验证手机身份…";
}

void HostWin::complete_hello_locked(const Json& j) {
    if (channel_ || !host_hello_ || !ephemeral_ || !credentials_) {
        throw std::runtime_error("auth");
    }
    auto phone = WireHello::from_json(j);
    if (!phone) throw std::runtime_error("auth");

    std::optional<Bytes> active_secret;
    if (invite_deadline_ && *invite_deadline_ > std::chrono::system_clock::now()) {
        active_secret = pairing_secret_;
    }

    auto allowed = crypto::validate_phone_hello(
        *phone, credentials_->tailnet.group, host_hello_->nonce,
        credentials_->paired_phone, active_secret);
    if (!allowed) throw std::runtime_error("auth");

    auto derived = crypto::derive_channel(*host_hello_, *phone, credentials_->tailnet.group, *ephemeral_);
    if (!derived || !derived->channel) throw std::runtime_error("auth");

    channel_ = std::move(derived->channel);
    host_hello_.reset();
    ephemeral_.reset();

    if (!credentials_->paired_phone) {
        pending_phone_ = std::move(*allowed);
        pending_approval_ = derived->confirmation_code;
        Command verify;
        verify.type = "pair-check";
        verify.text = pending_approval_;
        send_command_locked(verify);
        status_ = "请在两端核对 6 位配对码";
    } else {
        authenticated_locked();
    }
}

void HostWin::authenticated_locked() {
    authorized_until_ = Clock::now() + std::chrono::seconds(12);
    online_ = true;
    clear_invite_locked();
    status_ = "手机已通过 Tailscale 私网连接";
    Command ok;
    ok.type = "accepted";
    ok.platform = "windows";
    send_command_locked(ok);
}

void HostWin::receive_ws_locked(const WsMessage& msg) {
    try {
        if (!msg.is_binary) {
            if (msg.text.size() > 4096) throw std::runtime_error("message too large");
            auto j = Json::parse(msg.text);
            if (!j || !j->is_object()) throw std::runtime_error("invalid message");
            auto op = j->get_string("op");
            if (op == "peer" && j->get_bool("online").value_or(false)) {
                begin_hello_locked();
            } else if (op == "hello") {
                complete_hello_locked(*j);
            }
        } else {
            if (!channel_ || pending_approval_) return;
            auto opened = channel_->open(msg.binary);
            if (!opened || opened->empty() || (*opened)[0] != 0 || opened->size() > 32768) {
                throw std::runtime_error("invalid frame");
            }
            std::string_view payload(reinterpret_cast<const char*>(opened->data() + 1), opened->size() - 1);
            auto j = Json::parse(payload);
            if (!j) throw std::runtime_error("invalid command");
            auto command = Command::from_json(*j);
            if (!command) throw std::runtime_error("invalid command");
            handle_command_locked(*command);
        }
    } catch (...) {
        wire_.close_stream();
        reset_peer_locked();
        status_ = "设备验证未通过，请重新连接";
    }
}

void HostWin::poll_transport() {
    bool changed = false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (shutting_down_ || !wire_.has_stream()) return;
        const auto was_online = online_;
        const auto old_status = status_;
        const auto approval = pending_approval_;
        for (int i = 0; i < 16; ++i) {
            WsMessage message;
            int count = wire_.next(message);
            if (count == 0) break;
            if (count < 0) {
                wire_.close_stream();
                reset_peer_locked();
                status_ = "私网就绪，等待手机重连";
                break;
            }
            receive_ws_locked(message);
        }

        std::optional<std::pair<uint64_t, PackedPicture>> picture;
        std::optional<uint64_t> failed;
        {
            std::lock_guard<std::mutex> capture_guard(capture_updates_mu_);
            picture = std::exchange(captured_picture_, std::nullopt);
            failed = std::exchange(capture_failure_, std::nullopt);
        }
        if (failed && capture_gen_ == *failed) {
            recover_first_frame_or_report_locked("画面同步已暂停，请轻点重试");
        }
        if (picture && capture_gen_ == picture->first && online_ && DesktopWin::unlocked() &&
            authorized_until_ && *authorized_until_ > Clock::now()) {
            pending_picture_ = std::move(picture->second);
        }
        flush_video_locked();
        changed = was_online != online_ || old_status != status_ || approval != pending_approval_;
    }
    if (changed) notify_ui();
}

void HostWin::handle_command_locked(const Command& cmd) {
    auto now = Clock::now();
    if (!online_ || !authorized_until_ || *authorized_until_ <= now) return;

    if (cmd.type == "lease") {
        authorized_until_ = now + std::chrono::seconds(10);
        if (cmd.session && session_id_ && *cmd.session == *session_id_ &&
            cmd.index && last_picture_ && *cmd.index > 0 && *cmd.index <= last_picture_->number) {
            first_frame_deadline_.reset();
            observe_progress_locked(*cmd.index, last_picture_->number);
        }
        return;
    }
    if (cmd.type == "stop") {
        stop_capture_locked(true);
        resume_after_unlock_ = false;
        return;
    }
    if (cmd.type == "open") {
        if (!cmd.width || !cmd.height || *cmd.width < 150 || *cmd.width > 10000 ||
            *cmd.height < 150 || *cmd.height > 10000) return;
        normal_viewport_ = std::make_pair(*cmd.width, *cmd.height);
        if (DesktopWin::unlocked()) {
            open_window_locked(*cmd.width, *cmd.height, false);
        } else {
            resume_after_unlock_ = true;
            Command c;
            c.type = "locked";
            c.flag = DesktopActionsWin::wake_display();
            c.text = "Windows 已锁屏，请在电脑上解锁后自动恢复";
            send_command_locked(c);
        }
        return;
    }

    if (cmd.type == "shortcut") { run_shortcut_locked(cmd); return; }
    if (!session_id_ || !cmd.session || *cmd.session != *session_id_ || !DesktopWin::unlocked() || !target_) return;

    if (cmd.type == "tap" || cmd.type == "scroll" || cmd.type == "text" || cmd.type == "key") {
        activity_ = now;
    }

    if (cmd.type == "tap" || cmd.type == "scroll") {
        handle_pointer_locked(cmd, *session_id_);
    } else if (cmd.type == "keyboard") {
        if (!verified_tap_ || !target_->accepts_keyboard()) return;
        editing_ = true;
        confirmed_editor_ = true;
        Command resp;
        resp.type = "tap-result";
        resp.request = cmd.request;
        resp.keyboard = true;
        send_command_locked(resp);
    } else if (cmd.type == "keyboard-end") {
        editing_ = false;
        confirmed_editor_ = false;
    } else if (cmd.type == "text") {
        if (!editing_ || !cmd.text) return;
        std::string err;
        if (DesktopWin::type_text(target_, *cmd.text, confirmed_editor_, err)) {
            if (capture_) capture_->interact();
        } else if (!err.empty()) {
            send_notice_locked(err);
        }
    } else if (cmd.type == "key") {
        if (!editing_ || !cmd.text) return;
        std::string err;
        if (DesktopWin::send_key(target_, *cmd.text, confirmed_editor_, err)) {
            if (capture_) capture_->interact();
        } else if (!err.empty()) {
            send_notice_locked(err);
        }
    } else if (cmd.type == "viewport") {
        resize_window_locked(cmd, *session_id_);
    } else if (cmd.type == "keyframe") {
        if (!last_keyframe_ || (now - *last_keyframe_) >= std::chrono::milliseconds(275)) {
            last_keyframe_ = now;
            if (capture_) capture_->request_keyframe();
        }
    }
}

void HostWin::open_window_locked(int width, int height, bool retrying_capture) {
    if (opening_in_flight_ && !retrying_capture) {
        if (session_id_) {
            announce_window_locked(*session_id_);
            if (capture_) capture_->request_keyframe();
        } else {
            Command c;
            c.type = "opening";
            send_command_locked(c);
        }
        return;
    }

    auto current = target_;
    stop_capture_locked(false);
    target_ = current;
    uint64_t gen = ++capture_gen_;
    active_open_gen_.store(gen, std::memory_order_release);
    opening_in_flight_ = true;
    capture_was_retried_ = retrying_capture;
    activity_ = Clock::now();
    {
        Command c;
        c.type = "opening";
        send_command_locked(c);
    }

    launch_worker_locked([this, gen, width, height, current]() {
        auto cancelled = [this, gen]() {
            return active_open_gen_.load(std::memory_order_acquire) != gen;
        };
        std::string err;
        auto window = DesktopWin::select_window(width, height, current, cancelled, err);
        if (cancelled()) {
            if (window && window != current) window->restore();
            return;
        }
        if (!window) {
            std::lock_guard<std::mutex> lk(mu_);
            if (capture_gen_ != gen) return;
            opening_in_flight_ = false;
            stop_capture_locked(true);
            send_notice_locked(err.empty() ? "暂未找到可用的 Codex 专用窗" : err);
            Command c; c.type = "unavailable";
            send_command_locked(c);
            return;
        }

        RectF frame{};
        if (!DesktopWin::wait_stable_bounds(window, cancelled, frame, err)) {
            if (cancelled()) return;
            std::lock_guard<std::mutex> lk(mu_);
            if (capture_gen_ != gen) return;
            opening_in_flight_ = false;
            stop_capture_locked(true);
            send_notice_locked(err.empty() ? "原专用窗的尺寸尚未稳定，请重试" : err);
            Command c; c.type = "unavailable";
            send_command_locked(c);
            return;
        }

        std::lock_guard<std::mutex> lk(mu_);
        if (capture_gen_ != gen || !online_ || shutting_down_) return;
        opening_in_flight_ = false;
        target_ = window;
        live_size_ = std::make_pair(frame.w, frame.h);
        resized_viewport_ = std::make_tuple(width, height, false);
        std::string sid = crypto::random_uuid_upper();
        session_id_ = sid;

        auto cap = std::make_unique<CaptureWin>(
            [this, gen](PackedPicture pic) { on_picture(std::move(pic), gen); },
            [this, gen]() {
                std::lock_guard<std::mutex> lk2(capture_updates_mu_);
                capture_failure_ = gen;
            });

        if (!cap->start(window->hwnd(), window->pid(), frame)) {
            stop_capture_locked(true);
            send_notice_locked("未能启动窗口画面采集");
            Command c; c.type = "unavailable";
            send_command_locked(c);
            return;
        }
        capture_ = std::move(cap);
        first_frame_deadline_ = Clock::now() + std::chrono::seconds(7);
        announce_window_locked(sid);
    });
}

void HostWin::announce_window_locked(const std::string& sid) {
    Command c;
    c.type = "window";
    c.session = sid;
    send_command_locked(c);
}

void HostWin::recover_first_frame_or_report_locked(const std::string& message) {
    auto now = Clock::now();
    if (first_frame_deadline_ && !capture_was_retried_ && online_ && DesktopWin::unlocked() &&
        authorized_until_ && *authorized_until_ > now && normal_viewport_) {
        open_window_locked(normal_viewport_->first, normal_viewport_->second, true);
        return;
    }
    stop_capture_locked(true);
    send_notice_locked(message);
    Command c;
    c.type = "unavailable";
    send_command_locked(c);
}

void HostWin::resize_window_locked(const Command& cmd, const std::string& sid) {
    if (!cmd.width || !cmd.height || !cmd.keyboard) return;
    int w = *cmd.width, h = *cmd.height;
    bool kb = *cmd.keyboard;
    if ((kb && !editing_) || w < 150 || w > 10000 || h < 150 || h > 10000) return;

    bool is_reset = cmd.flag.value_or(false) && !kb;
    auto req_tuple = std::make_tuple(w, h, kb);
    if (!is_reset && resized_viewport_ && *resized_viewport_ == req_tuple) return;
    if (resize_in_flight_) return;

    resize_in_flight_ = true;
    auto win = target_;
    launch_worker_locked([this, win, w, h, kb, is_reset, sid]() {
        std::string err;
        bool ok = win && win->resize(w, h, kb, err);
        std::lock_guard<std::mutex> lk(mu_);
        resize_in_flight_ = false;
        if (!session_id_ || *session_id_ != sid) return;
        if (ok) {
            resized_viewport_ = std::make_tuple(w, h, kb);
            update_size_locked(win->bounds());
            if (capture_) {
                capture_->interact();
                if (is_reset) capture_->request_keyframe();
            }
        } else if (!err.empty()) {
            send_notice_locked(err);
        }
    });
}

void HostWin::update_size_locked(const std::optional<RectF>& bounds) {
    if (!bounds || bounds->w <= 0 || bounds->h <= 0) return;
    if (live_size_ && std::fabs(bounds->w - live_size_->first) < 3.0 &&
        std::fabs(bounds->h - live_size_->second) < 3.0) {
        return;
    }
    live_size_ = std::make_pair(bounds->w, bounds->h);
    minimum_index_ = (last_picture_ ? last_picture_->number : 0) + 1;
    if (capture_) capture_->request_keyframe();
}

void HostWin::handle_pointer_locked(const Command& cmd, const std::string& sid) {
    if (!cmd.x || !cmd.y || *cmd.x < 0.0 || *cmd.x > 1.0 || *cmd.y < 0.0 || *cmd.y > 1.0) return;
    if (!cmd.index || !last_picture_ || *cmd.index < minimum_index_ || *cmd.index > last_picture_->number) return;
    if (resize_in_flight_) return;
    double dx = cmd.dx.value_or(0.0);
    double dy = cmd.dy.value_or(0.0);
    if (std::fabs(dx) > 0.15 || std::fabs(dy) > 0.15) return;

    auto now = Clock::now();
    if (pointer_in_flight_) {
        if (cmd.type == "scroll") {
            Command combined = cmd;
            auto received_at = now;
            if (pending_scroll_ && (now - pending_scroll_->second) < std::chrono::milliseconds(85) &&
                pending_scroll_->first.x == cmd.x && pending_scroll_->first.y == cmd.y &&
                pending_scroll_->first.index.value_or(0) >= minimum_index_ &&
                pending_scroll_->first.dx.has_value() == cmd.dx.has_value()) {
                if (cmd.dx) combined.dx = std::clamp(*cmd.dx + pending_scroll_->first.dx.value_or(0.0), -0.15, 0.15);
                if (cmd.dy) combined.dy = std::clamp(*cmd.dy + pending_scroll_->first.dy.value_or(0.0), -0.15, 0.15);
                received_at = pending_scroll_->second;
            }
            pending_scroll_ = std::make_pair(std::move(combined), received_at);
        }
        return;
    }

    pointer_in_flight_ = true;
    if (capture_) capture_->interact();
    auto win = target_;
    auto pic_w = last_picture_->width;
    auto pic_h = last_picture_->height;
    auto pic_reg = last_picture_->region;
    uint64_t frame_idx = *cmd.index;
    auto expected_size = live_size_;

    launch_worker_locked([this, cmd, sid, win, pic_w, pic_h, pic_reg, frame_idx, expected_size, now]() {
        auto is_valid = [this, sid, frame_idx]() {
            std::lock_guard<std::mutex> lk(mu_);
            auto t = Clock::now();
            return session_id_ && *session_id_ == sid &&
                   authorized_until_ && *authorized_until_ > t &&
                   DesktopWin::unlocked() && frame_idx >= minimum_index_ && !resize_in_flight_;
        };

        std::string err;
        bool ok_front = win && win->bring_forward(is_valid, err);
        if (ok_front && is_valid()) {
            auto b = win->bounds();
            if (b && expected_size &&
                std::fabs(b->w - expected_size->first) <= 4.0 &&
                std::fabs(b->h - expected_size->second) <= 4.0) {
                double vis_aspect = (static_cast<double>(pic_w) * pic_reg.width) /
                                    (static_cast<double>(pic_h) * pic_reg.height);
                if (std::fabs(vis_aspect / (b->w / b->h) - 1.0) < 0.05) {
                    if (cmd.type == "tap") {
                        {
                            std::lock_guard<std::mutex> lk(mu_);
                            editing_ = false;
                            verified_tap_ = false;
                            confirmed_editor_ = false;
                        }
                        if (DesktopWin::click(win, *cmd.x, *cmd.y, is_valid, err)) {
                            Sleep(35);
                            if (is_valid()) {
                                bool accepts = win->accepts_keyboard();
                                bool is_edit = accepts && win->is_editor_focused();
                                std::lock_guard<std::mutex> lk(mu_);
                                if (session_id_ && *session_id_ == sid) {
                                    verified_tap_ = accepts;
                                    confirmed_editor_ = is_edit;
                                    editing_ = is_edit;
                                    Command resp;
                                    resp.type = "tap-result";
                                    resp.request = cmd.request;
                                    resp.keyboard = is_edit;
                                    resp.flag = accepts;
                                    send_command_locked(resp);
                                }
                            }
                        } else if (!err.empty() && is_valid()) {
                            std::lock_guard<std::mutex> lk(mu_);
                            send_notice_locked(err);
                        }
                    } else if (Clock::now() - now < std::chrono::milliseconds(155)) {
                        int32_t dy_px = static_cast<int32_t>(std::lround(cmd.dy.value_or(0.0) * b->h));
                        int32_t dx_px = static_cast<int32_t>(std::lround(cmd.dx.value_or(0.0) * b->w));
                        if (dx_px != 0 || dy_px != 0) {
                            DesktopWin::scroll(win, *cmd.x, *cmd.y, dy_px, dx_px, is_valid);
                        }
                    }
                }
            }
        } else if (cmd.type == "tap" && !err.empty() && is_valid()) {
            std::lock_guard<std::mutex> lk(mu_);
            send_notice_locked(err);
        }

        std::lock_guard<std::mutex> lk(mu_);
        pointer_in_flight_ = false;
        if (session_id_ && *session_id_ == sid && pending_scroll_) {
            auto next = std::move(*pending_scroll_);
            pending_scroll_.reset();
            if (Clock::now() - next.second < std::chrono::milliseconds(85)) {
                handle_pointer_locked(next.first, sid);
            }
        }
    });
}

void HostWin::run_shortcut_locked(const Command& cmd) {
    if (shortcut_in_flight_ || cmd.session != session_id_ || !cmd.text || !DesktopWin::unlocked()) return;
    const auto name = *cmd.text;
    if (name != "toggle-tabs" && name != "toggle-sidebar" && name != "hide-picture-in-picture" &&
        name != "close-floating-window") return;
    if (!target_) { send_notice_locked("请先恢复 Codex 画面，再使用窗口控制"); return; }
    shortcut_in_flight_ = true;
    auto selected = target_;
    auto expected = session_id_;
    launch_worker_locked([this, selected, expected, name] {
        const auto valid = [this, selected, expected] {
            std::lock_guard<std::mutex> lock(mu_);
            return !shutting_down_ && online_ && target_ == selected && session_id_ == expected &&
                   authorized_until_ && *authorized_until_ > Clock::now() && DesktopWin::unlocked();
        };
        std::string error;
        bool performed = DesktopActionsWin::shortcut(selected, name, valid, error);
        std::lock_guard<std::mutex> lock(mu_);
        shortcut_in_flight_ = false;
        if (!shutting_down_ && online_ && target_ == selected && session_id_ == expected) {
            if (performed) { activity_ = Clock::now(); if (capture_) capture_->interact(); }
            else if (!error.empty()) send_notice_locked(error);
        }
    });
}

void HostWin::on_picture(PackedPicture pic, uint64_t gen) {
    std::lock_guard<std::mutex> lk(capture_updates_mu_);
    captured_picture_.emplace(gen, std::move(pic));
}

void HostWin::flush_video_locked() {
    if (wire_.busy() || !pending_picture_ || !channel_ || !capture_) return;
    PackedPicture pic = std::move(*pending_picture_);
    pending_picture_.reset();
    if (!DesktopWin::unlocked() || !online_) {
        capture_->ready();
        return;
    }
    if (last_picture_ && pic.region.differs(last_picture_->region)) {
        minimum_index_ = pic.number;
    }
    auto sealed = channel_->seal(pic.bytes);
    if (!sealed) {
        stop_capture_locked(true);
        return;
    }
    last_picture_ = std::move(pic);
    wire_.put_binary(std::move(*sealed));
    capture_->ready();
}

void HostWin::observe_progress_locked(uint64_t shown, uint64_t sent) {
    if (shown == 0 || shown > sent) return;
    if (last_progress_ && sent >= last_progress_->first + 24) {
        uint64_t diff = sent - shown;
        uint64_t lag = last_progress_->second;
        bool worsening = (diff >= 12 && diff >= lag + 6);
        pressure_ = worsening ? pressure_ + 1 : 0;
        healthy_ = (diff <= lag + 3) ? healthy_ + 1 : 0;
        int next = quality_;
        if (pressure_ >= 2) next = std::min(2, quality_ + 1);
        else if (healthy_ >= 4) next = std::max(0, quality_ - 1);
        if (next != quality_) {
            quality_ = next;
            if (capture_) capture_->set_quality(next);
            pressure_ = 0;
            healthy_ = 0;
        }
    }
    last_progress_ = std::make_pair(sent, sent - shown);
}

void HostWin::send_command_locked(const Command& cmd) {
    if (!channel_) return;
    std::string payload = cmd.to_json().dump();
    Bytes plain;
    plain.reserve(1 + payload.size());
    plain.push_back(0x00);
    plain.insert(plain.end(), payload.begin(), payload.end());
    auto enc = channel_->seal(plain);
    if (enc) wire_.put_binary(std::move(*enc));
}

void HostWin::send_notice_locked(const std::string& text) {
    Command c;
    c.type = "notice";
    c.text = text;
    send_command_locked(c);
}

void HostWin::tick() {
    bool ui_dirty = false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!booted_ || shutting_down_) return;
        auto now = Clock::now();
        auto sys_now = std::chrono::system_clock::now();

        if (settings_.prevent_idle_sleep) {
            VaultStore::update_power_keepalive(credentials_.has_value() && !settings_.paused);
        }

        if (invite_deadline_ && *invite_deadline_ < sys_now) {
            clear_invite_locked();
            ui_dirty = true;
        }

        if (!settings_.paused && retry_at_ && *retry_at_ <= now) {
            connect_locked();
            ui_dirty = true;
        }

        ui_dirty = advance_tailnet_locked() || ui_dirty;

        if (online_ && authorized_until_ && *authorized_until_ <= now) {
            reset_peer_locked();
            retry_at_ = now + std::chrono::seconds(1);
            wire_.close_stream();
            ui_dirty = true;
        }

        if (DesktopWin::unlocked()) {
            if (restore_on_unlock_) {
                restore_on_unlock_->restore();
                restore_on_unlock_.reset();
            }
            if (resume_after_unlock_ && online_ && normal_viewport_) {
                resume_after_unlock_ = false;
                open_window_locked(normal_viewport_->first, normal_viewport_->second, false);
            } else if (target_ && !opening_in_flight_ && !resize_in_flight_) {
                if (!target_->process_alive() || !IsWindow(target_->hwnd())) {
                    stop_capture_locked(true);
                    Command c; c.type = "unavailable";
                    send_command_locked(c);
                } else {
                    update_size_locked(target_->bounds());
                }
            }
        } else if (capture_ || opening_in_flight_) {
            resume_after_unlock_ = online_;
            stop_capture_locked(true);
            Command c; c.type = "locked";
            send_command_locked(c);
        }

        if (first_frame_deadline_ && *first_frame_deadline_ <= now) {
            recover_first_frame_or_report_locked("原专用窗的画面未能同步，请重试");
        }

        if (activity_ && (now - *activity_) >= std::chrono::seconds(120)) {
            stop_capture_locked(true);
            Command c; c.type = "idle";
            send_command_locked(c);
        }
    }
    if (ui_dirty) notify_ui();
}

void HostWin::reset_peer_locked() {
    online_ = false;
    pending_phone_.reset();
    pending_approval_.reset();
    authorized_until_.reset();
    channel_.reset();
    ephemeral_.reset();
    host_hello_.reset();
    resume_after_unlock_ = false;
    stop_capture_locked(true);
}

void HostWin::stop_capture_locked(bool restore_window) {
    ++capture_gen_;
    active_open_gen_.store(0, std::memory_order_release);
    opening_in_flight_ = false;
    resize_in_flight_ = false;
    pointer_in_flight_ = false;
    pending_scroll_.reset();
    first_frame_deadline_.reset();
    capture_was_retried_ = false;
    session_id_.reset();
    activity_.reset();
    editing_ = false;
    verified_tap_ = false;
    confirmed_editor_ = false;
    if (restore_window && target_) {
        if (DesktopWin::unlocked()) target_->restore();
        else restore_on_unlock_ = target_;
    }
    target_.reset();
    if (capture_) {
        auto cap = std::move(capture_);
        cap->stop();
    }
    pending_picture_.reset();
    last_picture_.reset();
    last_keyframe_.reset();
    last_progress_.reset();
    live_size_.reset();
    resized_viewport_.reset();
    minimum_index_ = 1;
    quality_ = 0;
    pressure_ = 0;
    healthy_ = 0;
}

} // namespace premote
