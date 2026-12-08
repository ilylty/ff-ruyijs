# trace 文档

本目录记录 ruyijs 引擎 trace 的使用方式。trace 通过 `RUYIJS_TRACE_ARGS` 配置，可运行时开关，不依赖重编，也不改 JIT 策略。

## 文档

- [ELASTIC-TRACE.md](ELASTIC-TRACE.md) — 弹性 trace：action、配置字段、JS bridge、运行时 start/stop/flush，带示例。
- [OPCODE-TRACE.md](OPCODE-TRACE.md) — opcode trace：记录格式、PBL、VM 指令与 operand、snapshot、独立还原 key，带示例。

## 快速开始

进程启动前设置环境变量：

```python
import os, json
os.environ["RUYIJS_TRACE_ARGS"] = json.dumps([
    {"action": "start", "channel": "opcode",
     "file": "J:/workspace/out/opcode.log", "limit": 500000},
])
```

要在页面里动态控制，先暴露 bridge：

```python
os.environ["RUYIJS_TRACE_ARGS"] = json.dumps([
    {"action": "bridge", "name": "__traceCtl"},
])
```

页面脚本调用：

```js
__traceCtl.trace('start', '{"channel":"opcode","limit":500000}');
__traceCtl.trace('stop',  '{"channel":"opcode"}');
__traceCtl.trace('flush', '{"channel":"opcode"}');
```

需要覆盖 JIT 热点时再开 PBL，见 [OPCODE-TRACE.md](OPCODE-TRACE.md)。

## 约定

- 路径用 Windows 原生格式 `J:/...`，不用 MSYS `/j/...`
- `limit` 到顶后 channel 自动 disable
- trace 永不改 JIT tier；PBL 是独立构建选项，靠 `JIT_OPTION_*` 运行时开启
