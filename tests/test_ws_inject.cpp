// SPDX-License-Identifier: Apache-2.0
#include "ws_inject.hpp"

#include <sdk/cpp/test/stub_host.hpp>
#include <sdk/extensions/link.h>
#include <sdk/host_api.h>
#include <sdk/types.h>

#include <gtest/gtest.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <span>
#include <string>
#include <vector>

using namespace gn::link::ws_inject;

TEST(WsInjectConfig, Defaults) {
    Config cfg;
    EXPECT_EQ(cfg.listen_uri, "ws-inject://0.0.0.0:9100");
    EXPECT_EQ(cfg.default_msg_id, 0x0700u);
    EXPECT_EQ(cfg.encode_msg_id, "config");
    EXPECT_EQ(cfg.target_ns, "gnet-v1");
    EXPECT_GT(cfg.rate_limit_per_sec, 0u);
    EXPECT_GT(cfg.max_payload, 0u);
}

TEST(WsInjectLink, ConstructDestruct) {
    auto link = std::make_shared<WsInjectLink>();
    EXPECT_EQ(link->session_count(), 0u);
}

TEST(WsInjectLink, ConfigRoundtrip) {
    auto link = std::make_shared<WsInjectLink>();
    Config c;
    c.default_msg_id = 0x1234;
    c.encode_msg_id  = "stream";
    c.target_ns      = "sensor.v1";
    link->set_config(c);
    EXPECT_EQ(link->config().default_msg_id, 0x1234u);
    EXPECT_EQ(link->config().encode_msg_id, "stream");
    EXPECT_EQ(link->config().target_ns, "sensor.v1");
}

TEST(WsInjectLink, SendWithoutCarrier) {
    auto link = std::make_shared<WsInjectLink>();
    const std::uint8_t buf[4] = {1, 2, 3, 4};
    EXPECT_NE(link->send(1, buf), GN_OK);
}

// ─── E2E smoke tests using fake WS carrier ─────────────────────────────────

namespace {

struct FakeWsCarrier {
    std::atomic<int>           listens{0};
    std::atomic<int>           sends{0};
    std::atomic<int>           data_subs{0};
    std::atomic<int>           accept_subs{0};
    std::atomic<std::uint16_t> bound_port{0};

    mutable std::mutex                         mu;
    std::vector<std::vector<std::uint8_t>>     sent_payloads;

    gn_link_accept_cb_t accept_cb   = nullptr;
    void*               accept_user = nullptr;
    gn_link_data_cb_t   data_cb     = nullptr;
    void*               data_user   = nullptr;
    gn_conn_id_t        data_conn   = GN_INVALID_ID;

    void deliver_accept(gn_conn_id_t conn, const char* peer_uri) {
        gn_link_accept_cb_t cb = nullptr; void* user = nullptr;
        { std::lock_guard lk(mu); cb = accept_cb; user = accept_user; }
        if (cb) cb(user, conn, peer_uri);
    }

    void deliver_data(gn_conn_id_t conn, std::span<const std::uint8_t> bytes) {
        gn_link_data_cb_t cb = nullptr; void* user = nullptr; gn_conn_id_t ex{};
        { std::lock_guard lk(mu); cb = data_cb; user = data_user; ex = data_conn; }
        if (cb && ex == conn) cb(user, conn, bytes.data(), bytes.size());
    }

