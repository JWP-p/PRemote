#pragma once

#include "wire_format.hpp"

#include <array>

namespace premote {

struct WsMessage {
    bool is_binary = false;
    std::string text;
    Bytes binary;
};

struct TailnetStatus {
    std::string phase;
    std::string address;
    std::string login_url;
};

class TailnetTransport {
public:
    TailnetTransport() = default;
    ~TailnetTransport();
    TailnetTransport(const TailnetTransport&) = delete;
    TailnetTransport& operator=(const TailnetTransport&) = delete;

    bool start(const std::wstring& directory, const Bytes& seed, const std::string& phone_token);
    void stop();
    bool started() const { return node_ != 0; }
    bool authorize_phone(const std::optional<Bytes>& identity);
    TailnetStatus status() const;
    static std::optional<std::string> endpoint(const Bytes& seed);

    bool open_stream();
    void close_stream();
    bool has_stream() const { return stream_; }
    int next(WsMessage& message);
    void put_text(std::string text);
    void put_binary(Bytes data);
    bool busy() const;

private:
    uint64_t node_ = 0;
    bool stream_ = false;
    std::array<uint8_t, 32768 + 24> packet_{};
};

} // namespace premote
