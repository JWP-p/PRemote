#include "vault_win.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dpapi.h>
#include <shlobj.h>
#include <shlwapi.h>

#include <fstream>
#include <vector>

namespace premote {

namespace {

constexpr wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kRunValue[] = L"PRemote";
constexpr wchar_t kCleanExitEvent[] = L"Local\\PRemoteCleanExitEvent_v1";

bool write_file_atomic(const std::wstring& path, const Bytes& bytes) {
    std::wstring tmp = path + L".tmp";
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    bool ok = bytes.empty() || (WriteFile(h, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) &&
                                written == bytes.size());
    FlushFileBuffers(h);
    CloseHandle(h);
    if (!ok) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}

std::optional<Bytes> read_file_bytes(const std::wstring& path, size_t max_bytes = 262144) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return std::nullopt;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart < 0 || static_cast<uint64_t>(sz.QuadPart) > max_bytes) {
        CloseHandle(h);
        return std::nullopt;
    }
    Bytes buf(static_cast<size_t>(sz.QuadPart));
    DWORD read = 0;
    bool ok = buf.empty() || (ReadFile(h, buf.data(), static_cast<DWORD>(buf.size()), &read, nullptr) &&
                              read == buf.size());
    CloseHandle(h);
    if (!ok) return std::nullopt;
    return buf;
}

std::wstring self_exe_path() {
    wchar_t buf[MAX_PATH * 4] = {};
    DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    return std::wstring(buf, n);
}

} // namespace

std::wstring VaultStore::data_dir() {
    PWSTR appdata = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &appdata)) && appdata) {
        dir = appdata;
        CoTaskMemFree(appdata);
    } else {
        wchar_t env[MAX_PATH] = {};
        GetEnvironmentVariableW(L"LOCALAPPDATA", env, MAX_PATH);
        dir = env;
    }
    if (!dir.empty() && dir.back() != L'\\') dir += L'\\';
    dir += L"PRemote";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

std::optional<VaultRecord> VaultStore::load() {
    std::wstring path = data_dir() + L"\\vault-v2.bin";
    auto enc = read_file_bytes(path);
    if (!enc) {
        const DWORD missing = GetFileAttributesW(path.c_str());
        if (missing != INVALID_FILE_ATTRIBUTES || GetLastError() != ERROR_FILE_NOT_FOUND) return std::nullopt;
        auto id = crypto::generate_identity();
        auto seed = crypto::random_bytes(32);
        auto token = crypto::random_bytes(32);
        if (!id || !seed || !token) return std::nullopt;
        auto group = crypto::random_uuid_upper();
        if (group == "00000000-0000-4000-8000-000000000000") return std::nullopt;
        for (char& c : group) if (c >= 'A' && c <= 'F') c += 'a' - 'A';
        VaultRecord fresh{std::move(*id), {std::move(group), b64_encode(*token)}, std::move(*seed), std::nullopt};
        if (!save(fresh)) return std::nullopt;
        return fresh;
    }

    DATA_BLOB in_blob{};
    in_blob.pbData = enc->data();
    in_blob.cbData = static_cast<DWORD>(enc->size());
    DATA_BLOB out_blob{};
    if (!CryptUnprotectData(&in_blob, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out_blob)) {
        return std::nullopt;
    }
    std::string plain(reinterpret_cast<const char*>(out_blob.pbData), out_blob.cbData);
    SecureZeroMemory(out_blob.pbData, out_blob.cbData);
    LocalFree(out_blob.pbData);

    auto j = Json::parse(plain);
    SecureZeroMemory(plain.data(), plain.size());
    if (!j || !j->is_object()) return std::nullopt;
    auto blob_b64 = j->get_string("identityBlob");
    if (!blob_b64) return std::nullopt;
    auto raw_blob = b64_decode_strict(*blob_b64);
    if (!raw_blob) return std::nullopt;
    auto id = crypto::identity_from_private_blob(*raw_blob);
    if (!id) return std::nullopt;

    auto group = j->get_string("group");
    auto token = j->get_string("phoneToken");
    auto seed = b64_decode_strict(j->get_string("transportSeed").value_or(""), 32);
    if (!group || !token || !seed) return std::nullopt;
    VaultRecord rec{std::move(*id), {std::move(*group), std::move(*token)}, std::move(*seed), std::nullopt};
    if (!rec.tailnet.valid()) return std::nullopt;
    if (auto p_b64 = j->get_string("pairedPhone"); p_b64 && !p_b64->empty()) {
        auto p = b64_decode_strict(*p_b64, 65);
        if (!p || (*p)[0] != 0x04) return std::nullopt;
        rec.paired_phone = std::move(*p);
    }
    return rec;
}

