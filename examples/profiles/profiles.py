"""Capability Profiles 演示：full / lazy 零物化枚举、站点画像导出，以及 [Experimental] off / cobalt 裁剪与 C++ 资源拦截。

Usage:
  python profiles.py
  python profiles.py --output profiles.json
  python profiles.py --direct
  python profiles.py --help

说明：
  1. 在 "lazy" 档位下启动共享 Engine 会话：验证枚举 window 属性（Object.keys / Reflect.ownKeys）
     不触发 18 个懒加载域物化，保持完整 WebIDL 表面积。
  2. 按需访问 AudioContext 与 WebGLRenderingContext 后，仅对应的 "audio" 与 "webgl" 域被物化。
  3. [Experimental] 调用 export_site_profile(..., mode="off") 导出最小站点配置，并在 "cobalt"
     裁剪模式下演示 C++ 原生 block_resources / block_urls / allow_urls 过滤本地子资源请求。
     注意：将域设为 "off"（或使用 "balanced" / "cobalt"）会从 window 中移除未启用的外围 API，
     属于实验性裁剪能力，上线前需在完整业务流中验证，高对抗站点建议使用 "lazy" 或 "full"。
"""

import argparse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import sys
import tempfile
import threading

ROOT = Path(__file__).resolve().parents[2]
sys.dont_write_bytecode = True
if (ROOT / "dist" / ("js.exe" if os.name == "nt" else "js")).is_file() or os.environ.get("RUYIJS_SHELL"):
    sys.path.insert(0, str(ROOT / "python"))

try:
    from ruyijs import Context, Engine
except ImportError:
    print("ruyijs not installed. Run: pip install ruyijs", file=sys.stderr)
    sys.exit(1)

LAZY_PERIPHERAL = frozenset({
    "audio", "trusted_types", "webgl", "rtc", "indexeddb", "gpu",
    "permissions", "geolocation", "speech", "broadcast", "clipboard",
    "credentials", "locks", "wake_lock", "midi", "gamepad",
    "animation", "service_worker",
})


