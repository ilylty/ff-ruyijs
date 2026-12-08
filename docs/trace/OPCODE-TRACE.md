# opcode trace 使用文档

opcode trace 记录引擎执行 JavaScript 时的逐 opcode 序列。它有两个 tier：

- `interp`：C++ interpreter 的 `ADVANCE_AND_DISPATCH`
- `pbl`：Portable Baseline Interpreter 的 `ADVANCE_AND_DISPATCH`

PBL 需要构建期开启 `--enable-portable-baseline-interp`，运行时用 JIT_OPTION 打开。它覆盖被 JIT 优化掉的 JSVMP 热点。

## 记录格式

普通 opcode 记录：

```json
{"seq":0,"type":"opcode","tier":"pbl","pc":523,"op":"JumpTarget",
 "url":"https://y.qq.com/ryqq/js/vendor.chunk....js",
 "script_id":"240995b94290","stack_depth":4,
 "stack":["ffff2724ae35c070","240995b94290","26d3d8e2a27","26d520652a0"],
 "operands":{"local":5}}
```

| 字段 | 含义 |
|---|---|
| `seq` | channel 内序号，`start` 后从 0 重新计数 |
| `tier` | `interp` / `pbl` / `jit` |
| `pc` | JS bytecode 偏移 |
| `op` | opcode 名 |
| `url` | script 来源 URL |
| `script_id` | script 指针十六进制字符串，区分共享 URL 的不同函数 |
| `operands` | 解码后的操作数（需 `operands:true`） |
| `stack` | raw bits 字符串数组（需 `stack:"raw"`） |

snapshot 记录（命中 `snapshotPcs` 时）：

```json
{"type":"snapshot","vm_pc":39488,"nfixed":10,
 "locals":[{"i":0},{"i":1,"arr":2},{"i":3,"arr":17},{"i":5,"int":39487}],
 "found":true,
 "regs":[{"t":"object","ctor":"Object"},
         {"t":"array","len":11,"items":["undefined",null,3432918353,...]},
         {"t":"Uint8Array","byteLength":2136,"hex":"7b22636f6d6d22..."}]}
```

## 基本用法

```python
import os, json
from pathlib import Path
from ruyijs import Context

LOG = Path("J:/workspace/out/opcode.log")
LOG.parent.mkdir(parents=True, exist_ok=True)
LOG.unlink(missing_ok=True)

# 必须先清掉所有 RUYIJS_ / MOZ_ / JIT_OPTION，避免旧环境干扰
for k in list(os.environ):
    if k.startswith("RUYIJS_") or k.startswith("MOZ_") or k.startswith("JIT_OPTION"):
        os.environ.pop(k, None)

os.environ["RUYIJS_TRACE_ARGS"] = json.dumps([
    {"action": "start", "channel": "opcode", "file": LOG.as_posix(),
     "operands": True, "stack": "raw", "slots": 4, "limit": 500000},
])

with Context(shell=None, timeout=90) as c:
    c.eval("(function(){var s=0;for(var i=0;i<1000;i++)s+=i;return s})()", to_py=True)

print("lines", sum(1 for _ in LOG.open(encoding="utf-8", errors="replace")))
```

## PBL（覆盖 JIT 热点）

普通 interp trace 看不到被 Ion/Baseline 编译的 JSVMP 主体。PBL 用 C++ dispatch，能把 opcode 暴露出来。

构建期：`ci/firefox/windows/mozconfig.js` 加 `ac_add_options --enable-portable-baseline-interp`。
重编 donor 后 runtime 重链（注意 donor 改 cpp 时 runtime.cpp 也要动一行触发重链）。

运行时：

```python
os.environ["JIT_OPTION_portableBaselineInterpreter"] = "true"
os.environ["JIT_OPTION_portableBaselineInterpreterWarmUpThreshold"] = "0"
```

注意：`RUYIJS_TRACE_ARGS` 和 `JIT_OPTION_*` 都是进程启动前设置；trace 本身永不改 JIT tier。

### PBL 特殊点

- PBL 在 auxiliary stack + 隐藏 cx 下运行，atom 解码会跳过，只记 pc/op/script_id
- PBL 栈向下增长，raw stack 读 `sp[0..slots-1]`
- 只记标量操作数；object 序列化为 `[object]`，防止 JS API 在 hook 内执行 JS 导致栈溢出
- 达到 `limit` 后 channel 自动 disable，避免长跑开销

### 示例：真实页 sign，命中请求体后开 trace，业务完成后 stop

