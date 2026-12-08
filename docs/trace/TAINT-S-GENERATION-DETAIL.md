# 真实 recaptcha S 传播链详细（2026-11-25）

## worker 消息结构（从传播链还原）

```
root: worker message 5062 字符
  → JSON.parse → 数组[3]
      [0] = B串 5039 字符，head "BegDyIDvDZHH..."
      [1] = "b"  (1 字符标记)
      [2] = "299b8y7yvkfo"  (12 字符 payload)
```

传播事件：
```
seq1 JSON.parse    → array[3]
seq2 get[0]        → B串 5039
seq3 get[1]        → "b"
seq4 get[2]        → "299b8y7yvkfo"  ← key payload
seq5 slice         → B串去前缀 5038
seq6 charAt        → 逐字符
seq7 get[2]        → 再次取 key payload
```

`charAt`/`charCodeAt` 共 5122 次（压缩记录，未全部 sink）。

## S 的生成路径（已定位到断点）

```
worker B串(5039)
  → slice(1) → 5038 字符
  → charAt / charCodeAt ×5122   ← 自定义 base64/字节解码器逐字符扫描
  → ??? (重组)
  → S(3536 字符，以 B 开头)
```

断点在 `???`：charAt 产生的单字符/字节如何重组成 S，当前 hook 没捕到。

可能路径：
1. `arr[i] = byte` 直接索引赋值 → JS hook 无法拦截（需要 Proxy 或引擎级 taint）
2. `String.fromCharCode` 聚合 → 已 rawwrap，但 merge 只看参数；若字节来自索引赋值则不携带 tag
3. `Uint8Array.set` / `DataView` → 未 hook
4. `TextDecoder.decode` → 已 rawwrap，但输入字节无 tag

## 已确认的两个 key payload

worker msg[2] = `299b8y7yvkfo`（12 字符）
已知 F 形态 = `x/o/...` + 12 字符（如 `x87c8l6tr2un3`）

传播链显示这两者来自同一次 worker message 的不同下标，但 F 的 `x` 前缀来源仍需继续追踪。

## 下一步

要继续看 S 怎么生成，需要：
1. hook `String.fromCharCode` 并把参数（charAt 返回的字符/charCodeAt 返回的数字）关联 tag
2. Proxy 化 charAt 后创建的数组，捕获 `arr[i]=v`
3. 或回到引擎级：用 opcode trace + stack values 看 charAt 之后的 opcode（slot 级数据流），不受 JS hook 覆盖限制

## 产物
- `J:/workspace/reCAPTCHAv3/rt_taint_recaptcha_realm/taint.log`（压缩版 8 行）
- `J:/workspace/reCAPTCHAv3/taint_recaptcha_realm.py`
