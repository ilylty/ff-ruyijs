# 传播 trace 本地服务验证通过（2026-11-25）

## 目标

本地 HTTP 服务 + 自造派生逻辑，验证传播 trace 能否从 reload body 自动找出 S/F，不预先告诉它 S/F 生成规则。

## 构造

- reload body：`PREFIX||S_A:<S前半>||MID||S_B:<S后半>||F:[逐字符数组]||END`
- 页面派生链：`split('||') → at → slice → concat` 得 S；`at → slice → JSON.parse → at → concat` 得 F
- 这些操作全部走被 hook 的方法，trace 不知道派生规则

## 结果（taint_min_test.py）

```
status DONE_3536
Slen 3536
F x87c8l6tr2un3
direct 0cAFcWeA6_QIn8ABLaORTK8anvBsZrJdgYscV7fV
state {"events":42,"stopped":true,"roots":["reload:min"]}
events Counter({'propagate': 37, 'candidate': 3, 'root': 1, 'sf_hit': 1})
```

传播路径（日志节选）：
```
root → split → at → slice → candidate(S 半段)
              → at → slice → concat → candidate(S 完整)
              → at → slice → JSON.parse → at → concat → candidate(F)
              → sf_hit (tokenFromPair 验证通过)
```

S/F 由 trace 通过 lineage 跟随 + 模式匹配 + tokenFromPair 验证自动找出，`stopped:true` 说明自动停止生效。

## 过程中修复的设计缺陷

**递归崩溃**：`brief()` 里 `v.slice(0,60)`、`hashString()` 里 `.slice(-8)`、`deriveKey()` 和 `tokenFromPair()` 里 `seed.slice()` / `S.slice(1)` —— 这些在 hook 安装后会调用被包装的 `String.prototype.slice`，造成无限递归（`too much recursion`）。

修复：hook 安装前保存 `RAW_SLICE = String.prototype.slice`，内部工具函数全部改用 `RAW_SLICE.call(...)`。精简测试版和完整版 `taint_hooks.js` 都已修。

**验证**：修复前 `ERR: too much recursion`，修复后 `DONE_3536` + sf_hit。

## 产物

- `J:/workspace/reCAPTCHAv3/taint_min_test.py`（精简 hook 本地服务测试，通过）
- `J:/workspace/reCAPTCHAv3/rt_taint_min/events.json`（42 条事件）
- `J:/workspace/ff-ruyijs-feature/src/runtime/taint_hooks.js`（完整版，已修递归）

## 边界

- 这是自造派生逻辑的受控验证，不是真实 recaptcha 页
- 真实页的 blocker 仍在：注入 realm 与执行 realm 不一致、net_log 无 reload body
- C++ taint sink 与 JS hook 双写已在 smoke 中验证
