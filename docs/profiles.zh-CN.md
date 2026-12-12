# 性能档位、懒加载与站点裁剪（Capability Profiles）

`ff-ruyijs` 允许在**同一个二进制文件**内，按任务、按会话或按目标站点动态控制浏览器能力域的激活方式（全量 / 懒加载 / 关闭）以及 C++ 原生资源拦截规则。无需为每个站点维护定制编译产物，就能在**强反爬高保真**与**类 Cobalt 极致性能**之间自由切换。

```python
from ruyijs import Context, Engine

# 1. 零指纹退化的懒加载（推荐用于反爬/风控站点）
with Engine(profile="lazy") as engine:
    ctx = engine.context()
    ctx.navigate("https://example.com/")

# 2. 常规自动化（保留 DOM/CSS/几何/Canvas2D/Image，关闭 18 个冷门外围硬件域）
with Context(profile="balanced") as ctx:
    ...

# 3. 极致 Cobalt 裁剪（按目标站点只开必需域 + C++ 原生拦截无关资源）
with Context(
    profile="cobalt",
    capabilities={"styling": True, "geometry": True, "canvas": True, "media": True},
    block_resources=["font", "media"],
    block_urls=["*google-analytics*", "*doubleclick*"],
) as ctx:
    ...
```

---

## 四种内置预设档位

| 预设 | 说明 | 28 个可选域状态 | 默认资源拦截 | WebIDL 指纹一致性 | 典型适用场景 |
| --- | --- | --- | --- | --- | --- |
| `"full"`（默认） | 全量立即装配，保持与旧版 100% 兼容 | 全部 `full` | 无 | **100% 字节级一致**（含 `window` 键顺序） | 兼容既有脚本、严格全量仿真 |
| `"lazy"` | Firefox 同款按需懒解析 | 18 个外围域 `lazy`，其余 `full` | 无 | **100% 表面积/原型链/Navigator/Brand 一致** | 反爬/风控页、多 `iframe` 页、通用提速首选 |
| `"balanced"`（别名 `"automation"`） | 关停冷门硬件/应用 API | 18 个外围域 `off`，保留 DOM/CSS/几何/Canvas2D/Media/Workers/Crypto/Observers | 无 | 不暴露被关闭的外围接口 | 常规页面自动化、带样式/Canvas/图片交互 |
| `"cobalt"`（别名 `"minimal"`） | 极致裁剪模式，同时跳过 1,160 个 `CSSStyleProperties` 与原型键重排 | 仅保留 `crypto`、`messaging`、`observers` 与核心内核，其余 25 个域 `off` | `stylesheet`、`image`、`font`、`media` | 仅暴露核心 DOM/JS/Fetch 接口 | 纯 DOM/JS/API 采集、高并发轻量执行、自定义站点画像底座 |

> 说明：即使不修改任何代码继续使用默认 `"full"` 档位，引擎也已自动包含通用加速（WebGL 渲染器清洗零正则快路径、locale 校验缓存、DOM 原生直连与 `O(1)` 接口查找、无追踪时跳过日志格式化、原型排序单遍零分配优化以及 256 MiB 动态堆上限）。

### Windows x64 实测对比（`Engine(prewarm=0)`）

| 指标 | 优化前基线 | `full` | `lazy` | `balanced` | `cobalt` |
| --- | ---: | ---: | ---: | ---: | ---: |
| 独立 `Context()` 冷启动 | 73.26 ms | 48.42 ms | 44.87 ms | 47.60 ms | 39.87 ms |
| `Engine` 首会话启动 | 47.79 ms | 15.32 ms | 12.25 ms | 13.24 ms | 7.52 ms |
| `Engine` 稳态会话启动 | 21.32 ms | 12.99 ms | 10.22 ms | 10.12 ms | 5.64 ms |
| `Engine` 单会话私有内存 | 12.96 MiB | 11.71 MiB | 10.44 MiB | 10.44 MiB | 8.69 MiB |
| 单 `<iframe>` 创建耗时 | 27.17 ms | 10.17 ms | 7.10 ms | 7.02 ms | 3.71 ms |
| 单 `<iframe>` 私有内存 | 4.08 MiB | 3.28 MiB | 2.63 MiB | 2.63 MiB | 1.52 MiB |
| 35 `iframe` 并发压测 | OOM（4.3 s） | 394.8 ms | 294.1 ms | 282.9 ms | 130.7 ms |
| 50 `iframe` 建删轮转 | OOM（4.4 s） | 546.9 ms | 386.8 ms | 389.8 ms | 199.2 ms |

