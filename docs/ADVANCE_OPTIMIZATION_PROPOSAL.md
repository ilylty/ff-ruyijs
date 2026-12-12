# 提案评估：修改 `Advance()` 能否优化 Turnstile 流程

**结论：不建议改。** 经实测，单次 `advance(6000)` 与分片 `advance(500)×12` 效果相同，
单次反而略快。此前"单次 advance 不 pump 上游响应"的判断是探针误判——失败 sample 的
`net_log` 只有 1 条（主文档请求本身失败），属于网络抖动，与 advance 分片无关。

本文档给出代码路径分析、实测证据、以及对高级模型的审批要点。

---

## 1. `Advance()` 的代码路径

`src/execution_scheduling/driver.cpp::Realm::Advance(ms, step, maxTasks)`：

```cpp
const double target = s.model.Clock().now + ms;
while (true) {
  s.SyncClock();
  if (executed < maxTasks && s.RunExternal()) { ++executed; continue; }  // (A)
  auto now = s.model.Inspect();
  if (executed >= maxTasks) { ... break; }
  if (!frameBatch) {
    if (!now.has_next || now.next > target) {
      if (s.AwaitExternal(target, step)) continue;                       // (B)
      if (now.now < target) s.WaitUntil(target, step);                   // (C)
      break;
    }
    ...
  }
  TaskSnapshot task;
  if (!s.model.Claim(&task, frameBatch)) break;
  s.Invoke(task); ++executed;
}
```

关键分支：

- **(A) `RunExternal()`**：每轮循环开头先跑一个已就绪的外部完成（HTTP 响应、图片解码等）。
- **(B) `AwaitExternal(target, step)`**：system clock 下调用 `WaitUntil(target, step)`，
  然后 `ExternalReady(0)`。只要有外部完成就绪就返回 true，循环回到 (A) 继续 pump。
- **(C) `WaitUntil(target, step)`**（`src/execution_scheduling/clock.cpp`）：

```cpp
while (model.Clock().now < time) {
  double duration = std::min({time - model.Clock().now, step, 50.0});
  if (ExternalPending()) {
    if (ExternalReady(uint32_t(std::ceil(duration)))) { SyncClock(); return; }
  } else {
    std::this_thread::sleep_for(duration);
  }
  SyncClock();
}
```

外部完成源来自 `src/runtime/runtime.cpp:394` 绑定的 `AsyncHttp`：

```cpp
scheduling->SetExternalWork({
  [](void* h){ return ((AsyncHttp*)h)->Pending(); },     // pending
  [](void* h, uint32_t ms){ return ((AsyncHttp*)h)->Wait(ms); },  // wait
  [](void* h){ return ((AsyncHttp*)h)->Run(); },         // run
  asyncHttp.get()});
```

`AsyncHttp::Wait(ms)` 是条件变量 `inbox_->ready.wait_for(...)`（`async_http.cpp:6`），
有响应入队立即唤醒。

### 代码层面的推论

单次 `advance(6000)` 时：

1. 循环 (A) 每轮 pump 一个就绪响应；
2. 无响应时进入 (B)，`WaitUntil(6000, step)` 内部每 `min(step,50ms)` 检查一次
   `ExternalReady(duration)`；
3. CF 响应到达 → `Wait()` 唤醒 → `WaitUntil` return → `AwaitExternal` 返回 true →
   回到 (A) pump 响应 → JS 回调执行 → 继续循环。

**这条路径不依赖 advance 被拆成多次调用。** 单次大 advance 内部已经包含"等待外部 + pump"的完整循环。

---

## 2. 实测证据

### 2.1 单次 vs 分片，同一脚本、同一指纹、同样 init_script

最小页面（`load_page` 只放一个 `cf-turnstile` div + `api.js`），
`tls=128` + nvidia 指纹，唯一变量是 advance 调用方式：

| 方式 | run | checkbox | token | net 条数 | 总耗时 |
| --- | --- | --- | --- | --- | --- |
| 单次 `advance(6000)` | 1 | `106×42@9,12` | 709 | 10 | **8.9 s** |
| 单次 `advance(6000)` | 2 | `106×42@9,12` | 709 | 10 | **9.0 s** |
| 分片 `advance(500)×12` | 1 | `None` | 0 | **1** | 21.4 s |
| 分片 `advance(500)×12` | 2 | `106×42@9,12` | 709 | 10 | 11.3 s |

分片 run1 失败时 `net_log` 只有 1 条——主文档请求本身 `status=0`，后续 `api.js` 都没加载。
这是代理/网络抖动，与 advance 分片无关。单次 advance 两次都成功，且更快。

### 2.2 `advance()` 返回值对照

