// SPDX-License-Identifier: Apache-2.0
/// @file   plugins/links/ws_inject/ws_inject.cpp
/// @brief  WebSocket inject link — device/browser bridge over `gn.link.ws`.
///
/// Composes over `gn.link.ws`. Each accepted WS connection receives a
/// deterministic non-zero pk derived from the peer URI (FNV-1a), so
/// handlers can identify the source. Trust class is `GN_TRUST_LOOPBACK`,
/// admitted by the null security provider without a Noise handshake.
///
/// Inbound WS frames ride `inject(LAYER_MESSAGE, target_ns, msg_id, bytes)`
/// directly to the handler-registry namespace configured in `target_ns`.
/// Outbound handler replies flow back as raw WS binary frames (raw-v1
/// transport adds no GNET header on the reply path).
///
/// NOTE(accept-bus): `carrier_->on_accept` fires for every WS connection
/// accepted by the carrier, not just connections on this plugin's port.
/// Loading two ws_inject instances against the same WS carrier will cause
/// both to claim each other's connections. Single-instance use only until
/// per-listener scoping is added to the carrier extension API.

#include "ws_inject.hpp"

#include <sdk/convenience.h>
#include <sdk/cpp/inject.hpp>
#include <sdk/cpp/uri.hpp>

#include <algorithm>
#include <cstring>
#include <exception>
#include <span>
#include <utility>
#include <vector>