class _AssetServer(ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True

    def __init__(self):
        self.requests = []
        self.lock = threading.Lock()
        super().__init__(("127.0.0.1", 0), _AssetHandler)


class _AssetHandler(BaseHTTPRequestHandler):
    def log_message(self, format, *args):
        return

    def do_GET(self):
        with self.server.lock:
            self.server.requests.append(self.path)
        if self.path.endswith(".css"):
            body, ctype = b"body { color: #111; }", "text/css"
        elif self.path.startswith("/tracker.js"):
            body, ctype = b"window.__TRACKER_HITS = (window.__TRACKER_HITS || 0) + 1;", "application/javascript"
        else:
            body = (
                b"<!doctype html><html><head>"
                b"<link rel='stylesheet' href='/style.css'>"
                b"<script src='/tracker.js'></script>"
                b"<script src='/tracker.js?allow=1'></script>"
                b"</head><body><div id='app'>profiles-ok</div></body></html>"
            )
            ctype = "text/html; charset=utf-8"
        self.send_response(200)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def run_demo(args):
    report = {"passed": False, "experimentalNote": "mode='off' / 'cobalt' capability pruning is experimental"}
    proxy = None if args.direct else args.proxy

    with tempfile.TemporaryDirectory(prefix="ruyijs-profiles-") as tmp, _AssetServer() as server:
        srv_thread = threading.Thread(target=server.serve_forever, daemon=True)
        srv_thread.start()
        base_url = f"http://127.0.0.1:{server.server_address[1]}"
        profile_path = Path(tmp) / "site-profile.json"

        with Engine(prewarm=0, profile="lazy") as engine:
            # Step 1 & 2: Lazy enumeration parity + on-demand materialization
            with engine.context(proxy=proxy, timeout=30) as ctx:
                ctx.load_page(
                    "https://profiles.example.test/",
                    "<html><body><canvas id='c'></canvas></body></html>",
                )
                win_keys = ctx.eval("Object.keys(window).length")
                own_keys = ctx.eval("Reflect.ownKeys(window).length")
                before = ctx.capabilities_report()
                mat_before = set(before["materialized"]) & LAZY_PERIPHERAL

                audio_ok = ctx.eval("typeof new AudioContext().createOscillator === 'function'")
                webgl_ok = ctx.eval("!!document.getElementById('c').getContext('webgl')")
                after = ctx.capabilities_report()
                mat_after = sorted(set(after["materialized"]) & LAZY_PERIPHERAL)

                # Experimental: export minimal profile with untouched lazy domains turned "off"
                exported = ctx.export_site_profile(profile_path, mode="off")
                report["lazyPhase"] = {
                    "windowKeys": win_keys,
                    "ownKeys": own_keys,
                    "lazyMaterializedAfterEnumeration": sorted(mat_before),
                    "audioOk": bool(audio_ok),
                    "webglOk": bool(webgl_ok),
                    "lazyMaterializedAfterUse": mat_after,
                    "remainingUnmaterializedCount": len(after["unmaterialized_lazy"]),
                    "exportedOffProfileExperimental": exported,
                }

            # Step 3: [Experimental] Replay with "cobalt" preset + C++ resource/URL filtering
            server.requests.clear()
            with Context(
                profile="cobalt",
                block_resources=["stylesheet", "font", "media"],
                block_urls=["*/tracker.js*"],
                allow_urls=["*/tracker.js?allow=1*"],
                proxy=proxy,
                timeout=30,
            ) as ctx:
                ctx.navigate(f"{base_url}/")
                ctx.advance(1000)
                cobalt_caps = ctx.capabilities_report()
                dom_text = ctx.eval("document.getElementById('app').textContent")
                tracker_hits = ctx.eval("window.__TRACKER_HITS || 0")
                gpu_type = ctx.eval("typeof navigator.gpu")

            requested = sorted(set(server.requests))
            report["cobaltPhaseExperimental"] = {
                "profile": cobalt_caps["profile"],
                "skipPrototypeOrdering": bool(cobalt_caps["skip_prototype_ordering"]),
                "blockedResources": cobalt_caps["blocked_resources"],
                "domText": dom_text,
                "trackerHits": tracker_hits,
                "navigatorGpuType": gpu_type,
                "serverPathsSeen": requested,
            }

            # Step 4: Verify exported site-profile.json loads cleanly
            with Context(profile=profile_path, proxy=proxy, timeout=30) as ctx:
                replayed_audio = ctx.eval("typeof AudioContext")
                replayed_gpu = ctx.eval("typeof navigator.gpu")
                report["exportedReplayExperimental"] = {
                    "audioType": replayed_audio,
                    "navigatorGpuType": replayed_gpu,
                }

        server.shutdown()

    lazy = report["lazyPhase"]
    cobalt = report["cobaltPhaseExperimental"]
    replay = report["exportedReplayExperimental"]
    report["passed"] = bool(
        lazy["lazyMaterializedAfterEnumeration"] == []
        and lazy["audioOk"]
        and lazy["webglOk"]
        and lazy["lazyMaterializedAfterUse"] == ["audio", "webgl"]
        and cobalt["domText"] == "profiles-ok"
        and cobalt["trackerHits"] == 1
        and cobalt["navigatorGpuType"] == "undefined"
        and "/style.css" not in cobalt["serverPathsSeen"]
        and "/tracker.js" not in cobalt["serverPathsSeen"]
        and "/tracker.js?allow=1" in cobalt["serverPathsSeen"]
        and replay["audioType"] == "function"
        and replay["navigatorGpuType"] == "undefined"
    )
    return report


def main(argv=None):
    parser = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    parser.add_argument("--proxy", help="可选代理 URL（默认直连本地测试服务器）")
    parser.add_argument("--direct", action="store_true", help="不使用代理，直连本地测试服务器")
    parser.add_argument("--output", type=Path, help="把 JSON 结果同时写入此文件")
    args = parser.parse_args(argv)

    try:
        report = run_demo(args)
    except Exception as error:
        report = {"passed": False, "error": f"{type(error).__name__}: {error}"}

    text = json.dumps(report, ensure_ascii=False, indent=2)
    print(text)
    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(text, encoding="utf-8")
    return 0 if report.get("passed") else 1


if __name__ == "__main__":
    sys.exit(main())
