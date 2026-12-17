# TLS 前按 URL 分流代理与自定义 CA（`proxy_rules` / `ca_bundle`）

演示如何通过 `proxy_rules` 在 TLS 握手前按明文 URL 将同源 HTTPS 请求路由到不同隧道或直连出口，并结合 `ca_bundle` 验证自签发测试证书：

```bash
python -m ruyijs.examples proxy-routing
python -m ruyijs.examples proxy-routing --direct --output proxy_routing.json
```

## 演示内容

1. 在本地启动 TLS 1.3 HTTPS 服务（自建临时 CA）以及 3 条隧道（SOCKS5 `Tunnel-A`、HTTP CONNECT `Tunnel-B` 与未命中兜底 `Tunnel-Fallback`）。
2. 在同一 `https://127.0.0.1:<port>` 源站上发出 4 路 `fetch()`：
   - `/tunnel-a/data` 命中通配符 `"*/tunnel-a/*"` → 经 SOCKS5 隧道出站；
   - `/tunnel-b/data` 命中子串 `"/tunnel-b/"` → 经 HTTP CONNECT 隧道出站；
   - `/direct/data` 命中 `"*/direct/*"` → 强制 `"direct"` 绕过 fallback 代理；
   - `/fallback/data` → 回退到 `proxy=`（或 `--direct` 时直连）。
3. 对比 HTTPS 服务端实际记录的对端 TCP 端口与各隧道出站端口，完成 1:1 物理链路验证。
