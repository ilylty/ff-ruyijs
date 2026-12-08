# 真实 recaptcha S 传播链：已抓到源头到 charAt（2026-11-25）

## 关键进展

realm 修正 + Proxy 下标拦截后，真实页传播链活了：

```
root (worker B串 5062)
  → JSON.parse → ["B..5039", "x", id]
  → get[0] → B串 5039        ← S 的密文容器
  → slice → 5038
  → charAt × 5038           ← recaptcha 逐字符解码器
  → 断在 charAt 重组处
```

C++ sink 收到 5046 条：root=1, propagate=5045（charAt 5038）。

## 已验证的事实

1. **S 的源头不是 reload 响应，是 worker message**
   - reload body 2840 字符，是配置
   - worker message B 串 5062 字符，parse 后 `arr[0]` = 5039 字符 B 串，这才是 S 容器
   - 修正 root 注入点到 `addEventListener('message')` 后，传播链启动

2. **跨 realm 已解决**：hook 装进 anchor iframe realm，message hook 在同 realm 编译

3. **直接下标访问是断链点**：JSON.parse 返回的数组用 Proxy 包装后，`arr[0]` 被捕获，传播从 1 个事件跳到 5045 个

4. **当前断链点**：`charAt` 逐字符处理 5038 次，单字符无法匹配 S/F 候选。重组若用 `Array.push` + `arr[j]` 或 `fromCharCode`，当前 hook 未覆盖数组写入和非 parse 数组的 Proxy。

## 下一步（要打通到 sf_hit）

1. hook `Array.prototype.push` / `unshift`，让数组元素带 tag
2. Proxy 化 push 进的数组，捕获 `arr[j]` 读取
3. 或 hook `String.fromCharCode`（已有 rawwrap，但 merge 只看参数，字符来自 charAt 需数组写入传播）
4. 控制 sink 量：charAt 5038 条过多，可只记录关键 op（get/slice/join/fromCharCode/candidate），charAt 用计数压缩

## 产物
- `J:/workspace/reCAPTCHAv3/taint_recaptcha_realm.py`
- `J:/workspace/reCAPTCHAv3/rt_taint_recaptcha_realm/taint.log`（5046 行）
- 事件分布：charAt 5038, get[1] 2, get[2] 2, JSON.parse 1, get[0] 1, slice 1
