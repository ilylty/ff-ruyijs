# Cloudflare Turnstile（交互复选框 + siteverify 端到端）

使用 `ruyijs`（SpiderMonkey + Necko）在无头环境下跑通 Cloudflare Turnstile 交互验证并提交到服务端 `siteverify`：

- 目标演示页：`https://clifford.io/demo/cloudflare-turnstile`
- 提交验证端点：`https://clifford.io/demo/cloudflare-turnstile-submit`
- Sitekey：`0x4AAAAAAAGlwMzq_9z6S9Mh`

```bash
python -m ruyijs.examples turnstile
python -m ruyijs.examples turnstile --proxy http://127.0.0.1:7890 --output turnstile.json
python -m ruyijs.examples turnstile --minimal --proxy http://127.0.0.1:7890
python -m ruyijs.examples turnstile --direct
```

## 关键机制

1. **`init_script()` 跨文档前置注入**：Turnstile widget 将其 `<iframe>` 与复选框挂载在 closed ShadowRoot 中。通过 `ctx.init_script(...)` 在每个文档首段脚本执行前记录 `Element.prototype.attachShadow` 返回的 ShadowRoot，无需修改页面或引擎源码即可跨同源/子帧测量复选框坐标。
2. **动态偏移可信点击**：从子帧内读取复选框边界框与宿主 `<iframe>` 几何位置，按 `offset_x = cx + cw // 2 - gw // 2`、`offset_y = cy + ch // 2 - gh // 2` 调用 `ctx.click(frame, offset_x=..., offset_y=...)` 将可信指针/鼠标事件精确投递到复选框中心。
3. **同会话页面内 `fetch()` 提交**：Turnstile 生成的 `cf-turnstile-response` 令牌为单次消费，读取后直接由页面内 `fetch()` 发起表单 `POST`（复用 Necko TLS 栈与出口代理）完成服务端校验，避免外部 HTTP 客户端重复或 TLS 握手差异导致的干扰。

## 注意事项

- `--minimal` 使用 `ctx.load_page()` 在 `https://clifford.io/demo/cloudflare-turnstile` 源下仅加载 Turnstile widget 与 `api.js`，可跳过演示页的无关静态资源。
- 请避免在短时间内对同一出口 IP 高频重复请求；若出口被 Cloudflare 临时降级，可通过 `--proxy` 切换出口或稍后重试。
