#include "transport_win.hpp"

#include <windows.h>

#include "libpremote_tailnet.h"

namespace premote {
namespace {

std::string utf8(const std::wstring& input) {
    int count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, input.data(), static_cast<int>(input.size()),
                                    nullptr, 0, nullptr, nullptr);
    if (count <= 0) return {};
    std::string value(static_cast<size_t>(count), '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, input.data(), static_cast<int>(input.size()),
                            value.data(), count, nullptr, nullptr) != count) return {};
    return value;
}

} // namespace

TailnetTransport::~TailnetTransport() { stop(); }

bool TailnetTransport::start(const std::wstring& directory, const Bytes& seed, const std::string& phone_token) {
    if (node_) return true;
    auto path = utf8(directory);
    if (path.empty() || seed.size() != 32 || !b64_decode_strict(phone_token, 32)) return false;
    Json config = Json::object();
    config["directory"] = std::move(path);
    config["seed"] = b64_encode(seed);
    config["phoneToken"] = phone_token;
    config["nativeHost"] = true;
    config["androidADB"] = true;
    std::string encoded = config.dump();
    node_ = premote_tailnet_start(encoded.data());
    SecureZeroMemory(encoded.data(), encoded.size());
    return node_ != 0;
}

bool TailnetTransport::authorize_phone(const std::optional<Bytes>& identity) {
    if (!node_) return false;
    if (!identity) return premote_tailnet_adb_host(node_, nullptr) == 1;
    auto encoded = b64_encode(*identity);
    return premote_tailnet_adb_host(node_, encoded.data()) == 1;
}

void TailnetTransport::stop() {
    close_stream();
    if (node_) premote_tailnet_stop(node_);
    node_ = 0;
}

TailnetStatus TailnetTransport::status() const {
    std::array<char, 4096> content{};
    int size = premote_tailnet_status(node_, content.data(), static_cast<int>(content.size()));
    if (size <= 0) return {"error", {}, {}};
    auto status = Json::parse(std::string_view(content.data(), static_cast<size_t>(size)));
    if (!status) return {"error", {}, {}};
    return {status->get_string("phase").value_or("error"),
            status->get_string("address").value_or(""),
            status->get_string("loginURL").value_or("")};
}

std::optional<std::string> TailnetTransport::endpoint(const Bytes& seed) {
    if (seed.size() != 32) return std::nullopt;
    auto bytes = seed;
    std::array<char, 65> key{};
    auto count = premote_tailnet_public_key(bytes.data(), key.data(), static_cast<int>(key.size()));
    SecureZeroMemory(bytes.data(), bytes.size());
    if (count != 64) return std::nullopt;
    return "premote-tailnet:" + std::string(key.data(), static_cast<size_t>(count));
}

bool TailnetTransport::open_stream() {
    if (stream_) return true;
    stream_ = node_ && premote_tailnet_open_stream(node_) == 1;
    return stream_;
}

void TailnetTransport::close_stream() {
    if (stream_) premote_tailnet_close_stream(node_);
    stream_ = false;
}

int TailnetTransport::next(WsMessage& message) {
    if (!stream_) return 0;
    int binary = 0;
    int count = premote_tailnet_stream_next(node_, packet_.data(), static_cast<int>(packet_.size()), &binary);
    if (count <= 0) return count;
    message.is_binary = binary != 0;
    if (message.is_binary) message.binary.assign(packet_.begin(), packet_.begin() + count);
    else message.text.assign(reinterpret_cast<const char*>(packet_.data()), static_cast<size_t>(count));
    return count;
}

void TailnetTransport::put_text(std::string text) {
    if (stream_) {
        premote_tailnet_stream_send(node_, 0, reinterpret_cast<uint8_t*>(text.data()), static_cast<int>(text.size()));
    }
}

void TailnetTransport::put_binary(Bytes data) {
    if (stream_) premote_tailnet_stream_send(node_, 1, data.data(), static_cast<int>(data.size()));
}

bool TailnetTransport::busy() const {
    int queued = stream_ ? premote_tailnet_stream_queued(node_) : -1;
    return queued < 0 || queued >= 4;
}

} // namespace premote
