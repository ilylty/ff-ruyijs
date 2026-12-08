# Taint Trace v1 实现与验证（2026-11-25）

## 已实现

### C++ 侧（firefox 子模块，新建提交）
- `TraceConfig.h/.cpp`：新增 `TraceKind::Taint` channel
- `StandaloneTrace.cpp`：新增 `__ruyijs__.traceRecord(kind, json)`，仅接受 `taint`，写入 taint channel sink

### 宿主侧
- `src/runtime/taint_hooks.js`：JS lineage 传播 hooks（v1）

### 设计
- `docs/trace/TAINT-TRACE-DESIGN.md`：架构、边界、验收标准

## JS hooks 功能

- `root(value, meta)`：注册 taint root
- 包装字符串/二进制 API：
  - `String.prototype.slice/substr/substring/split/concat/charAt/toUpperCase/toLowerCase`
  - `Array.prototype.join`
  - `Uint8Array.slice/subarray`、`ArrayBuffer.slice`
  - `atob`、`String.fromCharCode`、`JSON.parse`
- primitive string 用 content-keyed side table 记录 lineage
- `checkCandidate`：S/F 模式匹配 + tokenFromPair 验证
- 命中后自动 `trace('stop')` + `trace('flush')`

## 构建

- firefox 子模块提交：`9bd69b1e22`（trace engine hooks）
- superproject 提交：`e815426`（submodule pointer）
- donor 编译：`js_static.lib` 生成成功，dll link `__std_max_element_d_` 是已知预期错误
- runtime 增量重编 + relink：`dist/js.exe` 更新到 11:51 版本

## 验证（taint_smoke.py）

```
inject True
check {"state":{"installed":true,"stopped":true,"roots":["smoke"],"candidates":1,"seq":3}}
taint log lines 6
sf_hit present True
```

日志内容：
- `root` 事件 ✓
- `candidate` S 事件 ✓
- `sf_hit` 事件，含完整 token ✓
- `stopped: true`，自动停止 ✓

产物：`J:/workspace/reCAPTCHAv3/rt_taint_smoke/taint.log`

## 已知限制

1. 日志存在双换行空行（traceRecord 加了 `\n`，emitRaw 也加）。源码已修，但当前 js.exe 未重链该修复；不影响功能。
2. v1 没有完整 worker 边界传播；跨 worker 的 lineage 需要后续补 Worker/postMessage hook。
3. 真实传播链尚未跑通：smoke 用已知 S/F 对验证 sink + 判定，未验证从 reload body 自动传播到 S/F 的完整链。
4. 全量字符串 hook 对业务有性能影响；v1 仅研究环境。

## 下一步

- 补 reload 响应捕获 hook（fetch/XHR/CDP root 注入）
- 补 Worker/postMessage/MessageChannel 跨线程传播
- 跑真实页面，验证从 reload body 到 sf_hit 的完整 lineage
- 修双换行并重链
