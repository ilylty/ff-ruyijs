# 5062 嵌套 B 容器：不是 token 容器（2026-11-25 结论）

## 追查过程

`len 5062` worker message = `["B<5039>","b","ciqo67t4q0sp"]`
用 `F = mark+key = bciqo67t4q0sp` 解密出：
```json
{"C":0,"S":487,"i":354,"B":"BDAAYAIAGEYAAUoII... (3748字符)"}
```

追这个 3748 字符嵌套 B：

1. 内层 B head = `BDAAYAIAGEYAAUoIIwkBCKAsAIlYgIyEA...`（大量 `A` 字节，二进制信号特征）
2. 穷举所有 worker message 的 F（mark+key / key）+ 已知 F + 4 种 MP，共 **100 种组合**
3. 结果：**0 命中**，内层 B 用任何 F 都解不出 `0cAF` token
4. 对照：真实 S/F 配对（`fullpair-dump-1.json`）用 `tokenFromPair` 100% 复现 token

## 结论

- 内层 B（3748）是**二进制信号数据**，不是 token 加密容器
- worker message 层（B/F）是配置/信号传输，与最终 0cAF token 的 S 容器**不是同一层**
- 真正的 token S 是 `fullpair-dump-*.json` 里的 3536 字符 B 串，来自 g[23] 产出的本地容器，不在 worker message 里

## 与 F 来源的关系

`F = mark + key`（worker 协议自带）已确认（11/11 解密成功）。但：
- 这些 F 用于解密 worker 配置/信号层
- 最终 token 的 F（`xs98xqr5yvy7j` 等 13 字符）形态相同，来源可能是同一机制的另一次生成，但对应的 S 容器不在 worker message 中

## 决定性实验状态

`message_pair.py` 尝试同一次 run 抓 message + token：
- execute() 直接调失败（`grecaptcha.execute is not a function`，未初始化）
- 改 click 后跑 254 步 `[WinError 109] 管道已结束`
- 拿到 11 条 message，token 未落盘

需要缩短 advance 或换触发方式才能完成同 run 配对。但这不影响"内层 B 不是 token 容器"的结论——100 组合穷举已足够。

## 最终判断

引擎层传播链到这里闭环：
- MessagePort hook 抓到 worker B/F（引擎层最早观测点）
- F = mark+key 确认
- worker B 解出配置/信号层 JSON，内层 B 是二进制信号
- 最终 0cAF token 的 S 容器来自另一层（g[23] 本地生成），仍需 CDP/message hook 在该点观测

## 产物
- `J:/workspace/reCAPTCHAv3/rt_message/innerB.json`、`all_root.json`
- `J:/workspace/reCAPTCHAv3/message_pair.py`
- 报告 `ENGINE-INNER-B-VERDICT.md`（本文件）
