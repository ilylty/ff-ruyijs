# Taint Trace 设计（v1，lineage propagation）

## 目标

追踪 reload 响应体进入页面后，哪些 JS 操作读取、变换、传递了这些数据，最终在派生值满足 reCAPTCHA `S/F` 时停止并输出完整传播链。

目标链：

```text
reload 响应 body
  → 注册为 taint root
  → hook 字符串 / ArrayBuffer / structuredClone / postMessage
  → 派生对象继承 lineage
  → S/F 判定：tokenFromPair(S,F) 产出 0cAF
  → stop + flush taint channel
```

## 范围

v1 采用 **JS API hook + C++ TraceConfig sink**：

- C++ 侧：
  - 新增 `TraceKind::Taint`
  - 通过现有 bridge/config 启停
  - 接收已格式化的 JSON 记录并写入 taint 日志文件
- JS 侧：
  - 在页面 realm 注入 taint hook
  - root 注入由 reload 响应 hook 调用 bridge
  - 包装常见字符串/ArrayBuffer/JSON/worker 消息 API
  - 对派生值做 lineage 标记

v1 **不做**：
- 修改 SpiderMonkey `Value` 表示
- 解释器/PBL 栈值自动打 tag
- 对任意属性赋值做全量 shadow memory taint

这些属于 v2 精确 value taint，成本和风险高。

## 数据模型

```js
lineage = {
  rootId: "reload:<requestId>",
  rootUrl: "...",
  tags: [rootId],
  stage: "root|slice|decode|concat|split|json|postmessage|worker|sf",
  meta: {...}
}
```

每个被 hook 的 API：
1. 读取输入值的 `lineage`
2. 若任一输入 tainted，调用 `record()`
3. 给输出值附加 lineage（弱映射 / Symbol 属性）
4. 返回原结果

## 根注入

reload 响应捕获点在 JS 侧：

- hook `fetch`/`XMLHttpRequest` 或在 CDP 层 `Fetch.getResponseBody` 后 bridge 调 `taintRoot`
- root 数据可以是完整 body 字符串或 ArrayBuffer

bridge API：

```js
window.__traceCtl.taint({
  action: "root",
  rootId: "reload:123",
  url: "...",
  value: body
})
```

C++ 侧只记录 root 事件，不持有 JS 值。

## 传播 hook 清单

### 字符串
- `String.prototype.slice/substr/substring`
- `String.prototype.charAt/charCodeAt/codePointAt`
- `String.prototype.split`
- `Array.prototype.join`
- `String.prototype.concat`
- `String.fromCharCode/fromCodePoint`
- `decodeURIComponent`
- `atob`
- `TextDecoder.prototype.decode`
- `JSON.parse/stringify`

### 二进制
- `ArrayBuffer.prototype.slice`
- `Uint8Array` / `Int8Array` / `DataView` 构造与 `subarray/slice/map/filter`
- `new TextEncoder().encode`

### 跨线程
- `Worker` / `postMessage`
- `MessagePort.postMessage`
- `MessageChannel`
- `structuredClone`

### 判定
- 每当字符串派生值变化时，快速检测：
  - `/^B[A-Za-z0-9_-]{1000,}$/`
  - `/^x[a-z0-9]{12}$/`
- 找到候选后，用白盒算法验证 `tokenFromPair(S,F).token` 是否以 `0cAF` 开头
- 命中后记录 `sf` 事件，调用：
  ```js
  __traceCtl.trace('stop', '{"channel":"taint"}')
  __traceCtl.trace('flush', '{"channel":"taint"}')
  ```

## S/F 验证算法（JS 侧内联）

复用 release 的 `tokenFromPair`：
- base64url decode `S.slice(1)`
- N19 派生 12 字节 key
- XOR
- UTF-8 decode
- 检查 `"response":"0cAF...`

这是强判定，避免 `x[a-z0-9]{12}` 误报。

## 事件格式

```json
{"channel":"taint","seq":0,"event":"root","rootId":"reload:123","url":"...","valueLen":12345}
{"channel":"taint","seq":1,"event":"propagate","op":"String.prototype.slice","rootId":"reload:123","inputLen":12345,"outputLen":3508,"script":"recaptcha__zh_cn.js","line":811,"column":354,"stack":"..."}
{"channel":"taint","seq":2,"event":"candidate","kind":"S","rootId":"reload:123","valueLen":3536,"hash":"..."}
{"channel":"taint","seq":3,"event":"candidate","kind":"F","rootId":"reload:123","value":"x..."}
{"channel":"taint","seq":4,"event":"sf_hit","rootId":"reload:123","token":"0cAF...","opChain":["slice","decode","concat",...]}
```

## stop/flush

- `stop` 必须带 `channel:"taint"`，不影响其它 channel
- `flush` 必须带 `channel:"taint"`
- `limit` 到达自动禁用 taint channel

## 风险与缓解

1. **性能**：hook 所有字符串 API 会拖慢页面。缓解：只在 root 注入后启用传播 hook，且只追踪带 lineage 的值。
2. **递归**：hook 内调用原函数不能再次触发自己。缓解：保存原始函数，hook 内部直接调原函数。
3. **跨 realm**：worker 需要独立注入相同 hook。缓解：Worker 构造时 hook blob URL 或 script 文本，注入 bootstrap。
4. **误报**：短 key 模式太宽。缓解：必须 S + F 配对验证 token。
5. **业务影响**：hook 改变 `Function.prototype.toString` 可能被检测。缓解：v1 仅研究环境使用，不声称无检测副作用。

## 验收标准

1. 无 taint：页面 token 正常生成
2. 开启 taint + root 注入：页面 token 仍正常生成
3. root 注入后能记录 propagate 事件
4. 命中 S/F 时自动 stop/flush，日志里存在 `sf_hit`
5. `sf_hit` 中的 token 与页面 `grecaptcha.execute` token 一致
6. 其它 channel（opcode/network）不受影响

## 文件规划

- `firefox/js/src/vm/TraceConfig.h/.cpp`：加 `Taint` channel
- `firefox/js/src/vm/StandaloneTrace.cpp`：加 `traceTaintRecord`
- 宿主侧注入脚本：`src/runtime/taint_hooks.js`（新）
- C++ 绑定：`src/runtime/runtime.cpp` 暴露 bridge 所需调用
- 文档：`docs/trace/TAINT-TRACE.md`
