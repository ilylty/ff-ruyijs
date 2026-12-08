# taint reload 简单接线尝试记录（2026-11-25）

## 目标
把 reload 响应体作为 taint root 注入，跑完整传播链到 sf_hit。

## 尝试路径与结果

### 路径 1：JS XHR hook（`taint_reload_simple.py`）
- 页面内 hook `XMLHttpRequest.open/send`，loadend 时取 `responseText` 调 `__taintCtl.root`
- 结果：引擎崩溃（BrokenPipeError / Timed out）
- 原因：XHR hook 本身在 ruyijs 点击路径不稳定，原有的 `ruyijs_reload_cipher.py` 用同样模式也崩

### 路径 2：net_log/get_resource（`taint_reload_simple2.py` / `taint_full.py`）
- 不 hook XHR，Python 从 `ctx.net_log()` 找 reload URL，`ctx.get_resource()` 拿 body，eval 注入 root
- 结果：
  - `inject True` 说明注入成功
  - 点击后 `state` 全空，说明 hooks 所在的 window 被导航/iframe 切换替换
  - net_log 未捕获到 `/api2/reload` body
- 原因：recaptcha 点击创建 anchor iframe，注入的 realm 与执行 realm 不一致

## 过程中定位的回归（已修复）

```
现象：RUYIJS_TRACE_ARGS 暴露 bridge 后，点击 captcha 按钮 → advance Timed out / 引擎崩溃
二分：无 trace args → 正常；只 bridge → 崩
根因：DefineRuyijsObject 注册的 traceRecord 原生函数，recaptcha 枚举 window 时触发崩溃
修复：StandaloneTrace.cpp 不注册 traceRecord（保留源码，注释说明）
验证：bridge + 点击 → done OK
js.exe：12:40 重链版已含修复
```

## 当前状态

- taint sink 基础设施可用（smoke 验证 root/candidate/sf_hit）
- 完整 reload → sf_hit 链路**未跑通**
- 阻塞点：
  1. 注入 realm 与 recaptcha 执行 realm 不一致
  2. ruyijs 的 net_log 未拿到 reload body
  3. JS XHR hook 在 ruyijs 点击路径崩溃

## 下一步

- 用 CDP 层（`cdp-fetch-reload.cjs`）抓真实 reload body，不受 ruyijs realm 问题影响
- 在 correct realm（anchor iframe）注入 hooks，或 hook `Worker`/iframe 创建
- 或者回到引擎层：在 http_trace.cpp 记录 reload 响应时直接调 C++ taint root（不经过 JS bridge）