bool VaultStore::save(const VaultRecord& record) {
    if (!record.identity.valid() || !record.tailnet.valid() || record.transport_seed.size() != 32) return false;
    Json j = Json::object();
    j["identityBlob"] = b64_encode(record.identity.private_blob);
    if (record.paired_phone) j["pairedPhone"] = b64_encode(*record.paired_phone);
    j["group"] = record.tailnet.group;
    j["phoneToken"] = record.tailnet.phone_token;
    j["transportSeed"] = b64_encode(record.transport_seed);
    std::string plain = j.dump();

    DATA_BLOB in_blob{};
    in_blob.pbData = reinterpret_cast<BYTE*>(plain.data());
    in_blob.cbData = static_cast<DWORD>(plain.size());
    DATA_BLOB out_blob{};
    if (!CryptProtectData(&in_blob, L"PRemote Vault v2", nullptr, nullptr, nullptr,
                          CRYPTPROTECT_UI_FORBIDDEN, &out_blob)) {
        SecureZeroMemory(plain.data(), plain.size());
        return false;
    }
    SecureZeroMemory(plain.data(), plain.size());
    Bytes enc(out_blob.pbData, out_blob.pbData + out_blob.cbData);
    LocalFree(out_blob.pbData);
    return write_file_atomic(data_dir() + L"\\vault-v2.bin", enc);
}

HostSettings VaultStore::load_settings() {
    HostSettings s;
    auto raw = read_file_bytes(data_dir() + L"\\settings.json", 16384);
    if (!raw) return s;
    auto j = Json::parse(std::string_view(reinterpret_cast<const char*>(raw->data()), raw->size()));
    if (!j || !j->is_object()) return s;
    s.paused = j->get_bool("paused").value_or(false);
    s.prevent_idle_sleep = j->get_bool("preventIdleSleep").value_or(false);
    s.watchdog = j->get_bool("watchdog").value_or(false);
    return s;
}

void VaultStore::save_settings(const HostSettings& s) {
    Json j = Json::object();
    j["paused"] = s.paused;
    j["preventIdleSleep"] = s.prevent_idle_sleep;
    j["watchdog"] = s.watchdog;
    std::string out = j.dump();
    write_file_atomic(data_dir() + L"\\settings.json", str_bytes(out));
}

std::optional<WindowMarker> VaultStore::load_window_marker() {
    auto raw = read_file_bytes(data_dir() + L"\\window_marker.json", 16384);
    if (!raw) return std::nullopt;
    auto j = Json::parse(std::string_view(reinterpret_cast<const char*>(raw->data()), raw->size()));
    if (!j) return std::nullopt;
    return WindowMarker::from_json(*j);
}

void VaultStore::save_window_marker(const WindowMarker& marker) {
    std::string out = marker.to_json().dump();
    write_file_atomic(data_dir() + L"\\window_marker.json", str_bytes(out));
}

void VaultStore::clear_window_marker() {
    DeleteFileW((data_dir() + L"\\window_marker.json").c_str());
}

std::optional<Json> VaultStore::load_creation_state() {
    auto raw = read_file_bytes(data_dir() + L"\\window_creation.json", 32768);
    if (!raw) return std::nullopt;
    return Json::parse(std::string_view(reinterpret_cast<const char*>(raw->data()), raw->size()));
}

void VaultStore::save_creation_state(const Json& state) {
    std::string out = state.dump();
    write_file_atomic(data_dir() + L"\\window_creation.json", str_bytes(out));
}

void VaultStore::clear_creation_state() {
    DeleteFileW((data_dir() + L"\\window_creation.json").c_str());
}

