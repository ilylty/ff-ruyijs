# Performance Profiles, Lazy Domains & Site Pruning

`ff-ruyijs` lets you control per-context Web API activation (`full` / `lazy` / `off`) and native C++ resource filtering at runtime using a **single binary**. You can trade off between full anti-bot Firefox parity and Cobalt-style minimal execution per task or per target website without maintaining separate custom builds.

```python
from ruyijs import Context, Engine

# 1. Zero-fingerprint-regression lazy loading (recommended for bot-protected sites)
with Engine(profile="lazy") as engine:
    ctx = engine.context()
    ctx.navigate("https://example.com/")

# 2. General automation (keeps DOM/CSS/Geometry/Canvas2D/Image, disables 18 rare APIs)
with Context(profile="balanced") as ctx:
    ...

# 3. Extreme Cobalt-style pruning (enable only needed domains + native resource blocking)
with Context(
    profile="cobalt",
    capabilities={"styling": True, "geometry": True, "canvas": True, "media": True},
    block_resources=["font", "media"],
    block_urls=["*google-analytics*", "*doubleclick*"],
) as ctx:
    ...
```

---

## Built-in Presets

| Preset | Summary | Optional Domains (28 total) | Default Blocked Resources | WebIDL Parity | Recommended Use |
| --- | --- | --- | --- | --- | --- |
| `"full"` (default) | Eagerly installs everything | All `full` | None | **100% byte-identical** (including `window` key order) | Backwards-compatible default |
| `"lazy"` | Firefox-style on-demand resolution | 18 peripheral domains `lazy`, rest `full` | None | **100% surface / prototype / Navigator / Brand parity** | Anti-bot sites, iframe-heavy pages, general speedup |
| `"balanced"` (alias `"automation"`) | Disables rare hardware/app APIs | 18 peripheral domains `off`; keeps DOM/CSS/Geometry/Canvas2D/Media/Workers/Crypto/Observers | None | Disabled APIs omitted | Standard web automation needing layout/Canvas/images |
| `"cobalt"` (alias `"minimal"`) | Extreme pruning; skips 1,160 `CSSStyleProperties` accessors & prototype reordering | Core kernel + `crypto`, `messaging`, `observers`; 25 domains `off` | `stylesheet`, `image`, `font`, `media` | Core DOM/JS/Fetch only | Pure DOM/JS/API scraping, high-density concurrency, custom site base |

### Measured on Windows x64 (`Engine(prewarm=0)`)

| Metric | Pre-Optimization Baseline | `full` | `lazy` | `balanced` | `cobalt` |
| --- | ---: | ---: | ---: | ---: | ---: |
| Plain `Context()` cold start | 73.26 ms | 48.42 ms | 44.87 ms | 47.60 ms | 39.87 ms |
| `Engine` first session | 47.79 ms | 15.32 ms | 12.25 ms | 13.24 ms | 7.52 ms |
| `Engine` warm session | 21.32 ms | 12.99 ms | 10.22 ms | 10.12 ms | 5.64 ms |
| `Engine` private memory / session | 12.96 MiB | 11.71 MiB | 10.44 MiB | 10.44 MiB | 8.69 MiB |
| Single `<iframe>` create+append | 27.17 ms | 10.17 ms | 7.10 ms | 7.02 ms | 3.71 ms |
| Private memory / `<iframe>` | 4.08 MiB | 3.28 MiB | 2.63 MiB | 2.63 MiB | 1.52 MiB |
| 35 live iframes stress | OOM (4.3 s) | 394.8 ms | 294.1 ms | 282.9 ms | 130.7 ms |
| 50 iframe create/remove churn | OOM (4.4 s) | 546.9 ms | 386.8 ms | 389.8 ms | 199.2 ms |

---

## Python API Options

Available on `Context(...)` and `engine.context(...)`; `Engine(profile=...)` sets the default profile for all sessions of that engine.

| Parameter | Type | Description |
| --- | --- | --- |
| `profile` | `str \| dict \| Path \| None` | Preset name (`"full"`, `"lazy"`, `"balanced"`, `"cobalt"`), JSON string, dict, or path to a `.json` profile file. |
| `capabilities` | `dict[str, bool \| str] \| None` | Per-domain overrides on top of `profile`. Values: `True`/`"full"`, `False`/`"off"`, or `"lazy"`. |
| `block_resources` | `Iterable[str] \| None` | Native C++ short-circuiting for resource categories: `"stylesheet"` (`"css"`), `"image"` (`"img"`), `"font"`, `"media"`, `"iframe"`, `"script"`. |
| `block_urls` | `Iterable[str] \| None` | URL block patterns (substring match, or glob match when `*` is present). |
| `allow_urls` | `Iterable[str] \| None` | URL allow patterns (take precedence over `block_resources` and `block_urls`). |
| `allow_only` | `bool \| None` | When `True`, block every external URL not matched by `allow_urls`. |
| `skip_prototype_ordering` | `bool \| None` | When `True`, skip WebIDL prototype key reordering (default `True` in `"cobalt"`, `False` otherwise). |
| `max_heap_mb` | `int \| None` | Per-session SpiderMonkey GC heap ceiling in MiB (default `256`; committed lazily on demand). |

