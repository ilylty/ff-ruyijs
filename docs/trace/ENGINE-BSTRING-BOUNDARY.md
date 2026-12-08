# 引擎层传播链：B串不在 opcode 栈，需 jscall/native 边界（2026-11-25）

## 完成的引擎层改动

`StandaloneTrace.cpp` / `TraceConfig.cpp`：

1. `stackMode 4` = `values+locals`：stack + unaliased locals
2. `stackMode 5` = `values+long`（compact）：只输出 len>=100 的 string / init>=100 的 array
3. `AppendSlotLight`：no-GC reader，string 用 latin1/twoByte 直接读，object 只输出 `{t:obj,len,init,strs:[长string元素]}`，**不调 JS API**，修了 `[WinError 109]` 崩溃
4. `#undef GetProp` 避开 Windows 宏污染 `JSOp::GetProp`
5. 重编译 + 增量重链成功（dist/js.exe 16:42）

## 实测结果（compact 模式，稳定无崩溃）

```
opcode lines 307595  bad 0  size 102884082  (103MB)
```

抓到的长字符串：
| len | head | 判断 |
|---|---|---|
| 2052 | `{"ev":[null,...` | worker 配置 JSON |
| 18398 | `Skip to content...` | 页面 HTML |
| 5000 | `Skip to content...` | DOM 文本 |
| 585 / 531 | `[E, ,, k, h, p, 6, /, _, n, y,` | 字符数组 toString（类型判断） |
| 84 × N | `????...` (two-byte) | r[] 寄存器数组元素 |

**没有 B 串（5039）、没有 S、没有 F、没有 0cAF**。

## 关键结论：B串不在 interpreter 可见位置

逐层排除：
1. operand stack：compact 模式保留所有 len>=100 string，无 B 串
2. unaliased locals：mode 4 全程 `has locals 0`
3. dense array string 元素：最长 531 字符（字符数组 toString），无 5039
4. aliased locals（closure）：理论上可能，但 B 串若在 `GetAliasedVar` 读取会 push 到栈，compact 仍应看到

最可能：**B串在 message handler 里只作为 native 调用参数存在**（`JSON.parse(ev.data)`，`ev.data` 是 native event 参数），不进入 JS interpreter 栈。这是 opcode trace 的观测盲区。

## 下一步（明确方向）

引擎层要继续，必须换观测面：

1. **jscall channel**（native call boundary）
   - `StandaloneTrace.cpp::EnterCall` 已有 `AppendValueSummary(cx, &record, args[i], ValueDepth())` 记录调用参数
   - 配置 `RUYIJS_*` heavy jscall，抓 `JSON.parse` / `String.prototype.charAt` / `atob` 的参数和返回值
   - B串作为 `JSON.parse` 参数会在这里出现

2. **C++ MessagePort 层 hook**
   - 在 ruyijs runtime 的 MessagePort postMessage / event dispatch 处打点
   - 直接拿 `ev.data` 字符串，这是 S 的最早引擎层观测点

3. opcode trace 作为辅助（已可用），用于追 jscall 之后 JS 层派生

## 产物
- `J:/workspace/reCAPTCHAv3/engine_propagation_v3.py`
- `J:/workspace/reCAPTCHAv3/rt_engine_propagation/opcode.log`（307595 行 compact）
- C++：`StandaloneTrace.cpp`（AppendSlotLight / mode4/5）、`TraceConfig.cpp`（values+locals / values+long）