    static gn_result_t s_get_stats(void*, gn_link_stats_t*)  { return GN_OK; }
    static gn_result_t s_get_caps(void*, gn_link_caps_t*)    { return GN_OK; }
    static gn_result_t s_send(void* ctx, gn_conn_id_t,
                               const std::uint8_t* b, std::size_t n) {
        auto* f = static_cast<FakeWsCarrier*>(ctx);
        std::lock_guard lk(f->mu);
        f->sent_payloads.emplace_back(b, b + n);
        f->sends.fetch_add(1);
        return GN_OK;
    }
    static gn_result_t s_send_batch(void*, gn_conn_id_t,
                                     const gn_byte_span_t*, std::size_t) {
        return GN_ERR_NOT_IMPLEMENTED;
    }
    static gn_result_t s_close(void*, gn_conn_id_t, int) { return GN_OK; }
    static gn_result_t s_listen(void* ctx, const char*) {
        auto* f = static_cast<FakeWsCarrier*>(ctx);
        f->listens.fetch_add(1);
        f->bound_port.store(9200);
        return GN_OK;
    }
    static gn_result_t s_connect(void*, const char*, gn_conn_id_t*) {
        return GN_ERR_NOT_IMPLEMENTED;
    }
    static gn_result_t s_subscribe_data(void* ctx, gn_conn_id_t c,
                                         gn_link_data_cb_t cb, void* user) {
        auto* f = static_cast<FakeWsCarrier*>(ctx);
        std::lock_guard lk(f->mu);
        f->data_cb = cb; f->data_user = user; f->data_conn = c;
        f->data_subs.fetch_add(1);
        return GN_OK;
    }
    static gn_result_t s_unsubscribe_data(void* ctx, gn_conn_id_t) {
        auto* f = static_cast<FakeWsCarrier*>(ctx);
        std::lock_guard lk(f->mu);
        f->data_cb = nullptr; f->data_user = nullptr;
        return GN_OK;
    }
    static gn_result_t s_subscribe_accept(void* ctx, gn_link_accept_cb_t cb,
                                            void* user, gn_subscription_id_t* out) {
        auto* f = static_cast<FakeWsCarrier*>(ctx);
        std::lock_guard lk(f->mu);
        f->accept_cb = cb; f->accept_user = user;
        f->accept_subs.fetch_add(1);
        if (out) *out = 1;
        return GN_OK;
    }
    static gn_result_t s_unsubscribe_accept(void* ctx, gn_subscription_id_t) {
        auto* f = static_cast<FakeWsCarrier*>(ctx);
        std::lock_guard lk(f->mu);
        f->accept_cb = nullptr; f->accept_user = nullptr;
        return GN_OK;
    }
    static gn_result_t s_listen_port(void* ctx, std::uint16_t* out) {
        if (out) *out = static_cast<FakeWsCarrier*>(ctx)->bound_port.load();
        return GN_OK;
    }
};

[[nodiscard]] gn_link_api_t make_ws_carrier_vtable(FakeWsCarrier& f) noexcept {
    gn_link_api_t v{};
    v.api_size             = sizeof(v);
    v.get_stats            = &FakeWsCarrier::s_get_stats;
    v.get_capabilities     = &FakeWsCarrier::s_get_caps;
    v.send                 = &FakeWsCarrier::s_send;
    v.send_batch           = &FakeWsCarrier::s_send_batch;
    v.close                = &FakeWsCarrier::s_close;
    v.listen               = &FakeWsCarrier::s_listen;
    v.connect              = &FakeWsCarrier::s_connect;
    v.subscribe_data       = &FakeWsCarrier::s_subscribe_data;
    v.unsubscribe_data     = &FakeWsCarrier::s_unsubscribe_data;
    v.subscribe_accept     = &FakeWsCarrier::s_subscribe_accept;
    v.unsubscribe_accept   = &FakeWsCarrier::s_unsubscribe_accept;
    v.composer_listen_port = &FakeWsCarrier::s_listen_port;
    v.ctx                  = &f;
    return v;
}

struct WsInjectStub : ::gn::sdk::test::LinkStub {
    struct InjectRecord {
        gn_inject_layer_t        layer;
        gn_conn_id_t             source;
        std::string              target_ns;
        std::uint32_t            msg_id;
        std::vector<std::uint8_t> payload;
    };

    mutable std::mutex        inject_mu;
    std::vector<InjectRecord> injected;
    std::atomic<int>          inject_calls{0};

    gn_link_api_t carrier_vt{};

    static gn_result_t on_inject(void* host_ctx,
                                  gn_inject_layer_t layer,
                                  gn_conn_id_t source,
                                  const char* target_ns,
                                  std::uint32_t msg_id,
                                  const std::uint8_t* bytes,
                                  std::size_t size) {
        auto* h = static_cast<WsInjectStub*>(host_ctx);
        InjectRecord r;
        r.layer     = layer;
        r.source    = source;
        r.target_ns = target_ns ? target_ns : "";
        r.msg_id    = msg_id;
        r.payload.assign(bytes, bytes + size);
        { std::lock_guard lk(h->inject_mu); h->injected.push_back(std::move(r)); }
        h->inject_calls.fetch_add(1);
        return GN_OK;
    }

    static gn_result_t on_query_extension(void* host_ctx, const char* name,
                                            std::uint32_t, const void** out) {
        auto* h = static_cast<WsInjectStub*>(host_ctx);
        if (!out || !name) return GN_ERR_NULL_ARG;
        if (std::string_view(name) != "gn.link.ws") return GN_ERR_NOT_FOUND;
        *out = &h->carrier_vt;
        return GN_OK;
    }
};

[[nodiscard]] host_api_t make_ws_api(WsInjectStub& h,
                                      FakeWsCarrier& carrier) noexcept {
    h.carrier_vt = make_ws_carrier_vtable(carrier);
    host_api_t api = ::gn::sdk::test::make_link_host_api(h);
    api.inject                  = &WsInjectStub::on_inject;
    api.query_extension_checked = &WsInjectStub::on_query_extension;
    return api;
}

} // namespace

