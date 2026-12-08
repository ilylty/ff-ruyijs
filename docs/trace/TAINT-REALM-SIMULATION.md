# 注入 realm 问题模拟（2026-11-25）

## 目标
在本地 HTTP 服务里复现真实 recaptcha 的"主 frame 注入 hook，派生在 iframe 跑"问题，确认根因。

## 构造
- 主 frame：装 taint hooks，含 iframe
- iframe：fetch `/api2/reload`，从 body 派生 S/F
- 对比：
  - A：只主 frame 装 hook
  - B：主 frame + `w.eval(HOOKS)` 装进 iframe

## 结果

### 初版 B（hook 装进 iframe，但回调在主 frame 创建）
```
iframe Slen 3536 ✓ F ✓ direct 0cAF ✓
iframe events: root=1（无 propagate）
C++ sink: root only
```
hook 装上了（`String.prototype.split.__w=True`），但传播断。

### 修正版 B（hook 和回调都在 iframe realm 编译）
```
iframe events: root → split → at → slice → candidate(S) → ... → candidate(F) → sf_hit
C++ sink: propagate=35, root=10, candidate=3, sf_hit=1
iframe direct: 0cAFcWeA6_QIn8...
```

## 根因

**跨 realm 字符串身份**：

- `settag(v, tag)` 用 primitive string 作 Map key
- 主 frame 创建的函数/字符串传给 iframe，跨 realm 后字符串 identity 改变
- iframe 内 `body.split()` 的 `this` 与 root 时存入 Map 的 key 不是同一个 identity → `tag()` 查不到 → 传播断
- 把回调整体 `iframe.contentWindow.eval(...)` 在 iframe realm 编译后，字符串 identity 一致 → 传播恢复

## 对真实 recaptcha 的指导

要打通真实页：

1. hook 必须装到 **anchor iframe realm**：`iframe.contentWindow.eval(HOOKS)`
2. reload body 的 `root()` 在 iframe realm 内调用
3. 派生逻辑本来就在 iframe realm，同 realm 后 lineage 能跟

之前失败做法：主 frame 注入 hook + Python `ctx.eval` 跨 realm 调 root → 全部断在字符串身份。

## 产物
- `J:/workspace/reCAPTCHAv3/taint_realm_test.py`
- `J:/workspace/reCAPTCHAv3/rt_taint_realm_B/taint.log`（含 propagate/sf_hit）
