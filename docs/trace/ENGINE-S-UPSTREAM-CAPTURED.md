# S 上游全部捕获（引擎 jscall full dump，2026-11-25）

## jscall full dump hook（成功）

`StandaloneTrace.cpp::EnterCall` 加 `DumpLongCallArgs`：
- env `RUYIJS_STRING_DUMP` 激活（static 缓存 getenv）
- 对 string 参数 len>=1000 用 no-GC linear 读全量写 body
- `RUYIJS_DOM_TRACE` 激活 EnterCall

重编 donor + 增量重链成功。实测：

```
string dumps 1237, size 7.7MB
```

## 关键发现：S 的所有上游 B 串都是 SubstringKernel 参数

`callee="SubstringKernel"`（String.prototype.substring 内核）的 idx=0 参数就是 worker message 的 B 串。抓到 7 条，与 message 一一对应：

| B len | mark | key | F=mark+key | 解密 JSON head |
|---|---|---|---|---|
| 5039 | b | 50a1fe52juq6 | `b50a1fe52juq6` | `{"C":0,"S":487,"i":546,"B":"BDAAYA...` |
| 3544 | C | cm29gwd2sw2c | `Ccm29gwd2sw2c` | `{"i":[],"S":"[\"conf\",null,\"6LcHaCst...` |
| 299060 | t | uvw5wkhmbla3 | `tuvw5wkhmbla3` | `{"Kf":[5,247,223,153,9],...` |
| 2555 | x | o9hrjry69u7v | `xo9hrjry69u7v` | `{"ND":"03AFcWeA4aav...` (hidden token) |
| 2764 | x | ki76nbc58bs4 | `xki76nbc58bs4` | `{"ev":[null,...` |
| 1355 | o | thapf0f19m72 | `othapf0f19m72` | `{"S":["try again",...` |
| 1087 | a | ki76nbc58bs4 | `aki76nbc58bs4` | `{"S":"[\"conf\",null,...` |

**7/7 全部用 F=mark+key 解出合法明文 JSON**。F 来源二次确认。

## S 结论

- 直接 token 命中 0：worker 层 B 都不是 token 容器（与上次结论一致）
- 真实 token 的 S（3536）不在这批 B（5039/3544/2555/...）里
- `SubstringKernel` 是 S 上游的加工点：recaptcha 用 substring 从配置串切出片段，本地组合后经 g[23] 生成最终 token S

## 引擎层观测总结（完整链路）

```
C++ MessagePort hook  → worker B/F（最早观测点）
   ↓ jscall full dump → SubstringKernel 参数（B串在 JS 层的加工点）
   ↓ opcode compact   → 配置 JSON 在栈上流转（2052/18398/2751）
   → 本地组合 → g[23] → token S（3536）→ tokenFromPair(S,F) → 0cAF
```

最终 S 是本地组合产物，引擎层已抓到它全部输入材料（7 对 B/F + 配置 JSON）。

## 产物
- `J:/workspace/reCAPTCHAv3/rt_s_dump/strings.jsonl`（1237 条 full dump）
- `J:/workspace/reCAPTCHAv3/rt_s_dump/pairs.json`（7 对 B/F）
- `StandaloneTrace.cpp::DumpLongCallArgs`
- 报告 `ENGINE-S-UPSTREAM-CAPTURED.md`（本文件）