---

## Python API 参数参考

以下参数同时适用于 `Context(...)` 与 `engine.context(...)`；`Engine(profile=...)` 可为该引擎下的所有会话设置默认档位（单个会话传参会覆盖引擎默认值）。

| 参数 | 类型 | 作用 |
| --- | --- | --- |
| `profile` | `str \| dict \| Path \| None` | 预设名（`"full"` / `"lazy"` / `"balanced"` / `"cobalt"`）、JSON 字符串、配置字典，或指向 `.json` 文件的路径。 |
| `capabilities` | `dict[str, bool \| str] \| None` | 在 `profile` 基础上按域细粒度覆写。值可为 `True`/`"full"`、`False`/`"off"` 或 `"lazy"`。 |
| `block_resources` | `Iterable[str] \| None` | C++ 原生拦截的资源类型列表，支持 `"stylesheet"`（别名 `"css"`）、`"image"`（`"img"`）、`"font"`、`"media"`、`"iframe"`、`"script"`。显式传入时会替换预设的默认拦截列表。 |
| `block_urls` | `Iterable[str] \| None` | URL 拦截规则列表（不含 `*` 时做子串匹配，含 `*` 时做通配符匹配）。 |
| `allow_urls` | `Iterable[str] \| None` | URL 白名单规则列表，优先级高于 `block_resources` 与 `block_urls`。 |
| `allow_only` | `bool \| None` | 为 `True` 时，拒绝所有未命中 `allow_urls` 的外部网络请求。 |
| `skip_prototype_ordering` | `bool \| None` | 为 `True` 时跳过 WebIDL 原型属性顺序重排（`"cobalt"` 预设默认开启，其余预设默认关闭）。 |
| `max_heap_mb` | `int \| None` | 单个会话 SpiderMonkey GC 堆上限（单位 MiB，默认 `256`，按需提交物理内存）。 |

> 注意：`put_resource(...)` 注入的离线本地资源、`data:` URL 和 `blob:` URL 不会被 `block_resources` 误拦，确保离线测试与内联图片/脚本正常工作。

---

## 可配置能力域列表（28 个可选域）

核心内核（`runtime`、`interaction`、`browser_environment`、`document_model`、`execution_scheduling`、`resource_network`、`web_platform`、`web_console`）始终启用。其余 28 个可选域均可独立设为 `"full"`、`"lazy"` 或 `"off"`：