TEST(WsInjectLinkE2E, ListenSubscribesCarrierAcceptAndListen) {
    WsInjectStub h; FakeWsCarrier carrier;
    auto api = make_ws_api(h, carrier);
    auto link = std::make_shared<WsInjectLink>();
    link->set_host_api(&api);

    ASSERT_EQ(link->listen("ws-inject://127.0.0.1:0"), GN_OK);
    EXPECT_EQ(carrier.accept_subs.load(), 1);
    EXPECT_EQ(carrier.listens.load(),     1);
    EXPECT_EQ(link->listen_port(),        9200);
}

TEST(WsInjectLinkE2E, AcceptDispatchesNotifyConnect) {
    WsInjectStub h; FakeWsCarrier carrier;
    auto api = make_ws_api(h, carrier);
    auto link = std::make_shared<WsInjectLink>();
    link->set_host_api(&api);

    ASSERT_EQ(link->listen("ws-inject://127.0.0.1:0"), GN_OK);
    carrier.deliver_accept(0x1001, "ws://127.0.0.1:55555");

    EXPECT_EQ(h.connects.load(), 1);
    EXPECT_EQ(carrier.data_subs.load(), 1);
    {
        std::lock_guard lk(h.mu);
        ASSERT_FALSE(h.trusts.empty());
        EXPECT_EQ(h.trusts.front(), GN_TRUST_LOOPBACK);
    }
}

TEST(WsInjectLinkE2E, InboundDataDispatchesInjectWithDefaultMsgId) {
    WsInjectStub h; FakeWsCarrier carrier;
    auto api = make_ws_api(h, carrier);
    auto link = std::make_shared<WsInjectLink>();
    link->set_host_api(&api);

    Config cfg;
    cfg.default_msg_id = 0xABCD;
    cfg.encode_msg_id  = "config";
    cfg.target_ns      = "sensor.v1";
    link->set_config(cfg);

    ASSERT_EQ(link->listen("ws-inject://127.0.0.1:0"), GN_OK);
    carrier.deliver_accept(0x2001, "ws://127.0.0.1:55556");

    const std::uint8_t payload[] = {'h', 'e', 'l', 'l', 'o'};
    carrier.deliver_data(0x2001,
        std::span<const std::uint8_t>(payload, sizeof(payload)));

    EXPECT_EQ(h.inject_calls.load(), 1);
    {
        std::lock_guard lk(h.inject_mu);
        ASSERT_EQ(h.injected.size(), 1u);
        const auto& r = h.injected.front();
        EXPECT_EQ(r.layer,     GN_INJECT_LAYER_MESSAGE);
        EXPECT_EQ(r.msg_id,    0xABCDu);
        EXPECT_EQ(r.target_ns, "sensor.v1");
        EXPECT_EQ(std::string(r.payload.begin(), r.payload.end()), "hello");
    }
}

TEST(WsInjectLinkE2E, StreamMsgIdEncodingPeelsBigEndianPrefix) {
    WsInjectStub h; FakeWsCarrier carrier;
    auto api = make_ws_api(h, carrier);
    auto link = std::make_shared<WsInjectLink>();
    link->set_host_api(&api);

    Config cfg;
    cfg.encode_msg_id = "stream";
    link->set_config(cfg);

    ASSERT_EQ(link->listen("ws-inject://127.0.0.1:0"), GN_OK);
    carrier.deliver_accept(0x3001, "ws://127.0.0.1:55557");

    const std::uint8_t buf[] = {0x00, 0x11, 0x22, 0x33, 'a', 'b', 'c', 'd'};
    carrier.deliver_data(0x3001, std::span<const std::uint8_t>(buf, sizeof(buf)));

    EXPECT_EQ(h.inject_calls.load(), 1);
    {
        std::lock_guard lk(h.inject_mu);
        ASSERT_EQ(h.injected.size(), 1u);
        const auto& r = h.injected.front();
        EXPECT_EQ(r.msg_id, 0x00112233u);
        EXPECT_EQ(std::string(r.payload.begin(), r.payload.end()), "abcd");
    }
}

TEST(WsInjectLinkE2E, MaxPayloadOverflowDrops) {
    WsInjectStub h; FakeWsCarrier carrier;
    auto api = make_ws_api(h, carrier);
    auto link = std::make_shared<WsInjectLink>();
    link->set_host_api(&api);

    Config cfg;
    cfg.max_payload = 4;
    link->set_config(cfg);

    ASSERT_EQ(link->listen("ws-inject://127.0.0.1:0"), GN_OK);
    carrier.deliver_accept(0x4001, "ws://127.0.0.1:55558");

    const std::uint8_t big[] = {1, 2, 3, 4, 5, 6, 7, 8};
    carrier.deliver_data(0x4001, std::span<const std::uint8_t>(big, sizeof(big)));

    EXPECT_EQ(h.inject_calls.load(), 0);
}