```
单次 advance(6000):
  {"now_ms":7201.5, "pending":7, "next_due_ms":7189.85,
   "executed":233, "exhausted":false}

分片 advance(500)×12，第 1 次:
  {"now_ms":1692.6, "pending":6, ... "executed":34}
分片最后一次:
  {"now_ms":8659.8, "pending":7, ... "executed":34}
```

两次都执行了大量任务（233 vs 12×34），都 pump 了 9-10 条网络请求。
单次 advance 的任务数并不少，没有"任务被跳过"的迹象。

### 2.3 `advance()` 的墙钟成本与步长严格成正比

```
advance(50)   → 0.062 s
advance(100)  → 0.109 s
advance(250)  → 0.263 s
advance(500)  → 0.512 s
advance(1000) → 1.009 s
```

说明 system clock 下 `WaitUntil` 真的按墙钟等待，且没有额外开销。
拆成 12 次 500ms 与 1 次 6000ms 的墙钟成本相同（约 6 秒）。

---

## 3. 真正的耗时构成

端到端分段实测（最小页面 + `block_urls` 挡埋点 + 单次 advance）：

| 阶段 | 秒 | 性质 |
| --- | --- | --- |
| `load_page` | 1.4 | 主文档 + 资源 |
| 等 checkbox（Verify 网络往返） | 4.9–7.2 | **上游往返，占大头** |
| 点击 | 0.2 | 本地 |
| 点击 → token | 1.5–1.7 | 上游往返 |
| 页内 JS `fetch()` 提交 | 1.1–2.2 | 上游往返 |
| **总计** | **9.5–13.5** | |

`Advance()` 不在关键路径的瓶颈上。它的墙钟成本等于它必须等待的网络时间，
改循环结构不会让 CF 的响应更快到达。

### 已验证有效的优化（与 Advance 无关）

- 最小页面替代 demo 页（`load_page`）：省 demo 自身的 CSS/JS
- 页内 JS `fetch()` 提交：省 Python HTTP 往返
- `block_urls=["*cloudflareinsights*","*beacon.min.js*"]`：省一次必然失败的请求等待
- 动态算 checkbox 偏移，不写死 `-220`

---

## 4. 若仍要改 `Advance()`，可能的改动与风险

仅列出供评估，不建议采用：

### 方案 A：system clock 下把 `step` 上限从 50ms 提高

`clock.cpp::WaitUntil` 里 `duration = min(..., step, 50.0)`。提高 50ms 上限可减少
`ExternalReady()` 轮询次数，但：
- 外部响应到达的唤醒由条件变量负责，50ms 轮询不是延迟来源；
- 提高上限只会降低响应检测精度，可能让定时器回调延后执行。

### 方案 B：在 `AwaitExternal` 里不用 `WaitUntil(target)` 而是等 `now.next`

逻辑更紧密，但：
- `WaitUntil(target, step)` 已在外 completes 时立即返回，没有多等；
- 改动会影响所有站点的定时器语义，回归面大。

### 方案 C：把 `maxTasks` 默认提高

默认已是 100000，本场景 `executed=233`，远未触及上限。无收益。

### 风险总结

`Advance()` 是执行调度的核心，改动会影响：定时器精度、微任务检查点、帧批处理、
XHR/fetch 完成顺序、所有 CI（frame_profile / cross_origin_window / hit_test 等）。
本场景没有证据表明它有问题，改动的收益为零、风险很高。

---

## 5. 审批要点

请高级模型评估：

1. **代码路径判断是否正确**：`Advance()` 单次大调用的循环（A/B/C）是否已经
   完整覆盖"等待外部响应 + pump"？是否还有我没看到的路径会导致单次 advance 漏 pump？

2. **实测结论是否可接受**：单次 `advance(6000)` 2/2 成功且更快，
   分片失败 sample 的 `net=1` 是否足以判定为网络抖动而非 advance 缺陷？

3. **是否有其他优化方向**：在不动 `Advance()` 的前提下，
   还有哪些 ruyijs 侧改动能缩短 Verify 阶段的 4.9–7.2 秒？
   如果这 4.9–7.2 秒完全由上游往返决定，是否应判定为"已到下限"？

---

## 6. 相关文件

- `src/execution_scheduling/driver.cpp` — `Advance()` / `Drain()` / `AwaitExternal()`
- `src/execution_scheduling/clock.cpp:76` — `WaitUntil()`
- `src/execution_scheduling/state.h:110-112` — `ExternalWork` / `ExternalReady`
- `src/runtime/runtime.cpp:394` — `AsyncHttp` 外部完成绑定
- `src/resource_network/async_http.cpp:6` — `AsyncHttp::Wait()`
- 探针：`probe_timing_fine.py`、`probe_timing_fast.py`、`probe_minimal_e2e.py`
  （均在 `J:/workspace/ruyijs_pro_blackbox_diff/`）
