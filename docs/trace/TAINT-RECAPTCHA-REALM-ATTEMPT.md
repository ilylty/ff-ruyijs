# 真实 recaptcha + realm 修正 hook 尝试（2026-11-25）

## 做法
- 用 realm 模拟验证过的精简 taint hook
- 主 frame 轮询所有 iframe，对新增 realm 用 `iframe.contentWindow.eval(HOOKS + XHRHOOK)`
- XHR hook 在 iframe realm 内 hook `/api2/reload` 响应，loadend 时调 `window.__taintCtl.root(body, {rootId:'reload:real'})`
- sink 走 `parent.__traceCtl.traceRecord('taint', json)`

## 结果
```
inject UNDEFINED
clicked
injected realms 1..4（含 anchor iframe: https://www.google.com/recaptcha/api2/anchor?...）
drained 1 total 1 Counter({'root': 1}) at i=30
advance err at i=210 [WinError 109] 管道已结束（引擎崩溃）
C++ sink taint.log: 0 行
main token: 空
```

## 进展
- hook 成功注入 anchor iframe realm（realm 修正在真实页生效）
- XHR hook 命中 `/api2/reload`，产生了 **root 事件**（drained 1 root）
- 这是之前做不到的：真实页 reload body 进入 taint 系统

## 未解决
1. **无 propagate 事件**：root 注入后，真实派生链没经过被包装的方法
   - 精简 hook 包装了 slice/split/concat/charAt/at/join/JSON.parse/Uint8Array.slice/ArrayBuffer.slice
   - 没包装 `atob` / `TextDecoder.decode` / `Array.from` / `map` 等
   - 真实 recaptcha 的 body → S 链可能走 `atob` + 字符数组索引
2. **长跑崩溃**：advance 到 i=210（~52s 虚拟时间）引擎崩，无法完整 drain
3. **C++ sink 0 行**：跨 realm `parent.__traceCtl.traceRecord` 调用可能失败，或 root 事件在崩溃前没 flush

## 下一步
- 补 `atob` / `TextDecoder.decode` / `Array.from` hook
- 缩短业务窗口：从 root 注入后只 advance 30~50 步就 drain，不等崩溃
- 或改用 CDP 版（真实 Chromium 稳定性更好），用 Fetch.getResponseBody 拿 body，在正确 realm eval 注入

## 产物
- `J:/workspace/reCAPTCHAv3/taint_recaptcha_realm.py`
- anchor realm 确认：`api2/anchor?...k=6LcHaCst...`