> Offline mocks registered via `put_resource(...)`, as well as `data:` and `blob:` URLs, are never blocked by `block_resources`.

---

## Configurable Domains (28 Optional Domains)

The core kernel (`runtime`, `interaction`, `browser_environment`, `document_model`, `execution_scheduling`, `resource_network`, `web_platform`, `web_console`) is always active. The 28 optional domains can each be configured independently:

- **Lazy-capable peripheral domains (18 — `lazy` in `"lazy"`, `off` in `"balanced"` and `"cobalt"`)**:
  `gpu` (`webgpu`), `audio` (`web_audio`), `webgl` (`graphics`), `rtc` (`webrtc`), `speech`, `indexeddb` (`idb`), `service_worker` (`sw`), `animation`, `credentials`, `midi`, `trusted_types`, `geolocation`, `gamepad`, `permissions`, `clipboard`, `locks`, `wake_lock`, `broadcast`.
- **Rendering / layout / media / worker domains (7 — `full` in `"lazy"` & `"balanced"`, `off` in `"cobalt"`)**:
  `canvas`, `styling` (`css`), `geometry` (`layout`), `font_loading` (`fonts`), `media`, `workers`, `security` (`csp`).
- **Common web app domains (3 — `full` in all presets, still individually toggleable)**:
  `crypto`, `messaging`, `observers`.

In `"lazy"` mode, accessing any global constructor (`AudioContext`, `RTCPeerConnection`, `GPU`, `indexedDB`, ...), any `navigator.*` / `Element.animate` hook, or `canvas.getContext("webgl")` materializes only that single domain on demand. Enumerating `Object.keys(window)`, `for..in window`, `Object.getOwnPropertyNames(window)`, or `Reflect.ownKeys(window)` directly returns the exact Firefox key set (respecting `enumerableOnly` and `isSecureContext`) with **zero lazy domain materialization**, and probing `[SecureContext]`-only globals on `http://` short-circuits to `undefined` without materializing the domain. Both fingerprinting scripts and `capabilities_report()` / `export_site_profile()` therefore stay fast and accurate.

---

## Automatic Site Profile Recording (Cobalt Workflow)

Run your target workflow once in `"lazy"` mode to automatically record which domains it actually touches and export a minimal JSON profile:

```python
from pathlib import Path
from ruyijs import Context, Engine

# 1. Record actual domain usage
with Context(profile="lazy") as ctx:
    ctx.navigate("https://target.example/")
    ctx.advance(2000)
    print(ctx.capabilities_report())
    ctx.export_site_profile(
        "profiles/target-site.json",
        mode="off",                    # or "lazy" to preserve full enumeration parity
        block_resources=["font", "media"],
    )

# 2. Reuse the recorded profile in production
with Engine(profile=Path("profiles/target-site.json"), prewarm=1) as engine:
    ctx = engine.context()
    ctx.navigate("https://target.example/")
    ctx.advance(2000)
```

> Recording best practices:
> - Only export `mode="off"` after running a **complete end-to-end workflow** (never from a partial/smoke run), or keep `mode="lazy"` for multi-stage / anti-bot targets.
> - Prefer `Engine(profile=...)` over spawning separate `Context()` processes per task to avoid ~35 ms OS process spawn overhead per session.

---

## CLI, Diagnostics & Benchmarks

- **CLI**: `js.exe --ruyijs-runtime --ruyijs-profile lazy -e "typeof AudioContext"` (accepts a preset name or JSON string).
- **Realm Startup Profiler**: Set `RUYIJS_PERF_TRACE=1` to print microsecond per-phase realm initialization timings to `stderr` (zero overhead when unset).
- **Protocol**:
  - Engine control pipe `open` accepts `"profile": "<preset-or-json>"`.
  - Session RPC accepts `{"op": "capabilities"}` returning `profile`, `configured`, `materialized`, `unmaterialized_lazy`, `blocked_resources`, and `skip_prototype_ordering`.
- **Benchmarks & Tests**:
  - `python tools/bench_perf.py --profile lazy --output artifacts/perf-lazy.json`
  - `python tools/bench_perf.py --compare artifacts/perf-baseline.json artifacts/perf-lazy.json`
  - `python tools/test_perf_optimizations.py`