bool VaultStore::is_auto_start_enabled() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_READ, &key) != ERROR_SUCCESS) return false;
    DWORD type = 0;
    DWORD sz = 0;
    bool exists = (RegQueryValueExW(key, kRunValue, nullptr, &type, nullptr, &sz) == ERROR_SUCCESS &&
                   (type == REG_SZ || type == REG_EXPAND_SZ) && sz > 0);
    RegCloseKey(key);
    return exists;
}

bool VaultStore::set_auto_start(bool enable) {
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_WRITE, nullptr, &key, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    bool ok = false;
    if (enable) {
        std::wstring cmd = L"\"" + self_exe_path() + L"\" --minimized";
        ok = (RegSetValueExW(key, kRunValue, 0, REG_SZ,
                             reinterpret_cast<const BYTE*>(cmd.c_str()),
                             static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS);
    } else {
        LSTATUS st = RegDeleteValueW(key, kRunValue);
        ok = (st == ERROR_SUCCESS || st == ERROR_FILE_NOT_FOUND);
    }
    RegCloseKey(key);
    return ok;
}

void VaultStore::update_power_keepalive(bool active) {
    if (!active) {
        SetThreadExecutionState(ES_CONTINUOUS);
        return;
    }
    SYSTEM_POWER_STATUS pwr{};
    bool on_ac = GetSystemPowerStatus(&pwr) && (pwr.ACLineStatus == 1 || pwr.ACLineStatus == 255);
    if (on_ac) {
        // Keep system awake for relay availability while still allowing display sleep & lock screen
        SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED);
    } else {
        SetThreadExecutionState(ES_CONTINUOUS);
    }
}

void VaultStore::start_watchdog_if_needed(bool enable) {
    static HANDLE s_watchdog_proc = nullptr;
    if (!enable) {
        if (s_watchdog_proc) {
            TerminateProcess(s_watchdog_proc, 0);
            CloseHandle(s_watchdog_proc);
            s_watchdog_proc = nullptr;
        }
        return;
    }
    if (s_watchdog_proc) {
        DWORD code = 0;
        if (GetExitCodeProcess(s_watchdog_proc, &code) && code == STILL_ACTIVE) return;
        CloseHandle(s_watchdog_proc);
        s_watchdog_proc = nullptr;
    }
    HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, kCleanExitEvent);
    if (ev) ResetEvent(ev);
    // Keep event open until exit
    static HANDLE s_event_holder = nullptr;
    if (s_event_holder) CloseHandle(s_event_holder);
    s_event_holder = ev;

    std::wstring cmd = L"\"" + self_exe_path() + L"\" --watchdog " + std::to_wstring(GetCurrentProcessId());
    std::vector<wchar_t> cmd_mut(cmd.begin(), cmd.end());
    cmd_mut.push_back(L'\0');
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, cmd_mut.data(), nullptr, nullptr, FALSE,
                       CREATE_NO_WINDOW | DETACHED_PROCESS, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        s_watchdog_proc = pi.hProcess;
    }
}

void VaultStore::signal_clean_exit() {
    HANDLE ev = OpenEventW(EVENT_MODIFY_STATE, FALSE, kCleanExitEvent);
    if (ev) {
        SetEvent(ev);
        CloseHandle(ev);
    }
}

int VaultStore::run_watchdog_mode(uint32_t parent_pid) {
    HANDLE proc = OpenProcess(SYNCHRONIZE, FALSE, parent_pid);
    if (!proc) return 0;
    WaitForSingleObject(proc, INFINITE);
    CloseHandle(proc);

    HANDLE ev = OpenEventW(SYNCHRONIZE, FALSE, kCleanExitEvent);
    bool clean = false;
    if (ev) {
        clean = (WaitForSingleObject(ev, 0) == WAIT_OBJECT_0);
        CloseHandle(ev);
    }
    if (clean) return 0;

    // Respect user setting if watchdog was disabled right before exit
    auto settings = load_settings();
    if (!settings.watchdog) return 0;

    Sleep(1500);
    std::wstring cmd = L"\"" + self_exe_path() + L"\" --minimized";
    std::vector<wchar_t> cmd_mut(cmd.begin(), cmd.end());
    cmd_mut.push_back(L'\0');
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, cmd_mut.data(), nullptr, nullptr, FALSE,
                       0, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    return 0;
}

} // namespace premote