| 域名 | 可用别名 | 说明 | `lazy` 预设 | `balanced` 预设 | `cobalt` 预设 |
| --- | --- | --- | --- | --- | --- |
| `gpu` | `web_gpu`, `webgpu` | WebGPU（40 个全局接口 + `navigator.gpu`） | `lazy` | `off` | `off` |
| `audio` | `web_audio` | Web Audio（34 个音频节点与上下文接口） | `lazy` | `off` | `off` |
| `webgl` | `graphics`, `web_graphics` | WebGL / WebGL2（17 个接口，`getContext('webgl')` 自动激活） | `lazy` | `off` | `off` |
| `rtc` | `web_rtc`, `webrtc` | WebRTC（18 个接口） | `lazy` | `off` | `off` |
| `speech` | `web_speech` | SpeechSynthesis / SpeechRecognition（16 个接口） | `lazy` | `off` | `off` |
| `indexeddb` | `web_indexeddb`, `idb` | IndexedDB（12 个接口） | `lazy` | `off` | `off` |
| `service_worker` | `web_service_worker`, `sw` | ServiceWorker / Push / CookieStoreManager（8 个接口） | `lazy` | `off` | `off` |
| `animation` | `web_animation`, `animations` | Web Animations（7 个接口 + `Element.animate` / `getAnimations`） | `lazy` | `off` | `off` |
| `credentials` | `web_credentials` | WebAuthn / Credentials（7 个接口 + `navigator.credentials`/`login`） | `lazy` | `off` | `off` |
| `midi` | `web_midi` | Web MIDI（6 个接口 + `navigator.requestMIDIAccess`） | `lazy` | `off` | `off` |
| `trusted_types` | `web_trusted_types`, `trusted` | Trusted Types（6 个接口） | `lazy` | `off` | `off` |
| `geolocation` | `web_geolocation` | Geolocation（4 个接口 + `navigator.geolocation`） | `lazy` | `off` | `off` |
| `gamepad` | `web_gamepad` | Gamepad（4 个接口） | `lazy` | `off` | `off` |
| `permissions` | `web_permissions` | Permissions & Notification（3 个接口 + `navigator.permissions`） | `lazy` | `off` | `off` |
| `clipboard` | `web_clipboard` | Clipboard（2 个接口 + `navigator.clipboard`） | `lazy` | `off` | `off` |
| `locks` | `web_locks` | Web Locks（2 个接口 + `navigator.locks`） | `lazy` | `off` | `off` |
| `wake_lock` | `web_wake_lock`, `wakelock` | Wake Lock（2 个接口 + `navigator.wakeLock`） | `lazy` | `off` | `off` |
| `broadcast` | `web_broadcast` | `BroadcastChannel` | `lazy` | `off` | `off` |
| `canvas` | `web_canvas` | Canvas 2D / OffscreenCanvas（Skia） | `full` | `full` | `off` |
| `styling` | `web_styling`, `css` | CSS 级联、`getComputedStyle`、样式表与 `CSSStyleProperties` | `full` | `full` | `off` |
| `geometry` | `web_geometry`, `layout` | `getBoundingClientRect`、盒模型测量、字体度量 | `full` | `full` | `off` |
| `font_loading` | `fonts` | `FontFace` / `document.fonts` | `full` | `full` | `off` |
| `media` | `web_media` | `ImageBitmap`、媒体编解码、MediaDevices/MediaStream | `full` | `full` | `off` |
| `workers` | `web_workers` | `Worker` / `SharedWorker` 子进程 | `full` | `full` | `off` |
| `security` | `web_security`, `csp` | Content Security Policy 校验 | `full` | `full` | `off` |
| `crypto` | `web_crypto` | `crypto.subtle` / `getRandomValues` | `full` | `full` | `full` |
| `messaging` | `web_messaging` | `MessageChannel` / `MessagePort` / `structuredClone` | `full` | `full` | `full` |
| `observers` | `web_observers` | `MutationObserver` / `ResizeObserver` / `IntersectionObserver` | `full` | `full` | `full` |

> 懒加载工作原理（零物化枚举）：以上 18 个支持 `lazy` 的域在 Realm 初始化时不分配任何 C++ 状态与 JS 原型对象；当脚本首次读取其全局构造器（如 `AudioContext`、`RTCPeerConnection`、`indexedDB`）、访问对应 `navigator.*` / `Element.animate` 成员、或调用 `canvas.getContext("webgl")` 时，仅物化对应那 1 个域。即使页面脚本调用 `Object.keys(window)`、`for..in window`、`Object.getOwnPropertyNames(window)` 或 `Reflect.ownKeys(window)` 做全量指纹枚举，引擎也会直接按 `isSecureContext` 与可枚举属性表返回完整键名而**不触发任何懒域物化**；在非安全上下文（`http://`）下探测 `[SecureContext]` 专属全局名（如 `GPU`、`ClipboardItem`）同样会直接短路返回 `undefined` 且不物化对应域。因此风控站点的枚举探测既不损失性能，也不会污染 `capabilities_report()` 与 `export_site_profile()` 的录制结果。

---

## 自动录制站点画像（Cobalt 工作流）

无需手动猜测目标网页用到了哪些接口，可用 `lazy` 模式跑一次完整业务，再一键导出最小配置文件：

### 第一步：录制并导出 `site-profile.json`

```python
from ruyijs import Context

with Context(profile="lazy") as ctx:
    ctx.navigate("https://target.example/")
    ctx.advance(2000)
    # 执行你的完整业务交互...

    # 查看本次实际触发了哪些域、哪些懒域全程未被触达
    report = ctx.capabilities_report()
    print("已使用:", report["materialized"])
    print("未使用（可裁剪）:", report["unmaterialized_lazy"])

    # 导出站点专属 JSON 配置：
    # - mode="off"：未用到的域彻底关闭（极致性能）
    # - mode="lazy"：未用到的域保持懒加载（若站点可能间歇性探测指纹）
    ctx.export_site_profile(
        "profiles/target-site.json",
        mode="off",
        block_resources=["font", "media"],
        skip_prototype_ordering=False,
    )
```

导出的 JSON 文件结构示例（也可手工微调）：

