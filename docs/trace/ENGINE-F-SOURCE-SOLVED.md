# 引擎层 MessagePort hook：F 来源彻底确认（2026-11-25）

## jscall 结论：走不通

`RUYIJS_DOM_TRACE` jscall（1.48GB / 165 万行）只记录 JS function 调用参数，native builtin（JSON.parse）走 CF trace，Event 参数只输出 `#Event`。抓不到 B 串。改走 C++ MessagePort hook。

## C++ hook（成功）

`src/runtime/message_trace.h` + `src/web_messaging/delivery.cpp` 在 `FireMessage` 前读 `JS::HandleValue`，no-GC latin1 直读，写 `{source,port,len,h}` + `port-full` 完整 body。

`dist/js.exe` 重编重链后实测：

```
message records 30, full 11
```

11 条 worker message 全部解析成 `["B<密文>","<mark>","<12字符key>"]`：

| len | mark | key | 解密后 JSON head |
|---|---|---|---|
| 3562 | C | t5aoci3lbfrt | `{"i":[],"S":"[\"conf\",null,\"6LcHaCst...` |
| 1378 ×5 | o | ... | `{"S":["try again",...` 错误文案 |
| 300181 | t | osyg962b46v | `{"Kf":[186,29],"GY":[235],...` 大配置 |
| 2575 | x | w1x2bm3lf50s | `{"ND":"03AFcWeA6E2y...` hidden token |
| **5062** | **b** | **ciqo67t4q0sp** | `{"C":0,"S":487,"i":354,"B":"BDAAYA...` |
| 2766 | x | vvdvb3darkpz | `{"ev":[null,...` |

## 关键突破：F 熵源彻底定位

用 `F = mark + key`（如 `bciqo67t4q0sp`）调 `tokenFromPair(B, F)`，**11/11 全部解密出合法明文 JSON**。

这证明：
- **F 不是随机熵，是 worker 协议自带**：F = msg[1](mark) + msg[2](12字符key)
- 之前追踪的 F 前缀 `x`/`o`/`b` 就是 mark 位
- `len 5062` 解密出嵌套容器 `B`(3748 字符)，可能是最终 token 的上游

## 与之前结论的关系

之前"F 来自非主线程熵、siteKey→token 不可纯算"的结论需要修正：
- F 本身可从上一次 worker message 拿到（mark+key 明文传输）
- 但初始 B 容器仍来自服务端，且 mark+key 与 B 绑定
- `siteKey → token` 边界不变（缺服务端 B）

## 产物
- `J:/workspace/reCAPTCHAv3/rt_message/message.log`（30 条，含 11 条 full）
- `J:/workspace/reCAPTCHAv3/rt_message/s_root.json`、`all_root.json`
- C++：`message_trace.h`、`web_messaging/delivery.cpp`、`worker_mode.cpp`、`browsing_context.cpp`、`window_message_ports.cpp`
- 报告：`ENGINE-JSCALL-AND-MESSAGE-HOOK.md`（本文件后段更新）
