// SPDX-License-Identifier: Apache-2.0
#include "ws_inject.hpp"

#include <gtest/gtest.h>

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
