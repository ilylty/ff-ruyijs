# 弹性 trace 使用文档

弹性 trace 指运行时通过 JS bridge 或 `RUYIJS_TRACE_ARGS` 开启、关闭、分段、配置 trace，不需要重新编译引擎，也不改 JIT 策略。

## 设计约束

- 输出路径只做 sink，不兼任 enable
- instrumentation fast path 不读 `getenv`、不开文件、不调 JS API
- JS bridge 名称由 trace args 指定，默认不暴露页面对象
- stop / flush action 必须带 `channel`
- trace 永不改 JIT tier

## 配置入口：`RUYIJS_TRACE_ARGS`

进程启动前设置，值是**一个 JSON 对象或对象数组**。在 `RunSession` 开始时解析一次，之后 instrumentation 点不再读环境变量。

```python
import os, json

os.environ["RUYIJS_TRACE_ARGS"] = json.dumps([
    {"action": "bridge", "name": "__traceCtl"},
    {"action": "start", "channel": "opcode",
     "file": "J:/workspace/out/opcode.log", "limit": 1000000},
])
```

### action

| action | 作用 | 必填字段 |
|---|---|---|
| `bridge` | 设置页面 bridge 名称；`name` 为空则不暴露 | `name` |
| `start` / `configure` | 配置并打开 channel | `channel`；`start` 另需 `file` |
| `stop` | 关闭 channel | `channel` |
| `flush` | 把 FILE* 刷盘，不影响 enabled 状态 | `channel` |

`start` 与 `configure` 等价：都会重新 `configure`（重置 `seq` 计数）并 `start`。路径不变时复用已打开的 FILE\*，分段写入同一个日志。

### 通用字段

| 字段 | 类型 | 含义 |
|---|---|---|
| `channel` | string | `opcode` / `jscall` / `dom` / `network` / `vm` / `wasm` / `eval` / `console` / `descriptor` / `cf` |
| `file` | string | 输出路径；Windows 原生路径，不要用 MSYS `/j/...` |
| `limit` | number | 记录数硬上限；到顶后 channel 自动 disable（防止长跑开销） |
| `operands` | bool | 是否记录操作数（opcode channel 有效） |
| `stack` | string | `raw` 记录裸 raw bits；`decoded` 解码；缺省不记 |
| `slots` | number | stack 记录槽数，默认 4 |
| `filter` | object | `{"url":"包含串","pc":[lo,hi],"depth":[lo,hi]}` |
| `snapshotPcs` | array | VM program pc 列表，命中时 dump 寄存器（opcode channel） |
| `snapshotItems` | number | snapshot 中数组最多 dump 多少项，默认 20 |

`stack:"raw"` 与 `slots` 主要给 opcode channel 用；其它 channel 目前不输出 stack。

## JS bridge

`{"action":"bridge","name":"__traceCtl"}` 会把 helpers 对象以该名字挂到 page global。页面脚本可调用：

```js
window.__traceCtl.trace(action, configJsonString) -> boolean
```

- `action`：字符串，`start` / `configure` / `stop` / `flush`
- `configJsonString`：JSON 字符串；`{}` 会被忽略
- 返回 true 表示 action 被接受

### 示例 A：页面内三段 start / stop / flush

```html
<script>
function segA(){ var s=0; for(var i=0;i<10;i++) s+=i; return s; }
function segB(){ var s=0; for(var i=0;i<20;i++) s+=i; return s; }
function segC(){ var s=0; for(var i=0;i<30;i++) s+=i; return s; }

window.__r1 = segA();
window.__stop1  = __traceCtl.trace('stop',  '{"channel":"opcode"}');
window.__r2 = segB();
window.__start1 = __traceCtl.trace('start', '{"channel":"opcode","operands":true}');
window.__r3 = segC();
window.__flush1 = __traceCtl.trace('flush', '{"channel":"opcode"}');
</script>
```

对应 Python：

