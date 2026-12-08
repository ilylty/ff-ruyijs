# 引擎层传播链：当前状态（2026-11-25）

## 用户要求
不做 JS hook，做引擎层传播链——在 opcode 执行点读真实 `JS::Value`，跟 S 的生成。

## 已完成
1. `EmitOpcodeRecord` 的 `stack:'values'` 能输出真实解释器栈值（已验证 30030 行，全 `recaptcha__en.js`，tier=interp）
2. 触发器：worker message (5062) 到达后 Python 主 frame 调 `__traceCtl.trace('start', {...filter:{url:'recaptcha'}, stack:'values'})`，成功 start
3. 新增 `stack:'values+locals'` 模式，在 record 里输出 `frame->unaliasedLocal(i)` 的 string 值（head+len）
4. 重新编译 StandaloneTrace.cpp + TraceConfig.cpp + runtime.cpp，增量重链成功，dist/js.exe 更新到 16:09

## 关键发现
- 30030 行 opcode log 中，`stack` 有 19846 个 str 值，但**没有长字符串**（B串/S 以 `"` 开头的 >1000 字符一个都没有）
- S/B 不在 interpreter operand stack 上
- `locals` 全空：`has locals 0` —— S/B 不在 `unaliasedLocal` 的 string slot
- `values+locals` 版本（调用 `JS_EncodeStringToUTF8` 遍历 locals）会让引擎崩溃（`[WinError 109] 管道已结束`，816 行后）

## 崩溃根因判断
`EmitOpcodeRecord` 在每个 opcode 点对 nfixed 个 local 调 `JS_EncodeStringToUTF8`（JS API），在 interpreter 重入上下文不安全。PBL 代码里已有注释说明 hidden cx 不能安全跑 JS API。需要：
- 减少调用频率（只在 GetProp/GetElem/Call opcode dump locals）
- 或用 no-GC API 只读 string 长度/head，避免完整 UTF8 编码

## 下一步
1. 限制 locals dump 到关键 opcode（GetProp/GetElem/Call/SetElem），每行最多 4 个 local
2. 用 `JSString::length()` + 有限的 latin1 字符读取，不调 `JS_EncodeStringToUTF8`
3. 或者回到 JS hook 确认 S 在哪个 scope，然后用引擎层 `eval`/`checkpoint` 在对应 frame 读（但用户要求纯引擎层）

## 产物
- `J:/workspace/reCAPTCHAv3/engine_propagation_v3.py`
- `J:/workspace/reCAPTCHAv3/rt_engine_propagation/opcode.log`（30k 行版本已被 816 行崩溃版本覆盖）
- C++ 改动：`StandaloneTrace.cpp`（locals dump）、`TraceConfig.cpp`（values+locals 模式）
