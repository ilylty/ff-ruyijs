# 按明文 URL 规则动态分流 HTTPS 出站代理（`proxy_rules`）

在常规 HTTPS 代理链路中，流量进入 TLS 握手后，代理服务端在 `CONNECT` / SOCKS 阶段通常只能看到目标的 `host:port` 与 SNI，无法获知 URL 的路径或查询参数。`ff-ruyijs` 的 `proxy_rules` 在**客户端尚未建立隧道和 TLS 加密之前**（仍持有完整明文 HTTP/HTTPS URL 时）按有序规则进行匹配，使发往同一站点的不同 HTTPS 业务路径可以分流到不同的 SOCKS / HTTP 隧道或直连出站，同时保持各隧道连接池与 NSS TLS 会话缓存完全隔离。

```python
from ruyijs import Context

rules = [
    ("*/tunnel-a/*", "socks5://127.0.0.1:1081"),
    ("/tunnel-b/", "http://userB:passB@127.0.0.1:8082"),
    {"regex": r"/tunnel-c/.*channel=vip", "proxy": "socks5h://userC:passC@127.0.0.1:1083"},
    {"match": "*/direct/*", "proxy": "direct"},
]

with Context(
    proxy="http://127.0.0.1:8080",   # 未命中任何规则时的默认回退代理
    proxy_rules=rules,
) as ctx:
    ctx.navigate("http://portal.example/start")
    ...
```

---

## 工作原理

