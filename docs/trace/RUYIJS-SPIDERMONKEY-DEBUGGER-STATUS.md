# SpiderMonkey Debugger 接入 ruyijs — 已完成

早期结论（Debugger 附加成功但 hook 不触发、`findScripts=0`）已被推翻：
- `findScripts=0` 是安装瞬间的正常值（脚本尚未加载），不是 realm 不兼容。
- 真正根因是**导航会新建 page global**，Debugger 只加在初始 page 上。

修复与实测见 `J:/workspace/reCAPTCHAv3/RUYIJS-SPIDERMONKEY-DEBUGGER-SOLVED.md`。

结果：真实 recaptcha 页 ruyijs 内部断点读到 recaptcha__en.js:823:393 的 `F/S`，`tokenFromPair` 复算与浏览器 token MATCH true。
