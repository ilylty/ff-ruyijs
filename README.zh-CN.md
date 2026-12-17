<div align="center">

# ff-ruyijs

### 在 Python 中以真实的 Firefox 内核执行任意站点 JavaScript

**面向浏览器一致性研究与自动化场景的无头 Firefox 运行时。**<br>
原生嵌入真实的 Firefox 160 SpiderMonkey JS 引擎与 Necko 网络栈，无窗口、无 GPU 渲染器——<br>
适用于 Web 运行时行为验证、站点脚本执行、数据采集与反爬质询通过。

[English](README.md) · **简体中文**

[新增特性](#-本分支fork新增特性) · [安装说明](#-安装说明) · [快速开始](#-快速开始) · [验证示例](#-验证示例) · [核心 API](#-核心-api-概览) · [文档索引](#-相关文档) · [开源协议](#-开源协议)

</div>

> **Fork 说明：** 本仓库（[`ilylty/ff-ruyijs`](https://github.com/ilylty/ff-ruyijs)）Fork 自原仓库 [`cutetailbud/ff-ruyijs`](https://github.com/cutetailbud/ff-ruyijs)（上游 v0.4.3）。在保持与上游 SpiderMonkey（Firefox 160.0）+ Necko 架构及 Python API 兼容的基础上，新增了能力档位与按需懒加载、TLS 握手前按 URL 分流代理、异步并发 I/O 调度、跨文档 `init_script()` 与可信偏移点击对齐、原生流式 WebAssembly 以及更多站点验证示例。

> **免责声明：** 本项目仅用于研究浏览器一致性与自动化运行时技术，反对任何形式的恶意攻击与暴力滥用。请在遵守目标站点服务条款及相关法律法规的前提下使用。源码采用 `AGPL-3.0-only` + 商业授权双协议（见 [COMMERCIAL-LICENSE.md](COMMERCIAL-LICENSE.md)）。

---

## 核心定位

相比携带完整 GUI、合成器与高内存占用的 Headless Chrome / Playwright / Puppeteer，`ff-ruyijs` 只保留执行站点脚本与网络交互所需的核心浏览器能力：

- **真实 SpiderMonkey（Firefox 160.0）**：原生 JIT 编译、完整 ES 语义、Shadow DOM、Workers、WebCrypto、WebAssembly 与 Firefox 一致的异常和原型链。
- **真实 Necko 网络栈 + Firefox TLS 指纹**：支持按 Firefox `100`–`160` 切换 TLS ClientHello、HTTP/2 设置与 HTTP/3 优先级，原生支持 HTTP / HTTPS / SOCKS4 / SOCKS5 代理、重定向、Cookie 与 `Referer` 链路。
- **进程级或共享进程线程级隔离**：每个 `Context` 默认独立进程；也可通过 `Engine` 在单进程内以独立线程并发托管多个彼此隔离的会话。
- **可控时钟驱动**：默认逻辑时钟配合 `ctx.advance(ms)` 推进事件循环，或调用 `ctx.configure_clock("system")` 绑定真实系统时钟。

---

## 本分支（Fork）新增特性

相较于上游 [`cutetailbud/ff-ruyijs`](https://github.com/cutetailbud/ff-ruyijs) v0.4.3，`main` 分支重点新增了以下能力与修复：

### 1. 能力档位、按需懒加载与 C++ 原生资源拦截（`profile`）
在**同一个二进制文件**内按会话切换“高保真反爬模式”与“轻量裁剪模式”（详见 [docs/profiles.zh-CN.md](docs/profiles.zh-CN.md)）：
- **稳定预设（`"full"`、`"lazy"`）**：
  - `"full"` *(默认)* — 全量立即装配 28 个可选 WebIDL 域，与上游脚本 100% 兼容。
  - `"lazy"` — 将 WebGPU、WebAudio、WebGL、WebRTC、Speech、IndexedDB、ServiceWorker、Animations、Credentials、MIDI、TrustedTypes、Geolocation、Gamepad、Permissions、Clipboard、Locks、WakeLock、BroadcastChannel 共 18 个外围域设为按需物化；同时 `Object.keys(window)` / `for..in window` / `Reflect.ownKeys(window)` 枚举不触发物化，保持 100% 接口表面积一致。
- **`[实验性功能]` `off` 能力域裁剪（`mode="off"` / `"balanced"` / `"cobalt"`）**：
  - 通过 `capabilities={"...": "off"}`、`export_site_profile(path, mode="off")`，或使用 `"balanced"` *（别名 `"automation"`，18 个域设为 `off`）* 与 `"cobalt"` *（别名 `"minimal"`，25 个域设为 `off`，跳过 1,160 个 `CSSStyleProperties` 与原型键排序，并在 C++ 层拦截 `stylesheet`/`image`/`font`/`media`）* 均属于**实验性功能**：将域设为 `off` 会从 `window` 中移除对应外围 API，接口表面积不再与完整浏览器完全一致，强反爬站点请优先使用 `"lazy"` 或 `"full"`，启用前需在完整业务流中验证。
- **细粒度控制与站点画像**：支持 `block_resources`、`block_urls`、`allow_urls`、`allow_only`、`skip_prototype_ordering`、`max_heap_mb`，并可在 `"lazy"` 下通过 `ctx.capabilities_report()` 与 `ctx.export_site_profile("site-profile.json")` 导出站点配置。
- **可运行示例**：`python -m ruyijs.examples profiles`（[examples/profiles/profiles.py](examples/profiles/profiles.py)）。

### 2. TLS 握手前按 URL 分流代理与自定义 CA（`proxy_rules`、`ca_bundle`）
在 HTTPS 隧道建立与 TLS 握手之前，直接基于**明文完整 URL** 进行有序代理路由（详见 [docs/proxy-routing.zh-CN.md](docs/proxy-routing.zh-CN.md)）：
- 同一 `https://host` 下的不同路径/查询参数也可分发到不同的 `socks5://`、`socks5h://`、`socks4://`、`socks4a://`、`http://`、`https://` 隧道或 `"direct"` 直连。
- 按规则顺序首次命中生效，支持 `*`/`?` 通配符、子串与 `re:` 正则，支持跨 `3xx` 重定向逐跳重算，并为不同代理隔离连接池与 TLS 会话复用。
- 支持通过 `ca_bundle` 指定自定义 PEM CA 证书文件或目录。
- **可运行示例**：`python -m ruyijs.examples proxy-routing`（[examples/proxy_routing/proxy_routing.py](examples/proxy_routing/proxy_routing.py)）。

### 3. 异步并发 I/O 调度（`perf/async-parallel-io`）
并发化动态 CSP 脚本抓取、Worker 内部 XHR 请求与子 `<iframe>` 文档加载，使 `advance()` 能够流水线式消化多个并发子资源完成事件，缩短多资源页面等待耗时。

### 4. 跨文档前置注入、可信偏移点击与 Web API 一致性修复
- **`ctx.init_script(source)`**：在每个文档（含跨域 `<iframe>`）的全局对象就绪后、首段页面脚本执行前注入初始化脚本。
- **跨子帧可信偏移点击**：`ctx.click(target, offset_x=..., offset_y=...)` 支持以目标元素中心为基准按像素偏移点击并准确投递至命中子帧；对齐真实浏览器的指针与传统 `UIEvent` 字段（`pointerId`、`which`、`button`、`buttons`、`composed`、`isPrimary` 以及按压期微位移事件）。
- **原生 `WebAssembly.instantiateStreaming(Response)`**：移除 JS 垫片，直接通过宿主 `JS::ConsumeStreamCallback` 消费 Necko `Response` 字节流完成编译。
- **其他运行时与兼容性修复**：
  - 补全无媒体资源时 `HTMLMediaElement` / `HTMLVideoElement` / `TimeRanges` 的标准成员与返回值。
  - 子帧未捕获脚本异常不再错误污染宿主文档加载状态。
  - `window.length` 与帧索引读取排除 shadow-root 内部 iframe，与真实浏览器 DOM 树口径一致。
  - 改进 Windows 仅 `dist/` 壳场景下的 `RUYIJS_NECKO_PYTHON` 自动定位，解耦 `firefox/` 子模块构建流程。

> **如需 JS / 污点传播 Trace 能力：** `main` 分支默认保持完整的 SpiderMonkey JIT 执行与运行时纯净度；弹性启停、Opcode 采样及 Tier-2 污点传播追踪功能详见 **`trace`** 分支（`git checkout trace`）。

---

## 安装说明

- **Python 版本**：3.10+（支持 Windows x64、macOS arm64、Linux x86_64，最高已测试至 Python 3.14）
- **无需安装系统浏览器**：原生 SpiderMonkey + Necko 运行时直接由 `firefox/` 子模块编译打包。

### 从本仓库安装（源码 / 开发模式）

```bash
git clone --recurse-submodules https://github.com/ilylty/ff-ruyijs
cd ff-ruyijs
pip install -e . --no-build-isolation
```

若仓库根目录已存在编译好的 `dist/js.exe`（Windows）或 `dist/js`（Linux/macOS），`ruyijs` 会优先使用源码目录的运行时（也可通过 `Context(shell=...)` 或环境变量 `RUYIJS_SHELL` 显式指定）。编译与平台说明见 [docs/macos.zh-CN.md](docs/macos.zh-CN.md)、[docs/linux.zh-CN.md](docs/linux.zh-CN.md) 与 [tools/README.md](tools/README.md)。

### 上游 PyPI 发行版

原仓库的基础版本（`0.4.3`，不含本 Fork 新增特性）可通过 PyPI 安装：

```bash
pip install ruyijs
```

---

## 快速开始

### 基础页面执行与指纹配置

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

### 共享 `Engine` + `lazy` 档位

```python
from ruyijs import Engine

with Engine(profile="lazy") as engine:
    with engine.context(block_resources=["font", "media"]) as ctx:
        ctx.navigate("https://example.com/")
        ctx.advance(2000)
        print(ctx.capabilities_report()["materialized"])
```

### 按 URL 明文规则走不同代理出口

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

## 验证示例

仓库内置统一示例启动器，所有示例均支持 `--proxy`、`--direct`、`--output` 与 `--help`：

```bash
python -m ruyijs.examples list
python -m ruyijs.examples <示例名> [--proxy URL | --direct] [--output result.json] [--help]
```

| 示例名 | 运行命令 | 验证目标与说明 | 源码路径 |
|---|---|---|---|
| `akamai` | `python -m ruyijs.examples akamai` | Akamai Bot Manager 3.x（`sensor_data` -> `_abck`，`sbsd` -> `bm_sc`） | [examples/akamai/akamai.py](examples/akamai/akamai.py) |
| `datadome` | `python -m ruyijs.examples datadome` | DataDome interstitial 设备检测（`plv2` + `plv3` -> `datadome` cookie） | [examples/DataDome/datadome.py](examples/DataDome/datadome.py) |
| `creepjs` | `python -m ruyijs.examples creepjs` | CreepJS 浏览器指纹一致性校验 | [examples/creepjs/creepjs.py](examples/creepjs/creepjs.py) |
| `profiles` | `python -m ruyijs.examples profiles` | `lazy` 零物化枚举、`export_site_profile()`、`[实验性功能]` `off`/`cobalt` 裁剪与 C++ 资源拦截 | [examples/profiles/profiles.py](examples/profiles/profiles.py) |
| `proxy-routing` | `python -m ruyijs.examples proxy-routing` | TLS 前 `proxy_rules` 分流（SOCKS5 / HTTP CONNECT / `"direct"`）与自定义 `ca_bundle` | [examples/proxy_routing/proxy_routing.py](examples/proxy_routing/proxy_routing.py) |
| `truepeople` | `python -m ruyijs.examples truepeople` | TruePeopleSearch Cloudflare 5s 托管质询 + Turnstile -> `cf_clearance` | [examples/truepeople/truepeople.py](examples/truepeople/truepeople.py) |
| `turnstile` | `python -m ruyijs.examples turnstile` | Cloudflare Turnstile 交互式复选框（`init_script` + 偏移 `click` + 页面内 `siteverify`） | [examples/turnstile/turnstile.py](examples/turnstile/turnstile.py) |
| `wildberries` | `python -m ruyijs.examples wildberries` | Wildberries 卖家页 `wbaas` 挑战与 `x_wbaas_token` `risk_score` | [examples/wildberries/wildberries.py](examples/wildberries/wildberries.py) |

也支持在同一 `Engine` 进程下复用运行多个示例：

```bash
python -m ruyijs.examples --shared akamai creepjs
```

---

## 核心 API 概览

| API | 用途 |
|---|---|
| `Context(...)` | 独立浏览器进程（或 `Engine` 内的独立线程会话）；支持 `proxy`、`proxy_rules`、`ca_bundle`、`tls`、`profile`（`"full"`/`"lazy"`，及 `[实验性功能]` `"balanced"`/`"cobalt"`/`"off"` 裁剪）、`capabilities`、`block_resources`、`block_urls`、`allow_urls`、`allow_only`、`http_timeout`、`http_read_timeout`、`max_heap_mb` |
| `Engine(...)` / `engine.context(...)` / `use_engine(engine)` | 在单进程内以独立线程并发运行多个互不干扰的 `Context` 会话，支持 `max_helpers` 与 `prewarm` |
| `ctx.eval(code, ...)` | 在页面 Realm 中执行 JS 并返回结果（传入 `to_py=False` 可保留实时 DOM/函数引用） |
| `ctx.load_page(url, html)` / `ctx.navigate(url)` | 在指定 URL 源下离线加载 HTML，或通过 Necko 发起完整页面导航 |
| `ctx.init_script(src)` | 注册全局前置脚本：在每个文档（含跨域子帧）的首段脚本运行前执行 |
| `ctx.click(target, offset_x=0, offset_y=0)` | 基于元素中心偏移量投递可信指针/鼠标/点击事件，可穿透进入命中的子帧 |
| `ctx.configure_fingerprint(profile)` | 配置 Navigator、Screen、Viewport、语言时区、WebGL 与 Speech 指纹档案 |
| `ctx.configure_clock(mode)` / `ctx.advance(ms)` | 在 `"logical"` 与 `"system"` 时钟之间切换，并推进事件循环与异步网络完成回调 |
| `ctx.set(name, value)` / `ctx.expose(fn, name)` | 向 JS 全局注入 Python 数据或暴露可供 JS 调用的 Python 回调 |
| `ctx.put_resource(url, body, ...)` | 离线注入或覆写指定 URL 的资源响应 |
| `ctx.net_log(clear=False)` / `ctx.export_cookies()` | 读取网络请求日志（支持 `clear=True` 清空）与当前 Cookie 状态 |
| `ctx.capabilities_report()` / `ctx.export_site_profile(path)` | 查看当前会话实际触发的懒加载域并导出站点配置（`mode="off"` 属于实验性功能） |
| `JSError` / `JSObject` / `JSFunction` | JS 异常详情与 Python 侧实时 JS 对象句柄 |

---

## 相关文档

- **能力档位、懒加载与站点裁剪**：[docs/profiles.zh-CN.md](docs/profiles.zh-CN.md) · [docs/profiles.md](docs/profiles.md)
- **TLS 握手前按 URL 分流代理**：[docs/proxy-routing.zh-CN.md](docs/proxy-routing.zh-CN.md) · [docs/proxy-routing.md](docs/proxy-routing.md)
- **共享 Engine 架构**：[docs/engine.zh-CN.md](docs/engine.zh-CN.md) · [docs/engine.md](docs/engine.md)
- **TLS / HTTP/2 / HTTP/3 指纹配置**：[docs/tls-profile.zh-CN.md](docs/tls-profile.zh-CN.md) · [docs/tls-profile.md](docs/tls-profile.md)
- **平台构建与运行时说明**：[docs/macos.zh-CN.md](docs/macos.zh-CN.md) · [docs/linux.zh-CN.md](docs/linux.zh-CN.md) · [docs/linux-baseline.md](docs/linux-baseline.md)
- **示例运行说明**：[examples/README.md](examples/README.md)

---

## 开源协议

`ff-ruyijs` 沿用上游 [`cutetailbud/ff-ruyijs`](https://github.com/cutetailbud/ff-ruyijs) 的**双协议授权**：

- **[`AGPL-3.0-only`](LICENSE)** — 开源使用与分发（含商业场景）须遵守 AGPL-3.0 条款；如对外分发修改版或通过网络向第三方提供托管服务，须公开完整对应源码。
- **[商业授权协议](COMMERCIAL-LICENSE.md)** — 用于闭源产品或私有部署场景时需获取商业授权。
- Mozilla 衍生代码（SpiderMonkey、Necko）保留 `MPL-2.0` 协议；第三方声明见 [`NOTICE`](NOTICE)。
