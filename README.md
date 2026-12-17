<div align="center">

# ff-ruyijs

### Run any site's JavaScript from Python — with the real Firefox engine.

**A headless, automation-first Firefox runtime built on SpiderMonkey and Necko.**<br>
The authentic Firefox 160 JavaScript engine and networking stack, with no browser window and no GPU renderer —<br>
designed for browser-parity research, JS execution, data collection, and passing anti-bot checks.

**English** · [简体中文](README.zh-CN.md)

[Features](#-new-features-in-this-fork) · [Installation](#-installation) · [Quick Start](#-quick-start) · [Examples](#-examples) · [API Surface](#-core-api-surface) · [Documentation](#-documentation) · [License](#-license)

</div>

> **Fork Notice:** This repository ([`ilylty/ff-ruyijs`](https://github.com/ilylty/ff-ruyijs)) is forked from [`cutetailbud/ff-ruyijs`](https://github.com/cutetailbud/ff-ruyijs) (upstream v0.4.3). It stays compatible with the upstream SpiderMonkey (Firefox 160.0) + Necko architecture and Python API while adding capability profiles, pre-TLS URL proxy routing, async parallel I/O scheduling, cross-frame `init_script()` / offset click parity, native streaming WASM, and additional anti-bot examples.

> **Disclaimer:** This project is for researching browser-parity automation and Web runtime behavior. Any form of brute-force reverse engineering is rejected. Use it only in compliance with target site terms of service and applicable law. Source code is dual-licensed under `AGPL-3.0-only` and a commercial license (`COMMERCIAL-LICENSE.md`).

---

## Why ff-ruyijs?

Full headless browsers (Chrome/Playwright/Puppeteer) ship an entire GUI, GPU compositor, and heavy multi-process chrome just to execute site JavaScript and pass network/DOM checks. `ff-ruyijs` takes the opposite approach:

- **Real SpiderMonkey (Firefox 160.0)**: JIT compilation, ES semantics, Shadow DOM, Workers, WebCrypto, WebAssembly, and Firefox error/prototype shapes work natively — without Node.js shims or JS-engine rewrites.
- **Real Necko Networking + TLS Profiles**: NSS TLS 1.3 ClientHello, HTTP/2 frames, HTTP/3 priorities (`tls="100"` to `"160"`), HTTP/HTTPS/SOCKS4/SOCKS5 proxies, and `Referer` / redirect / cookie jar behavior match Firefox directly.
- **Process or Shared-Engine Isolation**: Each `Context` runs in an isolated subprocess, or run many independent `Context` sessions as lightweight threads inside one shared `Engine` process.
- **Deterministic or System Clock**: Advance timers step-by-step on a logical clock with `ctx.advance(ms)`, or bind to wall-clock time via `ctx.configure_clock("system")`.

---

## New Features in This Fork

Beyond upstream [`cutetailbud/ff-ruyijs`](https://github.com/cutetailbud/ff-ruyijs) v0.4.3, `main` adds the following runtime, networking, and Web API enhancements:

### 1. Capability Profiles, Lazy Domains & C++ Resource Blocking (`profile`)
Run strong anti-bot fidelity and ultra-lightweight Cobalt-style execution from the **same binary**, configurable per `Context` or `Engine` ([docs/profiles.md](docs/profiles.md)):
- **Stable presets (`"full"`, `"lazy"`)**:
  - `"full"` *(default)* — eager initialization of all 28 optional WebIDL domains; 100% compatible with upstream scripts.
  - `"lazy"` — defers 18 peripheral WebIDL domains (WebGPU, WebAudio, WebGL, WebRTC, Speech, IndexedDB, ServiceWorker, Animations, WebAuthn/Credentials, MIDI, TrustedTypes, Geolocation, Gamepad, Permissions, Clipboard, Locks, WakeLock, BroadcastChannel) until first access, while keeping `Object.keys(window)` / `for..in window` / `Reflect.ownKeys(window)` enumeration zero-materialization and 100% surface-compatible.
- **`[Experimental]` Capability pruning (`off` / `"balanced"` / `"cobalt"`)**:
  - Disabling domains via `capabilities={"...": "off"}`, `export_site_profile(path, mode="off")`, `"balanced"` *(alias `"automation"`, 18 domains `off`)*, or `"cobalt"` *(alias `"minimal"`, 25 domains `off`, skips `CSSStyleProperties` / prototype key reordering via `skip_prototype_ordering=True`, and blocks `stylesheet`/`image`/`font`/`media` in C++)* is **experimental**: turning domains `"off"` removes those APIs from `window`, reducing browser-surface parity compared to `"full"` / `"lazy"`. Validate on a complete end-to-end flow before deploying to strict anti-bot targets.
- **Granular controls & site profiling**: `block_resources=[...]`, `block_urls=[...]`, `allow_urls=[...]`, `allow_only=True`, `max_heap_mb=256`, plus `ctx.capabilities_report()` and `ctx.export_site_profile("site-profile.json")` to record touched APIs under `"lazy"` and export a reusable site profile.
- **Example**: `python -m ruyijs.examples profiles` ([examples/profiles/profiles.py](examples/profiles/profiles.py)).

### 2. Pre-TLS Per-URL Outbound Proxy Routing & Custom CA Bundle (`proxy_rules`, `ca_bundle`)
Evaluate `proxy_rules` on the **plaintext URL before tunnel setup and TLS encryption** ([docs/proxy-routing.md](docs/proxy-routing.md)):
- Route even different paths on the **same HTTPS origin** through separate `socks5://`, `socks5h://`, `socks4://`, `socks4a://`, `http://`, `https://`, or `"direct"` exits.
- Ordered rule matching (first match wins) supporting glob wildcards (`*`, `?`), substrings, and regexes (`re:...` or `{"regex": ...}`), evaluated hop-by-hop across `3xx` redirects with per-proxy connection pool and TLS session isolation.
- Optional `ca_bundle` parameter for custom PEM CA files/directories.
- **Example**: `python -m ruyijs.examples proxy-routing` ([examples/proxy_routing/proxy_routing.py](examples/proxy_routing/proxy_routing.py)).

### 3. Async Parallel I/O Scheduling
Parallelized dynamic CSP script fetches, dedicated/shared Worker XHR requests, and child `<iframe>` document loads (`src/runtime/page_completion.cpp`, `src/web_workers/poll.cpp`), allowing `ctx.advance(ms)` to pipeline concurrent subresource completions without serial stalls.

### 4. Cross-Frame Hooks, Trusted Input & Web API Parity
- **`ctx.init_script(source)`**: Evaluates a script in every document realm (including cross-origin `<iframe>` documents) after globals exist and before the parser runs the page's first script.
- **Cross-frame trusted offset click**: `ctx.click(target, offset_x=..., offset_y=...)` targets coordinates relative to an element's center (essential for embedded widgets inside iframes/shadow roots), reaches child frames accurately, and aligns pointer/legacy `UIEvent` properties (`pointerId`, `which`, `button`, `buttons`, `composed`, `isPrimary`, press-time movement) with real browsers.
- **Native `WebAssembly.instantiateStreaming(Response)`**: Host `JS::ConsumeStreamCallback` streaming compilation backed by Necko `Response` bytes instead of a JS shim.
- **Additional parity & runtime fixes**:
  - Full `HTMLMediaElement` / `HTMLVideoElement` / `TimeRanges` default surface when no media source is attached.
  - Child-frame uncaught script errors isolated from the host document.
  - `window.length` / indexed frame lookup excludes shadow-root iframes to match browser DOM trees.
  - Automatic Windows dist-only Necko helper resolution (`RUYIJS_NECKO_PYTHON`) without junction workarounds.

> **Looking for JS / Taint Propagation Tracing?** `main` keeps full SpiderMonkey JIT enabled for clean runtime execution. For elastic start/stop, opcode sampling, and Tier-2 taint propagation tracing, see the **`trace`** branch (`git checkout trace`).

---

## Installation

- **Python**: 3.10+ (tested up to 3.14 on 64-bit Windows, macOS arm64, and Linux x86_64)
- **No external browser install required**: The native SpiderMonkey + Necko runtime is built directly from the `firefox/` submodule.

### From This Fork (Source / Editable Install)

```bash
git clone --recurse-submodules https://github.com/ilylty/ff-ruyijs
cd ff-ruyijs
pip install -e . --no-build-isolation
```

If you already have a built `dist/js.exe` (Windows) or `dist/js` (Linux/macOS), `ruyijs` automatically picks it up from the repo root (or override via `Context(shell=...)` / `RUYIJS_SHELL`). See [docs/macos.md](docs/macos.md), [docs/linux.md](docs/linux.md), and [tools/README.md](tools/README.md) for platform runtime and build details.

### Upstream PyPI Release

The upstream base package (`v0.4.3`, without this fork's additions) is available from PyPI:

```bash
pip install ruyijs
```

---

## Quick Start

### Basic Execution & Fingerprint Configuration

```python
from ruyijs import Context

with Context(proxy="http://127.0.0.1:7890", tls=128) as ctx:
    ctx.configure_clock("system")
    ctx.configure_fingerprint({
        "navigator": {"userAgent": "Mozilla/5.0 (Windows NT 10.0; Win64; x64; rv:128.0) Gecko/20100101 Firefox/128.0"},
        "viewport": {"width": 1536, "height": 864, "devicePixelRatio": 1.25},
        "locale": {"timezone": "Asia/Shanghai"},
    })
    ctx.navigate("https://example.com/")
    ctx.advance(3000)
    print(ctx.eval("document.title"))
```

### Shared Engine + Lazy Profile

```python
from ruyijs import Engine

with Engine(profile="lazy") as engine:
    with engine.context(block_resources=["font", "media"]) as ctx:
        ctx.navigate("https://example.com/")
        ctx.advance(2000)
        print(ctx.capabilities_report()["materialized"])
```

### Per-URL Proxy Routing Before TLS

```python
from ruyijs import Context

with Context(
    proxy="http://127.0.0.1:8080",
    proxy_rules=[
        ("*/tunnel-a/*", "socks5://127.0.0.1:1081"),
        {"regex": r"/vip/.*token=", "proxy": "socks5h://user:pass@127.0.0.1:1083"},
        ("*/direct/*", "direct"),
    ],
) as ctx:
    ctx.navigate("https://example.com/")
```

---

## Examples

List and run all bundled end-to-end verification examples via the unified launcher:

```bash
python -m ruyijs.examples list
python -m ruyijs.examples <name> [--proxy URL | --direct] [--output result.json] [--help]
```

| Example | Command | Target / What It Demonstrates | Script |
|---|---|---|---|
| `akamai` | `python -m ruyijs.examples akamai` | Akamai Bot Manager 3.x (`sensor_data` -> `_abck`, `sbsd` -> `bm_sc`) | [examples/akamai/akamai.py](examples/akamai/akamai.py) |
| `datadome` | `python -m ruyijs.examples datadome` | DataDome interstitial device-check (`plv2` + `plv3` -> `datadome` cookie) | [examples/DataDome/datadome.py](examples/DataDome/datadome.py) |
| `creepjs` | `python -m ruyijs.examples creepjs` | CreepJS browser fingerprint consistency verification | [examples/creepjs/creepjs.py](examples/creepjs/creepjs.py) |
| `profiles` | `python -m ruyijs.examples profiles` | Lazy zero-materialization parity, `export_site_profile()`, `[Experimental]` `off`/`cobalt` pruning & C++ resource blocking | [examples/profiles/profiles.py](examples/profiles/profiles.py) |
| `proxy-routing` | `python -m ruyijs.examples proxy-routing` | Pre-TLS `proxy_rules` routing across SOCKS5, HTTP CONNECT, `"direct"`, and custom `ca_bundle` | [examples/proxy_routing/proxy_routing.py](examples/proxy_routing/proxy_routing.py) |
| `truepeople` | `python -m ruyijs.examples truepeople` | TruePeopleSearch Cloudflare managed 5s challenge + Turnstile -> `cf_clearance` | [examples/truepeople/truepeople.py](examples/truepeople/truepeople.py) |
| `turnstile` | `python -m ruyijs.examples turnstile` | Cloudflare Turnstile interactive checkbox (`init_script` + offset `click` + in-page `siteverify`) | [examples/turnstile/turnstile.py](examples/turnstile/turnstile.py) |
| `wildberries` | `python -m ruyijs.examples wildberries` | Wildberries seller `wbaas` challenge & `x_wbaas_token` `risk_score` | [examples/wildberries/wildberries.py](examples/wildberries/wildberries.py) |

Examples can also be run sequentially inside one shared `Engine` process:

```bash
python -m ruyijs.examples --shared akamai creepjs
```

---

## Core API Surface

| API | Purpose |
|---|---|
| `Context(...)` | Isolated browser runtime process (or session inside an `Engine`); accepts `proxy`, `proxy_rules`, `ca_bundle`, `tls`, `profile` (`"full"`/`"lazy"`, plus `[Experimental]` `"balanced"`/`"cobalt"`/`"off"` pruning), `capabilities`, `block_resources`, `block_urls`, `allow_urls`, `allow_only`, `http_timeout`, `http_read_timeout`, `max_heap_mb` |
| `Engine(...)` / `engine.context(...)` / `use_engine(engine)` | Run many independent `Context` sessions as threads of one shared process with optional `max_helpers` and `prewarm` |
| `ctx.eval(code, ...)` | Execute JavaScript in the page realm and return the converted value (or keep live handles with `to_py=False`) |
| `ctx.load_page(url, html)` / `ctx.navigate(url)` | Load HTML offline under a target origin or perform full top-level Necko navigation |
| `ctx.init_script(src)` | Register a setup script that runs in every document (including child frames) before its first script |
| `ctx.click(target, offset_x=0, offset_y=0)` | Dispatch trusted pointer/mouse/click events onto an element or child-frame target at a pixel offset from center |
| `ctx.configure_fingerprint(profile)` | Set Navigator, Screen, viewport, locale/timezone, WebGL, and Speech properties |
| `ctx.configure_clock(mode)` / `ctx.advance(ms)` | Switch between `"logical"` and `"system"` clocks and advance event loop + async I/O completions |
| `ctx.set(name, value)` / `ctx.expose(fn, name)` | Inject Python values or callable host functions into the JS global scope |
| `ctx.put_resource(url, body, ...)` | Serve cached/mocked subresource or document responses offline |
| `ctx.net_log(clear=False)` / `ctx.export_cookies()` | Inspect HTTP request/response records and cookie jar state |
| `ctx.capabilities_report()` / `ctx.export_site_profile(path)` | Inspect touched lazy domains and export site profiles (`mode="off"` is experimental) |
| `JSError` / `JSObject` / `JSFunction` | Structured JS exceptions and live proxy handles |

---

## Documentation

- **Capability Profiles & Site Pruning**: [docs/profiles.md](docs/profiles.md) · [docs/profiles.zh-CN.md](docs/profiles.zh-CN.md)
- **Pre-TLS URL Proxy Routing**: [docs/proxy-routing.md](docs/proxy-routing.md) · [docs/proxy-routing.zh-CN.md](docs/proxy-routing.zh-CN.md)
- **Shared Engine Architecture**: [docs/engine.md](docs/engine.md) · [docs/engine.zh-CN.md](docs/engine.zh-CN.md)
- **TLS & HTTP/2 / HTTP/3 Profiles**: [docs/tls-profile.md](docs/tls-profile.md) · [docs/tls-profile.zh-CN.md](docs/tls-profile.zh-CN.md)
- **Platform Notes**: [docs/macos.md](docs/macos.md) · [docs/linux.md](docs/linux.md) · [docs/linux-baseline.md](docs/linux-baseline.md)
- **Examples Guide**: [examples/README.md](examples/README.md)

---

## License

`ff-ruyijs` is **dual-licensed** (inherited from upstream [`cutetailbud/ff-ruyijs`](https://github.com/cutetailbud/ff-ruyijs)):

- **[`AGPL-3.0-only`](LICENSE)** — free for open-source and compliant use; if you distribute modified versions or offer the software to users over a network, you must publish the complete corresponding source code under AGPL-3.0.
- **[Commercial License](COMMERCIAL-LICENSE.md)** — required for closed-source distribution or proprietary network services without AGPL source disclosure.
- Mozilla-derived source code (SpiderMonkey, Necko) remains under `MPL-2.0`. See [`NOTICE`](NOTICE) for third-party attributions.
