# Changelog — goodnet-link-ws-inject

WebSocket device bridge plugin. Accepts raw WebSocket connections and injects
each inbound frame as a GoodNet message via the kernel inject API, routing to a
configured handler-registry namespace. Composes over the `gn.link.ws` carrier;
requires that plugin to be loaded first. Reply path sends raw WS binary frames
with no GNET header (transport id `raw-v1`).

All notable changes to this plugin are documented in this file.
Format: [Keep a Changelog](https://keepachangelog.com/en/1.1.0/).

## [Unreleased]

### Added

- `WsInjectLink` class implementing the GoodNet link plugin interface over
  `gn.link.ws` as underlying carrier.
- FNV-1a derived 32-byte public key per peer URI (four rounds, different
  salts per round) so handlers can identify the source connection.
- `GN_TRUST_LOOPBACK` trust class for accepted connections; admitted by the
  null security provider without a Noise handshake.
- `GN_INJECT_LAYER_MESSAGE` dispatch via `host_api_t::inject` to the
  namespace configured in `target_ns` (default `gnet-v1`).
- Two `encode_msg_id` modes: `config` (all frames use `default_msg_id`,
  default `0x0700`) and `stream` (first 4 bytes of each frame are a
  big-endian `uint32_t` message id, consumed before inject).
- Per-session byte and frame counters exposed through `WsInjectLink::Stats`.
- Configurable `max_payload` (default 65536 bytes); frames exceeding the
  limit are dropped and counted on `ws_inject.drop.too_large`.
- Configurable `rate_limit_per_sec` field in `Config` (default 1000;
  enforcement is a stub — field reserved for future use).
- All config keys readable from the host config store at startup:
  `ws_inject.listen`, `ws_inject.default_msg_id`, `ws_inject.rate_limit_per_sec`,
  `ws_inject.max_payload`, `ws_inject.encode_msg_id`, `ws_inject.target_ns`.
- Default listen address `ws-inject://0.0.0.0:9100`; rewritten to
  `ws://host:port` for the carrier and back to `ws-inject://` in kernel logs.
- `GN_LINK_PLUGIN_EX` C ABI entry point registered as link type `ws-inject`.
- `connect()` returns `GN_ERR_NOT_IMPLEMENTED` (listen-only plugin).
- Graceful shutdown: all active sessions disconnected at the carrier level
  and `notify_disconnect` called for each kernel connection.
- `send_batch()` coalesces multiple frames into a single contiguous buffer
  before forwarding to the carrier.
- CMake build target `goodnet_link_ws_inject` with C++23, position-independent
  code, and an intermediate OBJECT library for test linkage.
- Nix `flake.nix` and `default.nix` for standalone out-of-tree builds.
- GTest unit tests: default config values, construct/destruct lifecycle,
  config round-trip, and send-without-carrier error path.

### Known Issues

- `carrier_->on_accept` fires for all WS connections on the carrier, not
  scoped to this plugin's listen port. Loading two `ws_inject` instances
  against the same WS carrier causes both to claim each other's connections.
  Single-instance use only; per-listener scoping is tracked as TODO
  `accept-bus` in the source.
