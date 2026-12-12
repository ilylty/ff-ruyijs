# URL-Based Outbound Proxy Routing for HTTPS (`proxy_rules`)

Once an HTTPS connection enters TLS negotiation, an HTTP `CONNECT` or SOCKS proxy only sees `host:port` (and TLS SNI), never the HTTP path or query string. `ff-ruyijs` evaluates `proxy_rules` on the **plaintext URL before tunnel setup and TLS encryption**, allowing different HTTPS URLs—even to the exact same origin—to leave through separate SOCKS or HTTP tunnels (or direct connections) with isolated connection pools and TLS session caches.

```python
from ruyijs import Context

rules = [
    ("*/tunnel-a/*", "socks5://127.0.0.1:1081"),
    ("/tunnel-b/", "http://userB:passB@127.0.0.1:8082"),
    {"regex": r"/tunnel-c/.*channel=vip", "proxy": "socks5h://userC:passC@127.0.0.1:1083"},
    {"match": "*/direct/*", "proxy": "direct"},
]

with Context(
    proxy="http://127.0.0.1:8080",   # default fallback proxy when no rule matches
    proxy_rules=rules,
) as ctx:
    ctx.navigate("http://portal.example/start")
    ...
```

---

## How It Works

1. **Routing before encryption**
   Page `navigate()`, `fetch()`, `XMLHttpRequest`, subresource loads, and Worker HTTP calls deliver the full unencrypted URL to the Necko transport helper ([necko_oneshot.py](file:///J:/workspace/ff-ruyijs-feature/src/resource_network/necko_oneshot.py)).
2. **Ordered rule matching -> tunnel setup -> TLS**
   In `serve()`, before calling `open_response(...)`, `transport_proxies(url)` -> `resolve_proxy_for_url(url)` checks `url` (`scheme://host[:port]/path?query`) against `RUYIJS_PROXY_RULES` in order (first match wins):
   - If a rule resolves to a proxy URL, `ff-ruyijs` opens that SOCKS (`4`/`4a`/`5`/`5h`) or HTTP `CONNECT` tunnel first, then performs NSS TLS 1.3 handshake (`Firefox` ClientHello / ALPN) inside the tunnel.
   - If a rule resolves to `"direct"`, `""`, or `None`, it connects directly and does **not** fall back to `proxy=`.
   - If no rule matches, it falls back to `Context(proxy=...)` (or direct when `proxy` is unset).
3. **Per-hop matching across redirects**
   The Necko helper runs with `redirectionLimit = 0`; 3xx redirects are followed hop by hop on the page side. For example, a cleartext `http://portal.example/redirect-a` response returning `302 Location: https://biz.example/tunnel-a/next` evaluates Hop 1 against the HTTP URL and Hop 2 against `https://biz.example/tunnel-a/next`, switching into Tunnel A for the HTTPS request.
4. **Connection pool & TLS session isolation**
   `necko._transport.HTTPAdapter` keys pools by `(scheme, host, port, proxy, ...)` and partitions TLS session resumption keys by `proxy`. Requests targeting the same `https://host:port` via different matched proxies never share sockets or TLS sessions, while repeated requests matching the same proxy reuse its tunnel connection.

---

## Python API Reference

### `Context(...)` / `Engine.context(...)`

| Parameter | Type | Purpose |
|---|---|---|
| `proxy` | `str \| None` | Default fallback proxy URL (`http://`, `https://`, `socks5://`, `socks5h://`, `socks4://`, `socks4a://`, optional percent-encoded `user:pass@`), or `None`/`""` for direct |
| `proxy_rules` | `list \| tuple \| dict \| None` | Ordered URL-to-proxy rules evaluated on plaintext URLs; **first match wins** |
| `ca_bundle` | `str \| os.PathLike \| None` | Optional custom PEM CA bundle file or directory for TLS verification (defaults to the bundled Firefox root store) |

### Supported Rule Formats

1. **Sequence of pairs**: `[(pattern, proxy_or_direct), ...]`
   - `("*/tunnel-a/*", "socks5://127.0.0.1:1081")`
   - `("*/direct/*", "direct")`
2. **Sequence of dicts**:
   - Pattern keys: `match` / `pattern` / `url`, or `regex` for a regular expression
   - Optional `type`: `"glob"` (default) or `"regex"`
   - Target key: `proxy` (proxy URL string, or `None` / `""` / `"direct"`)
3. **Ordered dict**: `{pattern: proxy_or_direct, ...}` (preserves insertion order)

### Pattern Semantics

| Pattern form | Matching behavior | Example |
|---|---|---|
| Contains `*` or `?` (default `glob`) | Full-URL anchored wildcard match (`*` = `.*`, `?` = `.`) | `"https://*/api/a/*"`, `"*://*.example.com/v?/pay"` |
| No `*` and no `?` (default `glob`) | Substring check (`pattern in url`, matching `block_urls`) | `"/tunnel-b/"`, `"channel=vip"` |
| Prefixed with `re:`, or `{"regex": ...}` / `"type": "regex"` | Python `re.search` against the full plaintext URL | `"re:/tunnel-c/.*channel=vip"` |

> `proxy_rules` patterns and proxy URLs are validated eagerly in `Context.__init__`. Within a shared `Engine`, sessions sharing the same `network=` name must supply identical `proxy`, `proxy_rules`, `ca_bundle`, `tls`, and timeout settings.

---

## Environment Variables

| Variable | Purpose |
|---|---|
| `RUYIJS_PROXY_RULES` | Canonical JSON array of `{"match": "...", "type": "glob" \| "regex", "proxy": "..."}` entries |
| `RUYIJS_HTTP_PROXY` | Fallback proxy URL when no rule matches |
| `RUYIJS_CA_BUNDLE` | Custom PEM CA file or directory for NSS verification |
| `RUYIJS_PROXY_TRACE` | When `1` or `true`, logs `[proxy-route] url=... rule=... -> ...` to helper `stderr` |

---

## End-to-End Live Traffic Verification

Run the offline multi-tunnel test and wire inspector [ci/proxy_url_routing_check.py](file:///J:/workspace/ff-ruyijs-feature/ci/proxy_url_routing_check.py):

```powershell
.\.venv\Scripts\python.exe ci\proxy_url_routing_check.py
```

It spins up a local cleartext HTTP portal (with cross-origin `fetch()` + `302` redirect), an ephemeral CA-backed TLS 1.3 HTTPS server, and four local tunnels (`Tunnel-A` SOCKS5, `Tunnel-B` HTTP CONNECT with Basic auth, `Tunnel-C` SOCKS5h with credentials + domain ATYP, `Tunnel-D-Fallback` HTTP CONNECT/forward) plus a `direct` rule, correlating each tunnel's outbound local TCP port and TLS ClientHello wire preview (`0x16`, SNI, ALPN) 1-to-1 with the decrypted requests observed by the HTTPS server for both `Context` and `Engine`.

---

## Implementation Files

- [python/ruyijs/_context.py](file:///J:/workspace/ff-ruyijs-feature/python/ruyijs/_context.py) — validation and serialization of `proxy_rules` and `ca_bundle`
- [python/ruyijs/_engine.py](file:///J:/workspace/ff-ruyijs-feature/python/ruyijs/_engine.py) — forwarding `proxyRules` and `caBundle` in `Engine._open`
- [src/runtime/engine.cpp](file:///J:/workspace/ff-ruyijs-feature/src/runtime/engine.cpp) — storing `RUYIJS_PROXY_RULES` / `RUYIJS_CA_BUNDLE` in `TransportPartition`
- [src/resource_network/necko_oneshot.py](file:///J:/workspace/ff-ruyijs-feature/src/resource_network/necko_oneshot.py) — pre-TLS `resolve_proxy_for_url`, `transport_proxies`, and `transport_verify`
- [tools/build.py](file:///J:/workspace/ff-ruyijs-feature/tools/build.py) — cleaning stale `oneshot.*.pyc` when deploying `oneshot.py`
- [ci/proxy_url_routing_check.py](file:///J:/workspace/ff-ruyijs-feature/ci/proxy_url_routing_check.py) — multi-tunnel HTTPS routing verification harness