1. **加密前明文 URL 路由**
   页面中的 `navigate()`、`fetch()`、`XMLHttpRequest`、`<script>`、样式/图片加载及 Worker 网络请求，最终统一把完整明文 URL 交给 Necko 传输辅助进程（[necko_oneshot.py](file:///J:/workspace/ff-ruyijs-feature/src/resource_network/necko_oneshot.py)）。
2. **先匹配规则，再建立隧道与 TLS**
   在 `serve()` 调用 `open_response(...)` 之前，`transport_proxies(url)` -> `resolve_proxy_for_url(url)` 对完整明文 URL（含 `scheme://host[:port]/path?query`）按规则顺序匹配第一条命中项：
   - 若命中某条规则并指定了代理 URL，则先对该代理建立对应隧道（SOCKS4/4a/5/5h 协商，或对代理发送 `CONNECT host:port`），再在隧道内完成 NSS TLS 握手（Firefox 160 ClientHello / ALPN）并发送加密 HTTPS 请求。
   - 若命中规则的目标为 `"direct"` / `""` / `None`，立即以直连出站，不再回退到 `proxy=`。
   - 若所有规则均未命中，则回退到 `Context(proxy=...)` 指定的默认代理（未设置则直连）。
3. **跨跳重定向（3xx）逐跳重匹配**
   Necko 辅助进程内 `redirectionLimit = 0`，3xx 响应会返回给页面侧逐跳跟随。例如从明文 `http://portal.example/redirect-a` 返回 `302 Location: https://biz.example/tunnel-a/next` 时，第 1 跳按明文 HTTP URL 路由，第 2 跳会重新用新 URL 命中 `*/tunnel-a/*` 切入对应 HTTPS 隧道。
4. **连接池与 TLS 会话严格隔离**
   底层 `HTTPAdapter` 的连接池键包含 `(scheme, host, port, proxy, ...)`，TLS 会话缓存键同样包含 `proxy` 字符串。即使所有请求均访问同一 `https://host:port`，只要匹配的代理不同，就不会复用同一条 TCP 隧道或 TLS 会话；而命中同一个代理的同源请求（如 `/tunnel-a/order` 与 `/tunnel-a/profile`）则正常复用该隧道内的连接。

---

## Python API 参考

### `Context(...)` / `Engine.context(...)`

| 参数 | 类型 | 说明 |
|---|---|---|
| `proxy` | `str \| None` | 默认/回退代理 URL，支持 `http://`、`https://`、`socks5://`、`socks5h://`、`socks4://`、`socks4a://`（可带百分号编码的 `user:pass@`）；`None` 或 `""` 表示直连 |
| `proxy_rules` | `list \| tuple \| dict \| None` | 按顺序求值的 URL 路由规则，**先命中者生效**；可单独使用，也可与 `proxy` 回退配合使用 |
| `ca_bundle` | `str \| os.PathLike \| None` | 可选自定义 PEM 根证书文件或目录路径；未设置时默认使用内置 Firefox CA 根证书库 |

### 支持的规则写法

1. **二元组列表**：`[(pattern, proxy_or_direct), ...]`
   - `( "*/tunnel-a/*", "socks5://127.0.0.1:1081" )`
   - `( "*/direct/*", "direct" )`
2. **字典列表**：支持以下字段
   - 匹配模式键：`match` / `pattern` / `url`（或直接用 `regex` 键指定正则表达式）
   - 可选 `type`：`"glob"`（默认）或 `"regex"`
   - 目标代理键：`proxy`（代理 URL，或 `None` / `""` / `"direct"`）
3. **映射字典**：`{pattern: proxy_or_direct, ...}`（按插入顺序匹配）

### 模式匹配语义

| 模式形态 | 匹配规则 | 示例 |
|---|---|---|
| 含 `*` 或 `?`（默认 `glob`） | 全 URL 锚定通配匹配：`*` 匹配任意字符序列（含 `/`），`?` 匹配单个字符 | `"https://*/api/a/*"`、`"*://*.example.com/v?/pay"` |
| 不含 `*` 且不含 `?`（默认 `glob`） | 子串包含匹配（`pattern in url`，与 `block_urls` 一致） | `"/tunnel-b/"`、`"host=vip"` |
| 以 `re:` 开头，或 `{"regex": ...}` / `"type": "regex"` | Python `re.search` 正则匹配完整明文 URL | `"re:/tunnel-c/.*channel=vip"` |

> 注意：`proxy_rules` 在构造 `Context` / `Engine.context` 时即会校验模式字符串和代理 URL（协议、主机名、端口范围及禁止 `\r\n\x00`），无效配置会直接抛出 `ValueError` 或 `TypeError`。在 `Engine` 中共享同一 `network=` 名称的会话，必须使用一致的 `proxy`、`proxy_rules`、`ca_bundle`、`tls` 和超时配置。

---

## 环境变量说明

通过 API 传参会自动在隔离的子进程环境中设置以下变量，高级场景下也可直接设置：

| 环境变量 | 说明 |
|---|---|
| `RUYIJS_PROXY_RULES` | JSON 数组字符串，元素格式为 `{"match": "...", "type": "glob" \| "regex", "proxy": "..."}` |
| `RUYIJS_HTTP_PROXY` | 未命中任何规则时的默认回退代理 URL |
| `RUYIJS_CA_BUNDLE` | 自定义 PEM 证书路径或目录；未设置时保持默认 Firefox 根证书校验 |
| `RUYIJS_PROXY_TRACE` | 设为 `1` 或 `true` 时，Necko helper 向 `stderr` 输出 `[proxy-route] url=... rule=... -> ...` 路由日志 |

---

## 端到端流量验证脚本

仓库内置离线自验证脚本 [ci/proxy_url_routing_check.py](file:///J:/workspace/ff-ruyijs-feature/ci/proxy_url_routing_check.py)，在同一本地环境中启动：

- 1 个明文 HTTP 门户（含 JS `fetch` 调用及 HTTP -> HTTPS 302 跳转）
- 1 个本地 TLS 1.3 HTTPS 业务服务端（签发临时 CA + `localhost` / `127.0.0.1` 证书）
- 4 个真实隧道监听器（`Tunnel-A` SOCKS5、`Tunnel-B` HTTP CONNECT + Basic 认证、`Tunnel-C` SOCKS5h + 账密认证 + 域名解析、`Tunnel-D-Fallback` HTTP CONNECT/转发）与直连对照分支

脚本分别在独立 `Context` 与共享 `Engine` 下运行，同时记录隧道侧首包字节（明文 HTTP vs 加密 TLS `0x16` ClientHello/SNI/ALPN）、隧道出口本地 TCP 端口与 HTTPS 服务端解密收到的请求路径和 `peer_port`，校验 URL 规则到物理出站隧道的一一对应关系。运行方式：

```powershell
.\.venv\Scripts\python.exe ci\proxy_url_routing_check.py
```

---

## 相关文件

- [python/ruyijs/_context.py](file:///J:/workspace/ff-ruyijs-feature/python/ruyijs/_context.py) — `proxy_rules` 与 `ca_bundle` 参数校验、序列化及独立进程/引擎透传
- [python/ruyijs/_engine.py](file:///J:/workspace/ff-ruyijs-feature/python/ruyijs/_engine.py) — `Engine._open` 控制消息透传
- [src/runtime/engine.cpp](file:///J:/workspace/ff-ruyijs-feature/src/runtime/engine.cpp) — 会话 `TransportPartition` 环境继承与分区一致性检查
- [src/resource_network/necko_oneshot.py](file:///J:/workspace/ff-ruyijs-feature/src/resource_network/necko_oneshot.py) — 加密前 `resolve_proxy_for_url`、`transport_proxies` 与 `transport_verify`
- [tools/build.py](file:///J:/workspace/ff-ruyijs-feature/tools/build.py) — 部署 `oneshot.py` 并清理旧 `oneshot.*.pyc` 缓存
- [ci/proxy_url_routing_check.py](file:///J:/workspace/ff-ruyijs-feature/ci/proxy_url_routing_check.py) — 多隧道 HTTPS 分流端到端真实流量验证
