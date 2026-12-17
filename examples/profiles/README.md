# Capability Profiles、懒加载与站点裁剪（含实验性 `off` / `cobalt`）

演示 `ff-ruyijs` 在单一二进制下动态切换 WebIDL 能力域激活策略与 C++ 资源拦截规则：

```bash
python -m ruyijs.examples profiles
python -m ruyijs.examples profiles --output profiles.json
```

## 演示内容

1. **`lazy` 零物化枚举与按需激活**：在 `Engine(profile="lazy")` 会话中读取 `Object.keys(window)` 与 `Reflect.ownKeys(window)`，确认 18 个懒加载域均保持未物化；随后访问 `AudioContext` 与 `getContext("webgl")`，只有 `audio` 和 `webgl` 被按需激活。
2. **`[Experimental]` `off` 裁剪与 `cobalt` 资源拦截**：
   - 使用 `export_site_profile(..., mode="off")` 导出最小站点配置并验证回放。
   - 使用 `profile="cobalt"` 配合 `block_resources`、`block_urls` 与 `allow_urls` 验证 C++ 层跳过 `.css` 与匹配拦截规则的脚本，只放行白名单脚本。

> **实验性功能提示**：将能力域设为 `"off"`（含 `"balanced"`、`"cobalt"` 预设以及 `export_site_profile(..., mode="off")`）会从 `window` 中移除对应外围 WebIDL 接口，与标准浏览器表面积不再完全一致。建议仅在对完整流程实测通过后用于高并发轻量采集；强反爬站点请使用 `"lazy"` 或 `"full"`。
