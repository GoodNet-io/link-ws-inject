# goodnet-link-ws-inject

WebSocket device/browser bridge for goodnetd. Composes over the
`gn.link.ws` carrier: accepts inbound WS connections and pipes each
frame into `host_api->inject(GN_INJECT_LAYER_MESSAGE)` so any handler
registered on the configured `target_ns` + `msg_id` can process it.
Handler replies flow back out the same WS socket as raw binary frames
(`raw-v1` protocol: no GNET header on the reply path). Each peer
receives a deterministic non-zero public key derived from its URI
(FNV-1a, four 64-bit rounds) and is admitted under
`GN_TRUST_LOOPBACK` without a Noise handshake.

**Kind**: link · **Scheme**: `ws-inject` · **Protocol**: `raw-v1`
· **License**: Apache-2.0 (see `LICENSE`)

## Shape

```
browser / device (WebSocket)
  ──▶  ws_inject link  ──▶  inject(MESSAGE, ns=target_ns, msg_id)
         │
         ◀──  handler reply via host_api->send  (raw binary frame)
```

The WS client is not a GoodNet peer. Capability-blob exchange
(`msg_id 0x13`) is not performed; the trust level is set to
`GN_TRUST_LOOPBACK` so the null security provider admits the
connection without a Noise handshake.

## Config keys

| Key                              | Type   | Default                      |
| -------------------------------- | ------ | ---------------------------- |
| `ws_inject.listen`               | string | `ws-inject://0.0.0.0:9100`   |
| `ws_inject.default_msg_id`       | int64  | `1792` (`0x0700`)            |
| `ws_inject.rate_limit_per_sec`   | int64  | `1000`                       |
| `ws_inject.max_payload`          | int64  | `65536`                      |
| `ws_inject.encode_msg_id`        | string | `config`                     |
| `ws_inject.target_ns`            | string | `gnet-v1`                    |

### `encode_msg_id` modes

- `config` — every inbound frame injects under `default_msg_id`.
- `stream` — first four bytes of every inbound frame are a big-endian
  `uint32` msg_id; the remaining bytes become the injected payload.

## Dependencies

- `gn.link.ws` carrier must be loaded before `gn.link.ws-inject`.
  The plugin queries the carrier extension at registration time; if
  the carrier is absent the plugin logs a warning and returns
  `GN_ERR_NOT_FOUND`.

## When to use

- Bridge a browser or IoT device into the GoodNet mesh without
  requiring the device to link the SDK or speak GNET framing.
- Inject WebSocket-framed telemetry or command streams directly into
  a handler chain.
- Smoke-test handlers that receive `inject(MESSAGE)` calls without
  writing a full link plugin.

## NOTE: single-instance constraint

The plugin uses the `on_accept` extension point of the WS carrier.
Loading two `ws_inject` instances against the same carrier will cause
both to claim each other's connections. Single-instance use only
until per-listener scoping is added to the carrier extension API.