```python
import os, json
from pathlib import Path
from ruyijs import Context

OUT = Path("J:/workspace/opcode-trace-research/runs/elastic-trace")
OUT.mkdir(parents=True, exist_ok=True)
LOG = OUT / "opcode.log"
LOG.unlink(missing_ok=True)

os.environ["RUYIJS_TRACE_ARGS"] = json.dumps([
    {"action": "bridge", "name": "__traceCtl"},
    {"action": "start", "channel": "opcode", "file": LOG.as_posix(),
     "operands": True, "limit": 1000000},
])

HTML = """<!doctype html><body>...上面的 script...</body>"""

with Context(shell=None, timeout=60) as c:
    c.load_page("https://example.invalid/elastic", HTML)
    print("r", c.eval("window.__r1 + window.__r2 + window.__r3", to_py=True))
    print("actions", c.eval(
        "JSON.stringify([__stop1,__start1,__flush1])", to_py=True))

lines = LOG.read_text("utf-8", errors="replace").splitlines()
seqs = [json.loads(x)["seq"] for x in lines if x.strip()]
print("lines", len(lines), "seq resets",
      [i for i in range(1, len(seqs)) if seqs[i] < seqs[i-1]])
```

要点：`start` 会重置 `seq`，日志里的 seq 回退就是分段边界。

### 示例 B：业务命中后再开 trace（推荐）

常用于页面很大但只关心一小段业务。用 `JSON.stringify` hook 命中请求体，再 start；Python 检测到业务完成后 stop + flush。

```python
import os, json
from pathlib import Path
from ruyijs import Context

ROOT = Path("J:/workspace/opcode-trace-research")
OUT = ROOT / "runs" / "business-stop"
OUT.mkdir(parents=True, exist_ok=True)
LOG = OUT / "opcode.log"
LOG.unlink(missing_ok=True)

os.environ["RUYIJS_TRACE_ARGS"] = json.dumps([
    {"action": "bridge", "name": "__traceCtl"},
])

HOOK = r"""
<script>
(function () {
  var h = window.__HOOK__ = {started:false, stopped:false, err:null};
  var orig = JSON.stringify;
  JSON.stringify = function (v) {
    var out = orig.apply(this, arguments);
    if (!h.started && typeof out === "string" &&
        out.indexOf('"comm"') >= 0 && out.indexOf('"req_') >= 0 && out.length > 500) {
      h.started = true;
      window.__traceCtl.trace('start', JSON.stringify({
        channel:'opcode', file:'__LOG__', limit:500000,
        filter:{url:'vendor.chunk'}, stack:'raw', slots:4
      }));
    }
    return out;
  };
  window.__stopTrace = function () {
    if (!h.stopped) {
      h.stopped = true;
      window.__traceCtl.trace('stop',  '{"channel":"opcode"}');
      window.__traceCtl.trace('flush', '{"channel":"opcode"}');
    }
  };
})();
</script>
""".replace("__LOG__", LOG.as_posix())

html = (ROOT / "qq-home-real.html").read_text("utf-8")
html = html.replace("</head>", HOOK + "</head>", 1)

with Context(shell=None, proxy="http://127.0.0.1:7890", timeout=180) as c:
    c.configure_clock("system")
    c.load_page("https://y.qq.com/", html)
    for _ in range(60):
        c.advance(100, max_tasks=2000)
        signs = [x for x in c.net_log()
                 if isinstance(x, dict)
                 and "musics.fcg" in str(x.get("url", ""))
                 and "sign=" in str(x.get("url", ""))]
        if signs:
            # 业务完成信号：Python 检测 sign URL，立刻让页面 stop
            c.eval("window.__stopTrace()")
            break
```

## 常见问题

- **`limit` 会不会让 hook 继续空跑？** 不会。到顶时 channel 自动 disable，所有 opcode hook 立即短路。
- **`flush` 会不会关闭 channel？** 不会。只 `fflush(FILE*)`。
- **stop 后想继续采？** 再调 `start`，会重置 `seq`。路径不变则追加到同一文件。
- **bridge 名字能为空吗？** 能。`{"action":"bridge","name":""}` 不暴露页面对象，只能用 `RUYIJS_TRACE_ARGS` 预置的 action。
- **路径写法？** 用 Windows 原生路径 `J:/...`。MSYS `/j/...` 会被 Rust 当相对路径。

## 相关实现

- `firefox/js/src/vm/TraceConfig.h/.cpp`：配置、action、filter、sink
- `firefox/js/src/vm/StandaloneTrace.cpp`：`trace` bridge 函数
- `src/runtime/runtime.cpp`：`RUYIJS_TRACE_ARGS` 解析入口
- `src/runtime/page_helpers.cpp`：bridge 挂到 page global