```json
{
  "preset": "full",
  "domains": {
    "animation": "off",
    "audio": "off",
    "canvas": "full",
    "geometry": "full",
    "gpu": "off",
    "media": "full",
    "midi": "off",
    "observers": "full",
    "rtc": "off",
    "styling": "full",
    "webgl": "off"
  },
  "block_resources": ["font", "media"],
  "block_urls": ["*analytics*", "*doubleclick*"],
  "allow_urls": ["https://target.example/*"],
  "allow_only": false,
  "skip_prototype_ordering": false,
  "max_heap_mb": 256
}
```

> 录制最佳实践：
> - **只在完整业务闭环后导出 `mode="off"`**：切勿仅跑冒烟/首屏加载就用 `mode="off"` 冻结配置，否则后续交互阶段（如验证、加密、Canvas/Audio 采样）才会用到的懒域会被误关；对多阶段或含随机风控探测的站点，优先用 `mode="lazy"`。
> - **多轮/并发任务优先使用 `Engine`**：每次独立新建 `Context()` 会付出 ~35 ms 操作系统进程创建与 DLL 装载开销；复用同一个 `Engine(profile=...)` 启动会话仅需 5.6–10.2 ms，且每个会话依然拥有完全独立的线程、Cookie、存储与 Profile。

### 第二步：生产环境直接加载

```python
from pathlib import Path
from ruyijs import Engine

# 整个 Engine 下所有会话默认复用该站点画像
with Engine(profile=Path("profiles/target-site.json"), prewarm=1, max_helpers=8) as engine:
    ctx = engine.context()
    ctx.navigate("https://target.example/")
    ctx.advance(2000)
```

同一 `Engine` 内不同会话的 Profile 完全隔离，可以同时跑 `full`、`lazy` 和多个不同站点的 `site.json` 互不影响。

---

## 典型场景推荐配置

### 1. 强反爬 / 风控挑战站点
```python
with Engine(profile="lazy", prewarm=1) as engine:
    ctx = engine.context()
```
- 零指纹退化（全部 731 个接口与 47 个 `Navigator.prototype` 属性顺序与 `full` 一致）；
- 首会话启动提速 3.6×，单 `iframe` 提速 3.5× 且内存下降 38%。

### 2. 带样式、元素测量、图片与 Canvas 2D 的页面自动化
```python
with Engine(profile="balanced", prewarm=1) as engine:
    ctx = engine.context(block_resources=["font", "media"])
```
- 完整保留 `getComputedStyle`、`getBoundingClientRect`、`Image`、`Canvas 2D`、`MouseEvent`、`MutationObserver`；
- 屏蔽字体与音视频下载，避免无用带宽消耗。

### 3. 纯 DOM / JS / XHR / Fetch 数据采集（极致吞吐）
```python
with Engine(profile="cobalt", prewarm=0) as engine:
    ctx = engine.context(
        block_urls=["*google-analytics*", "*googletagmanager*", "*facebook.net*"],
    )
```
- 跳过样式表下载阻塞（`WaitForStyleSheets`）、图片请求、1,160 个 `CSSStyleProperties` 与原型重排；
- 稳态会话启动 ~5.8 ms，单 `iframe` ~3.7 ms / 1.52 MiB。

---

## 命令行、诊断与基准工具

### 1. CLI 参数（`dist/js.exe`）
```powershell
# 传入预设名
.\dist\js.exe --ruyijs-runtime --ruyijs-profile lazy -e "typeof AudioContext"

# 传入内联 JSON 配置
.\dist\js.exe --ruyijs-runtime --ruyijs-profile '{"preset":"cobalt","domains":{"styling":true}}' -e "typeof getComputedStyle"
```

### 2. 开启微秒级 Realm 启动剖析（`RUYIJS_PERF_TRACE=1`）
设置环境变量 `RUYIJS_PERF_TRACE=1` 后，每次初始化 Realm 都会向 `stderr` 打印每个阶段（`CreatePage`、各域组、`LinkInterfaceObjects`、`OrderInterfacePrototypes`）的毫秒耗时，关闭时零开销：
```powershell
$env:RUYIJS_PERF_TRACE="1"
.\dist\js.exe --ruyijs-runtime --ruyijs-profile lazy -e "1"
```

### 3. RPC 与控制协议扩展
- **Engine 控制管道 `open` 请求**：新增可选字符串字段 `"profile"`（预设名或紧凑 JSON 字符串）。
- **Session RPC**：新增 `{"op": "capabilities"}`，返回当前会话的 `profile`、`configured`、`materialized`、`unmaterialized_lazy`、`blocked_resources` 与 `skip_prototype_ordering`。