```python
import os, json
from pathlib import Path
from ruyijs import Context

ROOT = Path("J:/workspace/opcode-trace-research")
OUT = ROOT / "runs" / "pbl-sign-stop"
OUT.mkdir(parents=True, exist_ok=True)
LOG = OUT / "opcode.log"
LOG.unlink(missing_ok=True)

for k in list(os.environ):
    if k.startswith("RUYIJS_") or k.startswith("MOZ_") or k.startswith("JIT_OPTION"):
        os.environ.pop(k, None)

os.environ["JIT_OPTION_portableBaselineInterpreter"] = "true"
os.environ["JIT_OPTION_portableBaselineInterpreterWarmUpThreshold"] = "0"
os.environ["RUYIJS_TRACE_ARGS"] = json.dumps([
    {"action": "bridge", "name": "__traceCtl"},
])

HOOK = r"""
<script>
(function () {
  var h = window.__HOOK__ = {started:false, stopped:false};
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
            c.eval("window.__stopTrace()")
            break
```

实测：500000 行 / 135MB / 10628 条 TableSwitch / bad_json 0 / 约 20s。

## VM 指令与 operand

JSVMP dispatch 形态：

```
GetElem      stack=[g, r数组]   ← r 是 program 数组
TableSwitch  stack=[opcode]    ← opcode 是 r[g] 的值
```

hook 在 GetElem 缓存 `r数组 + g`，在 TableSwitch 读 `r[g+1..g+12]` 写到 `vm_operands`。

opcode trace 的 `TableSwitch` 记录里，`stack[0]` 是 JS Int32 raw bits，解码后是 VM opcode：

```python
def dec(raw):
    v = int(raw, 16)
    if (v >> 32) == 0xfff90000:
        return (v & 0xffffffff) - (1 << 32) if (v & 0xffffffff) >= (1 << 31) \
               else (v & 0xffffffff)
```

`fff9000000000022` → 34，`fff9000000000017` → 23。

## snapshot：dump VM 寄存器真实值

配置 `snapshotPcs`（VM program pc 列表）和 `snapshotItems`（数组 dump 项数）：

```python
SNAP_PCS = [39488, 39564, 39694, 39701, 39705, 39831, 39836,
            39962, 40009, 40036, 40091, 40103, 40139, 40166,
            40186, 40222, 40245, 40287, 40340, 40346, 40350, 40354]

os.environ["RUYIJS_TRACE_ARGS"] = json.dumps([
    {"action": "bridge", "name": "__traceCtl"},
])

# 页面内 start 时：
#   channel:'opcode', file:'...', limit:500000,
#   filter:{url:'vendor.chunk'}, stack:'raw', slots:4,
#   snapshotPcs:SNAP_PCS, snapshotItems:50000
```

`snapshotItems` 默认 20；完整 program dump 设 50000，可拿到 48157 words 的完整 program。

snapshot 只输出安全序列化的值：
- 标量：undefined/null/bool/int/number/string
- Array：长度 + 前 N 项（浅层，嵌套对象为 `[object]`）
- ArrayBuffer / typed array：`byteLength` + 最多 128 字节 hex
- object：只输出 class name

不调用会执行 JS 的 API，避免 PBL hook 递归。

### 示例：从 snapshot 的 program 独立还原 key

```js
// replay_keys_independent.cjs 的核心流程
// 1) 从 snapshot reg[6] 取完整 program（48157 words）
// 2) 用 acorn 解析 jsvmp.formatted.js 的 switch(r[++g])，数 81 个 case 的 r[++g] 次数
// 3) 动态长度规则解码：op 9/10/24/65 argc-1，op 14/19/21/32 +1，op 47 -1
// 4) len = reads + 1，从 program 切片取 operand
// 5) 重放 ARRAY/LOAD_CONST/SETIDX_COPY/SETIDX/MOV/NEW1
```

实测结果：

```
PBL program words: 48157
case reads from source: 81 ops
decoded instructions: 10157
final pc: 48157
aesKeyA/B、responseKeyA/B 四把 key 全部 MATCH
```

## 性能与限制

- opcode trace 重，PBL 每 opcode 都调 hook。一定要设 `limit` 或业务 stop
- URL filter 在记录构造前生效，能显著降低开销
- generator/async 不进 PBL，仍只有 interp 层
- `stack:"raw"` 输出裸 raw bits，离线解码，不在 hook 内调 JS API
- limit 到顶自动 disable；要继续采需重新 `start`

## 相关实现

- `firefox/js/src/vm/StandaloneTrace.cpp`：opcode 记录、operand 读取、snapshot
- `firefox/js/src/vm/TraceConfig.h/.cpp`：snapshotPcs / snapshotItems / filter / limit
- `firefox/js/src/vm/PortableBaselineInterpret.cpp`：PBL hook 点
- `firefox/js/src/vm/Stack.h`：PBL auxiliary stack 大小
- `tools/native.py`：Windows `/STACK` 设置
