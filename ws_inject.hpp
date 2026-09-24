// SPDX-License-Identifier: Apache-2.0
/// @file   plugins/links/ws_inject/ws_inject.hpp
/// @brief  WebSocket device/browser bridge — composes over `gn.link.ws`.
///
/// Each accepted WS connection receives a deterministic non-zero pk
/// derived from the peer URI (FNV-1a), admitted under `GN_TRUST_LOOPBACK`
/// without a Noise handshake. Inbound frames ride
/// `inject(LAYER_MESSAGE, target_ns, msg_id, bytes)` to the configured
/// handler-registry namespace. Outbound replies flow back as raw WS
/// binary frames (raw-v1 transport: no GNET header on the reply path).

#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <sdk/cpp/link_carrier.hpp>
#include <sdk/extensions/link.h>
#include <sdk/host_api.h>
#include <sdk/trust.h>
#include <sdk/types.h>

namespace gn::link::ws_inject {

inline constexpr const char kProtocolId[] = "raw-v1";

struct Config {
    std::string   listen_uri         = "ws-inject://0.0.0.0:9100";
    std::uint32_t default_msg_id     = 0x0700;
    std::uint32_t rate_limit_per_sec = 1000;
    std::uint32_t max_payload        = 65536;
    /// "config" — every inbound frame injects under `default_msg_id`.
    /// "stream" — first 4 bytes are a big-endian uint32 msg_id.
    std::string   encode_msg_id      = "config";
    /// Handler-registry namespace for dispatch. Must be non-empty.
    std::string   target_ns          = "gnet-v1";
};

class WsInjectLink : public std::enable_shared_from_this<WsInjectLink> {
public:
    WsInjectLink();
    ~WsInjectLink();

    WsInjectLink(const WsInjectLink&)            = delete;
    WsInjectLink& operator=(const WsInjectLink&) = delete;

    [[nodiscard]] gn_result_t listen(std::string_view uri);
    [[nodiscard]] gn_result_t connect(std::string_view uri);
    [[nodiscard]] gn_result_t on_registered();

    [[nodiscard]] gn_result_t send(gn_conn_id_t conn,
                                    std::span<const std::uint8_t> bytes);
    [[nodiscard]] gn_result_t send_batch(
        gn_conn_id_t conn,
        std::span<const std::span<const std::uint8_t>> frames);
    [[nodiscard]] gn_result_t disconnect(gn_conn_id_t conn);

    void set_host_api(const host_api_t* api) noexcept;

    /// Config-key prefixes this plugin is admitted to read. Declaring
    /// nothing is not "no restriction" — `link_reads_config_of` returns
    /// nullptr and the kernel then denies every key, so the six
    /// `ws_inject.*` reads in `set_host_api` all fail silently.
    static const char* const* plugin_reads_config() noexcept;

    void shutdown();

    void set_config(const Config& cfg) noexcept;
    [[nodiscard]] Config config() const noexcept;

    [[nodiscard]] std::uint16_t listen_port() const noexcept;
    [[nodiscard]] std::size_t   session_count() const noexcept;

    struct Stats {
        std::uint64_t bytes_in           = 0;
        std::uint64_t bytes_out          = 0;
        std::uint64_t frames_in          = 0;
        std::uint64_t frames_out         = 0;
        std::uint64_t active_connections = 0;
    };
    [[nodiscard]] Stats stats() const noexcept;

    [[nodiscard]] static gn_link_caps_t capabilities() noexcept;

private:
    struct Session {
        gn_conn_id_t carrier_id       = GN_INVALID_ID;
        gn_conn_id_t kernel_id        = GN_INVALID_ID;
        std::string  peer_uri;
    };

    [[nodiscard]] gn_result_t ensure_carrier();

    void on_carrier_accept(gn_conn_id_t carrier_id, std::string_view peer_uri);
    void on_carrier_data(gn_conn_id_t carrier_id,
                          std::span<const std::uint8_t> bytes);
    void dispatch_inject(const std::shared_ptr<Session>& session,
                          std::span<const std::uint8_t> bytes);

    [[nodiscard]] std::shared_ptr<Session> session_by_carrier(gn_conn_id_t) const;
    [[nodiscard]] std::shared_ptr<Session> session_by_kernel(gn_conn_id_t) const;

    const host_api_t*                    api_ = nullptr;
    std::atomic<bool>                    shutdown_{false};

    std::optional<gn::sdk::LinkCarrier>  carrier_;
    std::atomic<std::uint16_t>           listen_port_{0};

    mutable std::mutex                                          sessions_mu_;
    std::unordered_map<gn_conn_id_t, std::shared_ptr<Session>> by_carrier_;
    std::unordered_map<gn_conn_id_t, std::shared_ptr<Session>> by_kernel_;

    std::atomic<std::uint64_t> bytes_in_{0};
    std::atomic<std::uint64_t> bytes_out_{0};
    std::atomic<std::uint64_t> frames_in_{0};
    std::atomic<std::uint64_t> frames_out_{0};

    mutable std::mutex cfg_mu_;
    Config             cfg_;
};

}  // namespace gn::link::ws_inject