namespace gn::link::ws_inject {
namespace {

struct HostPort {
    std::string   host;
    std::uint16_t port = 0;
    bool          ok   = false;
};

[[nodiscard]] HostPort parse_listen_uri(std::string_view uri) noexcept {
    HostPort r;
    const auto parts = ::gn::parse_uri(uri);
    if (!parts || parts->is_path_style()) return r;
    r.host = parts->host;
    r.port = parts->port;
    r.ok   = true;
    return r;
}

/// Rewrite `ws-inject://host:port` to `ws://host:port` for the WS carrier.
[[nodiscard]] std::string make_ws_uri(const HostPort& hp) {
    std::string out = "ws://";
    out += hp.host;
    out += ':';
    out += std::to_string(hp.port);
    return out;
}

/// Rewrite the carrier's `ws://host:port` peer URI to `ws-inject://host:port`
/// so kernel logs are identifiable.
[[nodiscard]] std::string make_peer_uri(std::string_view ws_peer_uri) {
    std::string out;
    if (ws_peer_uri.starts_with("ws://")) {
        out  = "ws-inject://";
        out += ws_peer_uri.substr(5);
    } else {
        out  = "ws-inject://";
        out += ws_peer_uri;
    }
    return out;
}

/// Derive a deterministic 32-byte pk from a peer URI string.
/// Four rounds of FNV-1a 64-bit with different salts; no external crypto dep.
void derive_source_pk(std::string_view uri,
                      std::uint8_t out[GN_PUBLIC_KEY_BYTES]) noexcept {
    constexpr std::uint64_t kBasis = 14695981039346656037ULL;
    constexpr std::uint64_t kPrime = 1099511628211ULL;
    for (int round = 0; round < 4; ++round) {
        std::uint64_t h = kBasis ^ static_cast<std::uint64_t>(round);
        for (unsigned char c : uri) { h ^= c; h *= kPrime; }
        std::memcpy(out + round * 8, &h, 8);
    }
}

}  // namespace

WsInjectLink::WsInjectLink() = default;

WsInjectLink::~WsInjectLink() {
    try {
        shutdown();
    } catch (const std::exception& e) {
        if (api_) gn_log_warn(api_, "ws_inject: shutdown threw: %s", e.what());
    } catch (...) {
        if (api_) gn_log_warn(api_, "ws_inject: shutdown threw non-std");
    }
}

void WsInjectLink::set_host_api(const host_api_t* api) noexcept {
    api_ = api;
    if (!api_) return;

    Config cfg;
    if (api_->config_get) {
        char* str = nullptr;
        void* ud  = nullptr;
        void (*freefn)(void*, void*) = nullptr;
        if (gn_config_get_string(api_, "ws_inject.listen",
                                  &str, &ud, &freefn) == GN_OK && str) {
            cfg.listen_uri = str;
            if (freefn) freefn(ud, str);
        }
        std::int64_t v = 0;
        if (gn_config_get_int64(api_, "ws_inject.default_msg_id", &v) == GN_OK
            && v > 0 && v <= 0xFFFFFFFFLL) {
            cfg.default_msg_id = static_cast<std::uint32_t>(v);
        }
        if (gn_config_get_int64(api_, "ws_inject.rate_limit_per_sec", &v) == GN_OK
            && v >= 0 && v <= 0xFFFFFFFFLL) {
            cfg.rate_limit_per_sec = static_cast<std::uint32_t>(v);
        }
        if (gn_config_get_int64(api_, "ws_inject.max_payload", &v) == GN_OK
            && v >= 0 && v <= 0xFFFFFFFFLL) {
            cfg.max_payload = static_cast<std::uint32_t>(v);
        }
        if (gn_config_get_string(api_, "ws_inject.encode_msg_id",
                                  &str, &ud, &freefn) == GN_OK && str) {
            cfg.encode_msg_id = str;
            if (freefn) freefn(ud, str);
        }
        if (gn_config_get_string(api_, "ws_inject.target_ns",
                                  &str, &ud, &freefn) == GN_OK && str) {
            cfg.target_ns = str;
            if (freefn) freefn(ud, str);
        }
    }
    set_config(cfg);
}

const char* const* WsInjectLink::plugin_reads_config() noexcept {
    /// Must cover every key read in `set_host_api` above.
    static constexpr const char* kPrefixes[] = {"ws_inject.", nullptr};
    return kPrefixes;
}

void WsInjectLink::set_config(const Config& cfg) noexcept {
    std::lock_guard lk(cfg_mu_);
    cfg_ = cfg;
}

Config WsInjectLink::config() const noexcept {
    std::lock_guard lk(cfg_mu_);
    return cfg_;
}

std::uint16_t WsInjectLink::listen_port() const noexcept {
    return listen_port_.load(std::memory_order_acquire);
}

std::size_t WsInjectLink::session_count() const noexcept {
    std::lock_guard lk(sessions_mu_);
    return by_kernel_.size();
}

WsInjectLink::Stats WsInjectLink::stats() const noexcept {
    Stats s{};
    s.bytes_in           = bytes_in_.load(std::memory_order_relaxed);
    s.bytes_out          = bytes_out_.load(std::memory_order_relaxed);
    s.frames_in          = frames_in_.load(std::memory_order_relaxed);
    s.frames_out         = frames_out_.load(std::memory_order_relaxed);
    s.active_connections = session_count();
    return s;
}

gn_link_caps_t WsInjectLink::capabilities() noexcept {
    gn_link_caps_t c{};
    c.flags       = GN_LINK_CAP_STREAM
                  | GN_LINK_CAP_RELIABLE
                  | GN_LINK_CAP_ORDERED;
    c.max_payload = 0;
    return c;
}

gn_result_t WsInjectLink::ensure_carrier() {
    if (carrier_) return GN_OK;
    if (!api_) return GN_ERR_INVALID_STATE;
    auto opt = gn::sdk::LinkCarrier::query(api_, "ws");
    if (!opt) {
        gn_log_warn(api_,
            "ws_inject: gn.link.ws extension missing — "
            "load link-ws before link-ws-inject");
        return GN_ERR_NOT_FOUND;
    }
    carrier_.emplace(std::move(*opt));
    return GN_OK;
}

gn_result_t WsInjectLink::listen(std::string_view uri_sv) {
    if (shutdown_.load(std::memory_order_acquire)) return GN_ERR_INVALID_STATE;

    const auto hp = parse_listen_uri(uri_sv);
    if (!hp.ok) return GN_ERR_INVALID_ENVELOPE;

    if (const auto rc = ensure_carrier(); rc != GN_OK) return rc;

    auto self_weak = weak_from_this();
    const gn_result_t accept_rc = carrier_->on_accept(
        [self_weak](gn_conn_id_t c, std::string_view peer) {
            if (auto t = self_weak.lock()) t->on_carrier_accept(c, peer);
        });
    if (accept_rc != GN_OK) {
        gn_log_warn(api_, "ws_inject: carrier on_accept rc=%d", accept_rc);
        return accept_rc;
    }

    const std::string ws_uri = make_ws_uri(hp);
    const gn_result_t listen_rc = carrier_->listen(ws_uri);
    if (listen_rc != GN_OK) {
        gn_log_warn(api_, "ws_inject: carrier listen %s rc=%d",
                    ws_uri.c_str(), listen_rc);
        return listen_rc;
    }
    listen_port_.store(carrier_->listen_port(), std::memory_order_release);
    return GN_OK;
}

gn_result_t WsInjectLink::on_registered() {
    const auto cfg = config();
    return listen(cfg.listen_uri);
}

gn_result_t WsInjectLink::connect(std::string_view /*uri_sv*/) {
    return GN_ERR_NOT_IMPLEMENTED;
}

void WsInjectLink::on_carrier_accept(gn_conn_id_t carrier_id,
                                      std::string_view peer_uri) {
    if (shutdown_.load(std::memory_order_acquire)) return;
    if (!api_ || !api_->notify_connect) return;
    if (!carrier_) return;

    auto session = std::make_shared<Session>();
    session->carrier_id       = carrier_id;
    session->peer_uri         = peer_uri.empty()
        ? std::string{"ws-inject://anonymous"}
        : make_peer_uri(peer_uri);

    std::uint8_t derived_pk[GN_PUBLIC_KEY_BYTES] = {};
    derive_source_pk(session->peer_uri, derived_pk);

    gn_conn_id_t kernel_conn = GN_INVALID_ID;
    const gn_result_t rc = api_->notify_connect(
        api_->host_ctx, derived_pk, session->peer_uri.c_str(),
        GN_TRUST_LOOPBACK, GN_ROLE_RESPONDER, &kernel_conn);
    if (rc != GN_OK || kernel_conn == GN_INVALID_ID) {
        (void)carrier_->disconnect(carrier_id, 1);
        return;
    }
    session->kernel_id = kernel_conn;

    {
        std::lock_guard lk(sessions_mu_);
        by_carrier_[carrier_id] = session;
        by_kernel_[kernel_conn] = session;
    }

    auto self_weak = weak_from_this();
    (void)carrier_->on_data(carrier_id,
        [self_weak](gn_conn_id_t c, std::span<const std::uint8_t> bytes) {
            if (auto t = self_weak.lock()) t->on_carrier_data(c, bytes);
        });
}

void WsInjectLink::on_carrier_data(gn_conn_id_t carrier_id,
                                    std::span<const std::uint8_t> bytes) {
    if (shutdown_.load(std::memory_order_acquire)) return;
    auto session = session_by_carrier(carrier_id);
    if (!session) return;
    bytes_in_.fetch_add(bytes.size(), std::memory_order_relaxed);
    frames_in_.fetch_add(1,           std::memory_order_relaxed);
    dispatch_inject(session, bytes);
}

void WsInjectLink::dispatch_inject(const std::shared_ptr<Session>& session,
                                    std::span<const std::uint8_t> bytes) {
    if (!api_ || !api_->inject) return;

    Config cfg = config();

    if (cfg.max_payload != 0 && bytes.size() > cfg.max_payload) {
        if (api_->emit_counter)
            api_->emit_counter(api_->host_ctx, "ws_inject.drop.too_large");
        return;
    }

    const std::uint8_t* payload = bytes.data();
    std::size_t         size    = bytes.size();

    std::uint32_t msg_id = cfg.default_msg_id;
    if (cfg.encode_msg_id == "stream") {
        if (size < 4) {
            if (api_->emit_counter)
                api_->emit_counter(api_->host_ctx, "ws_inject.drop.short_stream");
            return;
        }
        msg_id = (static_cast<std::uint32_t>(payload[0]) << 24) |
                 (static_cast<std::uint32_t>(payload[1]) << 16) |
                 (static_cast<std::uint32_t>(payload[2]) << 8)  |
                  static_cast<std::uint32_t>(payload[3]);
        payload += 4;
        size    -= 4;
    }

    const gn_result_t rc = gn::sdk::inject_message(
        api_,
        session->kernel_id,
        cfg.target_ns,
        msg_id,
        std::span<const std::uint8_t>(payload, size));

    if (rc != GN_OK && api_->emit_counter)
        api_->emit_counter(api_->host_ctx, "ws_inject.inject.error");
}

gn_result_t WsInjectLink::send(gn_conn_id_t conn,
                                 std::span<const std::uint8_t> bytes) {
    auto session = session_by_kernel(conn);
    if (!session) return GN_ERR_NOT_FOUND;
    if (!carrier_) return GN_ERR_INVALID_STATE;

    const gn_result_t rc = carrier_->send(session->carrier_id, bytes);
    if (rc == GN_OK) {
        bytes_out_.fetch_add(bytes.size(), std::memory_order_relaxed);
        frames_out_.fetch_add(1,           std::memory_order_relaxed);
    }
    return rc;
}

gn_result_t WsInjectLink::send_batch(
    gn_conn_id_t conn,
    std::span<const std::span<const std::uint8_t>> frames) {
    if (frames.empty()) return GN_OK;
    if (frames.size() == 1) return send(conn, frames[0]);
    auto session = session_by_kernel(conn);
    if (!session) return GN_ERR_NOT_FOUND;
    std::size_t total = 0;
    for (auto& f : frames) total += f.size();
    std::vector<std::uint8_t> joined;
    joined.reserve(total);
    for (auto& f : frames) joined.insert(joined.end(), f.begin(), f.end());
    return send(conn, joined);
}

gn_result_t WsInjectLink::disconnect(gn_conn_id_t conn) {
    std::shared_ptr<Session> session;
    {
        std::lock_guard lk(sessions_mu_);
        auto it = by_kernel_.find(conn);
        if (it == by_kernel_.end()) return GN_OK;
        session = std::move(it->second);
        by_kernel_.erase(it);
        by_carrier_.erase(session->carrier_id);
    }
    if (carrier_) (void)carrier_->disconnect(session->carrier_id, 0);
    return GN_OK;
}

std::shared_ptr<WsInjectLink::Session>
WsInjectLink::session_by_carrier(gn_conn_id_t carrier_id) const {
    std::lock_guard lk(sessions_mu_);
    auto it = by_carrier_.find(carrier_id);
    return (it == by_carrier_.end()) ? nullptr : it->second;
}

std::shared_ptr<WsInjectLink::Session>
WsInjectLink::session_by_kernel(gn_conn_id_t kernel_id) const {
    std::lock_guard lk(sessions_mu_);
    auto it = by_kernel_.find(kernel_id);
    return (it == by_kernel_.end()) ? nullptr : it->second;
}

void WsInjectLink::shutdown() {
    if (shutdown_.exchange(true, std::memory_order_acq_rel)) return;

    std::vector<std::shared_ptr<Session>> drain;
    {
        std::lock_guard lk(sessions_mu_);
        drain.reserve(by_kernel_.size());
        for (auto& [_, s] : by_kernel_) drain.push_back(s);
        by_kernel_.clear();
        by_carrier_.clear();
    }

    if (carrier_) {
        for (const auto& s : drain)
            (void)carrier_->disconnect(s->carrier_id, 1);
    }
    if (api_ && api_->notify_disconnect) {
        for (const auto& s : drain)
            (void)api_->notify_disconnect(api_->host_ctx, s->kernel_id, GN_OK);
    }
    carrier_.reset();
}

}  // namespace gn::link::ws_inject
