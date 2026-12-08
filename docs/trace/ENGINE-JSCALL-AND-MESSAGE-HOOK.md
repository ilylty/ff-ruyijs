# 引擎层 jscall / MessagePort hook 结果（2026-11-25）

## jscall channel（走不通）

`RUYIJS_DOM_TRACE` + `JSCALL_VALUES=1` + depth=2 实测：
- 1,659,667 行 / 1.48GB
- 全是 `jscall_frame` / `jscall`，callee 多为 `get nodeType` / `call` / `IsObject` 等 DOM 噪声
- **没有 `JSON.parse` 的 B串参数**：jscall 只记录 JS function 调用，native builtin（JSON.parse）走 `EmitBuiltinAccess`（CF trace），其 record 没有参数字段
- Event object 参数只输出 `#Event`，不展开 `.data`

结论：jscall 不是抓 B 串的正确观测面。

## C++ MessagePort hook（打通）

新增 `src/runtime/message_trace.h`，在三个投递点调用 `Trace()`：
- `src/web_messaging/delivery.cpp` → `port-deliver`（真正生效的点）
- `src/runtime/worker_mode.cpp` → `worker-remote`
- `src/runtime/browsing_context.cpp` → `worker-shared`
- `src/runtime/window_message_ports.cpp` → `window-message`

`Trace()` 在 `FireMessage` **之前**读 `JS::HandleValue`，no-GC latin1/twoByte 直读，输出 `{source,port,len,h}` 到 `RUYIJS_MESSAGE_TRACE` 指定文件。

## 实测结果（引擎层最早观测点）

```
message records 19
sources: port-deliver × 19
```

按长度：
| len | head |
|---|---|
| 299479 | `["BeCJZNCvZOnp4MzPz...` |
| 5062 | `["Be6exBbYwvr1lwkw2...` |
| 3567 | `["Be0ebBYhb7pMUkSc6...` |
| 2818 | `["Be3-b...` |
| 2575 / 1378 ×4 / 1110 / ... | |

**5062 那条与 JS taint hook 抓到的 S root 长度完全一致**。这是 S 在引擎层的最早观测点——C++ `FireMessage` 投递前，JS 尚未消费。

## 待修

`message_trace.h` 里新增的 full body dump（`len >= 1000` 写完整字符串）尚未产出：
- 改 header 后 `web_messaging/delivery.o` 缓存未失效，已强制重编，仍未写 full
- 需要进一步核查 build.py 的 header 依赖缓存 / 独立硬编码路径诊断
- head+len 已足够定位 S root，full body 用于离线对齐 opcode trace

## 产物
- `J:/workspace/ff-ruyijs-feature/src/runtime/message_trace.h`
- `J:/workspace/ff-ruyijs-feature/src/web_messaging/delivery.cpp`
- `J:/workspace/ff-ruyijs-feature/src/runtime/worker_mode.cpp`
- `J:/workspace/ff-ruyijs-feature/src/runtime/browsing_context.cpp`
- `J:/workspace/ff-ruyijs-feature/src/runtime/window_message_ports.cpp`
- `J:/workspace/reCAPTCHAv3/message_trace.py`
- `J:/workspace/reCAPTCHAv3/rt_message/message.log`
