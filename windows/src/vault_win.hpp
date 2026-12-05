#pragma once

#include "crypto_win.hpp"
#include "wire_format.hpp"

#include <optional>
#include <string>

namespace premote {

struct VaultRecord {
    HostIdentity identity;
    TailnetProfile tailnet;
    Bytes transport_seed;
    std::optional<Bytes> paired_phone; // 65B X9.63 public key
};

struct HostSettings {
    bool paused = false;
    bool prevent_idle_sleep = false;
    bool watchdog = false;
};

class VaultStore {
public:
    static std::wstring data_dir();

    static std::optional<VaultRecord> load();
    static bool save(const VaultRecord& record);

    static HostSettings load_settings();
    static void save_settings(const HostSettings& settings);

    static std::optional<WindowMarker> load_window_marker();
    static void save_window_marker(const WindowMarker& marker);
    static void clear_window_marker();

    static std::optional<Json> load_creation_state();
    static void save_creation_state(const Json& state);
    static void clear_creation_state();

    static bool is_auto_start_enabled();
    static bool set_auto_start(bool enable);

    static void update_power_keepalive(bool active);

    static void start_watchdog_if_needed(bool enable);
    static void signal_clean_exit();
    static int run_watchdog_mode(uint32_t parent_pid);
};

} // namespace premote