### 4. 性能基准与回归验证脚本
```powershell
# 采集基准并输出 JSON
.\.venv\Scripts\python.exe tools\bench_perf.py --profile lazy --output artifacts\perf-lazy.json

# 对比两份基准报告（含 WebIDL 一致性比对）
.\.venv\Scripts\python.exe tools\bench_perf.py --compare artifacts\perf-baseline.json artifacts\perf-lazy.json

# 运行全部 11 项功能/一致性/零物化枚举/崩溃回归/OOM/站点画像自动化测试
.\.venv\Scripts\python.exe tools\test_perf_optimizations.py
```

---

## 5. 实测站点画像：`clifford.io/demo/cloudflare-turnstile`

针对该站点做过完整的 profile 对照实测，结论如下。**这个站点的接口探测覆盖全部 28 个可选域，
不能用 `balanced` / `cobalt` 裁剪，只能用 `full` 或 `lazy`。**

### 5.1 各档位实测结果（同一出口 IP、同一指纹）

| profile | 结果 | `capabilities_report()` | 备注 |
| --- | --- | --- | --- |
| `full` | ✅ token 成功 | 28 个域全部 materialized，`unmaterialized_lazy=[]` | 基线 |
| `lazy` | ✅ token 成功 | **28 个域仍全部 materialized** | 站点主动枚举了所有接口，懒加载未省域 |
| `balanced`（关 18 个外围域） | ❌ widget 不渲染（`cb=None`） | — | 被裁剪的接口正是站点探测项 |
| `cobalt`（关 25 个域） | ❌ `TypeError: e.getBoundingClientRect is not a function` | — | geometry/styling 被关，widget 直接报错 |

关键点：即使是 `lazy`，站点脚本通过 `Object.keys(window)` / `for..in` 之类的全量枚举把
18 个懒域全部触发物化。`unmaterialized_lazy` 为空，证明这个站点**没有可裁剪的域**。
文档前面「懒加载零物化枚举」的优化对通用页面成立，但对该站点不成立——它就是要摸全部接口。

### 5.2 资源拦截实测

| 配置 | 结果 |
| --- | --- |
| 默认（无拦截） | ✅ |
| `block_resources=["font"]` | ✅ 安全，widget 不依赖 web font |
| `block_resources=["font","image"]` | ❌ widget 的 `ci` 请求返回 `image/png` 验证码图，拦 image 会坏 |
| `block_urls=["*cloudflareinsights*","*beacon.min.js*"]` | ✅ 安全，该请求本来就是 `status=0` 的失败埋点，挡掉可省一次等待 |

### 5.3 推荐配置

```python
from ruyijs import Context

with Context(
    profile="lazy",                       # full 也可以，lazy 无实质收益但不劣化
    block_resources=["font"],             # 安全：widget 不用 web font
    block_urls=["*cloudflareinsights*", "*beacon.min.js*"],  # 安全：挡失败埋点
    tls=128,
) as ctx:
    ctx.configure_fingerprint(profile_for(128))   # UA 与 tls 对齐
    ...
```

**不要**用 `balanced` / `cobalt`，**不要**拦 `image`（验证码图是 `image/png`）。

### 5.4 端到端耗时与真正的瓶颈

profile 优化对总耗时的影响在噪声内。实测 4 档位/配置的总耗时都在 8–13 秒波动，
主要瓶颈是**上游 Verify 的网络往返**（checkbox 出现前的 3.5–7 秒），不是本地能力装配。

分段实测（`lazy` + 最小页面）：

| 阶段 | 秒 |
| --- | --- |
| `load_page` | 1.4 |
| 等 checkbox（Verify 网络往返） | 4.9–7.2 |
| 点击 | 0.2 |
| 点击 → token | 1.5–1.7 |
| 页内 JS `fetch()` 提交 | 1.1–2.2 |
| **总计** | **9.5–13.5** |

`block_urls` 挡掉 beacon 埋点能省一次必然失败的请求等待，是这里唯一稳定的小优化。
想再往下压必须改事件循环：`advance()` 在 system clock 下必须分片调用（单次大 `advance`
不会 pump 上游响应到交互态），这是 ruyijs 调度器的固有行为，见 `probe_timing_fine.py`。
