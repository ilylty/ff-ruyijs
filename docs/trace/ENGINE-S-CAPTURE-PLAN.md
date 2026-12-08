# S 追查结论（2026-11-25）

## 已排除的观测面

1. **worker message**（C++ MessagePort hook）：11 条 B/F 全部解出配置/信号层 JSON，唯一长 B 是 3748 内层二进制信号，**不是 token S**
2. **jscall**：只记录 JS function 参数 head 200；native builtin（JSON.parse）不记录；Event 只输出 `#Event`
3. **opcode compact trace**（`values+long`，435710 行 / 158MB，2500 步跑完无崩溃）：
   - 抓到 worker message 原文（2751 字符 `["BeIOXUWs...`）出现在栈上
   - 抓到 2052 配置 JSON、18398 页面 HTML
   - **len 2900-3700 的字符串 0 个** → S（3536）从未出现在 interpreter 栈
4. **fromCharCode dump**（builtin/String.cpp native 返回处，len>500）：无输出 → S 不是一次性 fromCharCode 产出（逐字符拼接）

## S 的真实存在形式

已知（CDP 断点）：
- S 来自 `k.i(k.S)` async generator yield
- `g[23](10,1,1023,S,key)` 是 S 进入解密的点
- S 是 closure/heap 变量，不是 interpreter 栈 value

## 确定捕获方案（下一步）

在 jscall `EnterCall` 的 `ValuesEnabled()` 块里，对 **string 参数 len>1000 写完整 body**：
- g[23] 是 JS function，调用会被 EnterCall 记录
- `args[3]` = S（3536 字符），`args[4]` = key
- 当前只 head 200，扩展为 full dump 即可拿到 S

实现位置：`firefox/js/src/vm/StandaloneTrace.cpp` 约 1530 行 `ValuesEnabled()` 块。
需要 no-GC 读 string（复用 `AppendSlotLight` 的模式），写到 `RUYIJS_STRING_DUMP` 指定文件。

## 白盒已确认的配对

真实 S/F 配对（release/data/fullpair-dump-*.json）：
- S 3536/3508 字符，F 13 字符（x+12）
- `tokenFromPair(S,F)` 100% 复现 token

缺的就是**同一 run 的 S 完整捕获**——jscall full dump 可直接给。

## 产物
- `rt_engine_propagation/opcode.log`（435710 行 compact）
- `rt_s_dump/`（无输出，证明 fromCharCode 非一次性产出）
- `builtin/String.cpp`（DumpLargeFromCharCode，保留无害）
