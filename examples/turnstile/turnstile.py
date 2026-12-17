"""Cloudflare Turnstile 交互质询与 siteverify 端到端示例（ruyijs + Necko）。

Usage:
  python turnstile.py
  python turnstile.py --proxy http://127.0.0.1:7890 --output turnstile.json
  python turnstile.py --minimal --proxy http://127.0.0.1:7890
  python turnstile.py --direct

流程：
  1. 通过 init_script() 在每个文档首段脚本前记录 Element.prototype.attachShadow 创建的
     closed ShadowRoot（用于定位 Turnstile 跨域子帧内的复选框坐标）
  2. 加载测试页（默认 navigate 完整页面；--minimal 通过 load_page 加载最小 HTML）
  3. 等待 Turnstile 子帧内的交互式复选框就绪，换算相对 iframe 中心的偏移后触发可信点击
  4. 轮询读出 cf-turnstile-response 单次令牌，并在页面内通过 fetch() POST 到 siteverify 接口
  5. 检查响应体是否返回 Passed Cloudflare Turnstile check 与 [success] => 1

注意：Turnstile 令牌为单次消费，同一次结果不可重复提交；出口 IP 与网络连通性会影响质询分支。
"""

import argparse
import json
import os
import socket
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.dont_write_bytecode = True
if (ROOT / "dist" / ("js.exe" if os.name == "nt" else "js")).is_file() or os.environ.get("RUYIJS_SHELL"):
    sys.path.insert(0, str(ROOT / "python"))

try:
    from ruyijs import Context, JSError
except ImportError:
    print("ruyijs not installed. Run: pip install ruyijs", file=sys.stderr)
    sys.exit(1)

DEFAULT_URL = "https://clifford.io/demo/cloudflare-turnstile"
DEFAULT_SUBMIT_URL = "https://clifford.io/demo/cloudflare-turnstile-submit"
DEFAULT_SITEKEY = "0x4AAAAAAAGlwMzq_9z6S9Mh"

MINIMAL_HTML = """<!doctype html><html><head><meta charset=utf-8><title>Turnstile</title></head>
<body>
<div class="cf-turnstile" data-sitekey="%s"></div>
<script src="https://challenges.cloudflare.com/turnstile/v0/api.js" async defer></script>
</body></html>"""

ARM_SHADOW_SCRIPT = r"""(() => {
  window.__RUYI_ROOTS = [];
  const origAttachShadow = Element.prototype.attachShadow;
  Element.prototype.attachShadow = function (init) {
    const root = origAttachShadow.call(this, init);
    if (root) window.__RUYI_ROOTS.push(root);
    return root;
  };
})();"""

FRAME_SELECTOR = """(() => {
  for (const r of (window.__RUYI_ROOTS || [])) {
    const f = r.querySelector('iframe');
    if (f) return f;
  }
  return null;
})()"""

READY_SCRIPT = """(() => {
  let fb = null;
  for (const r of (window.__RUYI_ROOTS || [])) {
    const x = r.querySelector('iframe');
    if (x) { fb = x; break; }
  }
  if (!fb) return JSON.stringify({ready: false});
  const childRoots = (fb.contentWindow && fb.contentWindow.__RUYI_ROOTS) || [];
  let cb = null;
  for (const r of childRoots) {
    const c = r.querySelector('input[type=checkbox]');
    if (c) {
      const b = c.getBoundingClientRect();
      if (b.width > 0) {
        cb = [Math.round(b.width), Math.round(b.height), Math.round(b.x), Math.round(b.y)];
        break;
      }
    }
  }
  const q = fb.getBoundingClientRect();
  return JSON.stringify({
    ready: !!cb,
    cb: cb,
    geo: [Math.round(q.x), Math.round(q.y), Math.round(q.width), Math.round(q.height)],
  });
})()"""

TOKEN_READ_SCRIPT = (
    '(document.querySelector(\'input[name="cf-turnstile-response"]\') || {}).value || ""'
)

SUBMIT_SCRIPT_TEMPLATE = """(async () => {{
  window.__TURNSTILE_RESULT = {{done: false}};
  const tok = (document.querySelector('input[name="cf-turnstile-response"]') || {{}}).value || '';
  const body = new URLSearchParams();
  body.append('field1', 'probe');
  body.append('cf-turnstile-response', tok);
  try {{
    const resp = await fetch({submit_url}, {{
      method: 'POST',
      headers: {{'Content-Type': 'application/x-www-form-urlencoded'}},
      body: body.toString(),
      credentials: 'omit',
    }});
    const text = await resp.text();
    const hostMatch = text.match(/\\[hostname\\]\\s*=>\\s*([^\\s<]+)/);
    const errMatch = text.match(/<li>([^<]+)<\\/li>/);
    window.__TURNSTILE_RESULT = {{
      done: true,
      status: resp.status,
      tokenLen: tok.length,
      success: text.includes('[success] => 1'),
      passed: text.includes('Passed Cloudflare Turnstile check'),
      hostname: hostMatch ? hostMatch[1] : '',
      error: errMatch ? errMatch[1] : '',
      snippet: text.slice(0, 300),
    }};
  }} catch (e) {{
    window.__TURNSTILE_RESULT = {{done: true, error: String(e)}};
  }}
  return 'submitted';
}})()"""

WEBGL_EXTENSIONS = [
    "ANGLE_instanced_arrays", "EXT_blend_minmax", "EXT_color_buffer_half_float",
    "EXT_float_blend", "EXT_frag_depth", "EXT_shader_texture_lod", "EXT_sRGB",
    "EXT_texture_compression_bptc", "EXT_texture_compression_rgtc",
    "EXT_texture_filter_anisotropic", "OES_element_index_uint",
    "OES_standard_derivatives", "OES_texture_float", "OES_texture_float_linear",
    "OES_texture_half_float", "OES_texture_half_float_linear",
    "OES_vertex_array_object", "WEBGL_color_buffer_float",
    "WEBGL_compressed_texture_s3tc", "WEBGL_compressed_texture_s3tc_srgb",
    "WEBGL_debug_renderer_info", "WEBGL_debug_shaders",
    "WEBGL_depth_texture", "WEBGL_draw_buffers", "WEBGL_lose_context",
]


def build_profile(tls):
    return {
        "navigator": {
            "userAgent": f"Mozilla/5.0 (Windows NT 10.0; Win64; x64; rv:{tls}.0) Gecko/20100101 Firefox/{tls}.0",
            "platform": "Win32",
            "appCodeName": "Mozilla",
            "appName": "Netscape",
            "appVersion": "5.0 (Windows)",
            "product": "Gecko",
            "productSub": "20100101",
            "vendor": "",
            "vendorSub": "",
            "language": "zh-CN",
            "languages": ["zh-CN", "zh", "en-US", "en"],
            "hardwareConcurrency": 12,
            "maxTouchPoints": 0,
            "cookieEnabled": True,
            "webdriver": False,
            "oscpu": "Windows NT 10.0; Win64; x64",
            "buildID": "20181001000000",
            "doNotTrack": "unspecified",
            "pdfViewerEnabled": True,
            "onLine": True,
            "globalPrivacyControl": False,
        },
        "screen": {
            "width": 1920, "height": 1080,
            "availWidth": 1920, "availHeight": 1040,
            "availLeft": 0, "availTop": 0,
            "colorDepth": 24, "pixelDepth": 24,
        },
        "viewport": {"width": 1536, "height": 864, "devicePixelRatio": 1.25},
        "locale": {"timezone": "Asia/Shanghai"},
        "webgl": {
            "vendor": "Mozilla",
            "renderer": "ANGLE (NVIDIA, NVIDIA GeForce RTX 3080 Laptop GPU Direct3D11 vs_5_0 ps_5_0), or similar",
            "version": "WebGL 1.0",
            "glslVersion": "WebGL GLSL ES 1.0",
            "unmaskedVendor": "Google Inc. (NVIDIA)",
            "unmaskedRenderer": "ANGLE (NVIDIA, NVIDIA GeForce RTX 3080 Laptop GPU Direct3D11 vs_5_0 ps_5_0), or similar",
            "version2": "WebGL 2.0",
            "glslVersion2": "WebGL GLSL ES 3.00",
            "attributes": {
                "alpha": True, "antialias": True, "depth": True,
                "failIfMajorPerformanceCaveat": False, "powerPreference": "default",
                "premultipliedAlpha": True, "preserveDrawingBuffer": False, "stencil": False,
            },
            "extensions": WEBGL_EXTENSIONS,
        },
        "speech": {
            "voices": [
                "Microsoft Huihui - Chinese (Simplified, PRC)",
                "Microsoft Kangkang - Chinese (Simplified, PRC)",
                "Microsoft Yaoyao - Chinese (Simplified, PRC)",
                "Microsoft Huihui Desktop - Chinese (Simplified)",
                "Microsoft Zira Desktop - English (United States)",
            ],
            "langs": ["zh-CN", "zh-CN", "zh-CN", "zh-CN", "en-US"],
            "default": "",
        },
    }


def auto_proxy():
    for name in ("HTTPS_PROXY", "https_proxy", "HTTP_PROXY", "http_proxy"):
        if os.environ.get(name):
            return os.environ[name]
    for port in (7897, 7890):
        try:
            with socket.create_connection(("127.0.0.1", port), timeout=0.3):
                return f"http://127.0.0.1:{port}"
        except OSError:
            continue
    return None


def run_once(args, report):
    proxy = None if args.direct else (args.proxy or auto_proxy())
    report.update(
        url=args.url,
        submitUrl=args.submit_url,
        mode="minimal" if args.minimal else "navigate",
        proxy=proxy,
        tls=args.tls,
    )
    deadline = time.monotonic() + args.timeout
    t0 = time.perf_counter()

    with Context(
        timeout=args.timeout,
        proxy=proxy or None,
        tls=args.tls,
        block_urls=["*cloudflareinsights*", "*beacon.min.js*"],
    ) as ctx:
        def call(fn, *fn_args, **fn_kwargs):
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise TimeoutError("等待 Turnstile 流程超时")
            ctx.timeout = max(1.0, remaining)
            return fn(*fn_args, **fn_kwargs)

        call(ctx.configure_clock, "system")
        call(ctx.configure_fingerprint, build_profile(args.tls))
        call(ctx.init_script, ARM_SHADOW_SCRIPT)

        try:
            if args.minimal:
                call(ctx.load_page, args.url, MINIMAL_HTML % args.sitekey)
            else:
                call(ctx.navigate, args.url)
        except JSError as error:
            report["scriptErrors"].append({"name": error.name, "message": error.message[:300]})
        t_nav = time.perf_counter()

        state = None
        while time.monotonic() < deadline:
            try:
                call(ctx.advance, 500)
                raw = call(ctx.eval, READY_SCRIPT)
                state = json.loads(raw) if isinstance(raw, str) else raw
                if state and state.get("ready"):
                    break
            except JSError as error:
                entry = {"name": error.name, "message": error.message[:300]}
                if entry not in report["scriptErrors"] and len(report["scriptErrors"]) < 10:
                    report["scriptErrors"].append(entry)
            if time.perf_counter() - t_nav > 15.0:
                break
        t_ready = time.perf_counter()

        if not state or not state.get("ready"):
            report["stage"] = "checkbox_not_ready"
            report["netCount"] = len(call(ctx.net_log))
            report["timings"] = {
                "load": round(t_nav - t0, 3),
                "toCheckbox": round(t_ready - t_nav, 3),
                "total": round(t_ready - t0, 3),
            }
            return

        cw, ch, cx, cy = state["cb"]
        gx, gy, gw, gh = state["geo"]
        report["checkbox"] = {"w": cw, "h": ch, "x": cx, "y": cy}
        offset_x = cx + cw // 2 - gw // 2
        offset_y = cy + ch // 2 - gh // 2
        call(ctx.click, FRAME_SELECTOR, offset_x=offset_x, offset_y=offset_y)
        t_click = time.perf_counter()

        token = ""
        for _ in range(30):
            if time.monotonic() >= deadline:
                break
            call(ctx.advance, 250)
            token = call(ctx.eval, TOKEN_READ_SCRIPT)
            if isinstance(token, str) and token:
                break
        t_tok = time.perf_counter()

        if not token:
            report["stage"] = "no_token"
            report["netCount"] = len(call(ctx.net_log))
            report["timings"] = {
                "load": round(t_nav - t0, 3),
                "toCheckbox": round(t_ready - t_nav, 3),
                "click": round(t_click - t_ready, 3),
                "clickToToken": round(t_tok - t_click, 3),
                "total": round(t_tok - t0, 3),
            }
            return

        report["tokenLength"] = len(token)
        submit_js = SUBMIT_SCRIPT_TEMPLATE.format(submit_url=json.dumps(args.submit_url))
        call(ctx.eval, submit_js)
        result = {}
        for _ in range(30):
            if time.monotonic() >= deadline:
                break
            call(ctx.advance, 250)
            if call(ctx.eval, "!!(window.__TURNSTILE_RESULT && window.__TURNSTILE_RESULT.done)"):
                result = call(ctx.eval, "window.__TURNSTILE_RESULT") or {}
                break
        t_end = time.perf_counter()

        report["netCount"] = len(call(ctx.net_log))
        report["status"] = result.get("status")
        report["hostname"] = result.get("hostname", "")
        report["error"] = result.get("error", "")
        report["passed"] = bool(result.get("success") and result.get("passed"))
        report["stage"] = "siteverify_passed" if report["passed"] else "siteverify_failed"
        report["timings"] = {
            "load": round(t_nav - t0, 3),
            "toCheckbox": round(t_ready - t_nav, 3),
            "click": round(t_click - t_ready, 3),
            "clickToToken": round(t_tok - t_click, 3),
            "submit": round(t_end - t_tok, 3),
            "total": round(t_end - t0, 3),
        }


def main(argv=None):
    parser = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    parser.add_argument("--url", default=DEFAULT_URL, help="Turnstile demo 页面 URL")
    parser.add_argument("--submit-url", default=DEFAULT_SUBMIT_URL, help="Turnstile siteverify 提交 URL")
    parser.add_argument("--sitekey", default=DEFAULT_SITEKEY, help="--minimal 模式使用的 Turnstile sitekey")
    parser.add_argument("--minimal", action="store_true",
                        help="使用 load_page() 加载最小 HTML，跳过无关静态资源")
    parser.add_argument("--tls", type=int, default=128, help="Firefox TLS 指纹版本（100-160，默认 128）")
    parser.add_argument("--timeout", type=float, default=90, help="单次尝试超时秒数（默认 90）")
    parser.add_argument("--retries", type=int, default=1, help="未通过时新建会话重试次数（默认 1）")
    parser.add_argument("--proxy", help="代理 URL（http/https/socks5；默认环境变量，再探测 7897/7890）")
    parser.add_argument("--direct", action="store_true", help="不使用代理，直连目标站点")
    parser.add_argument("--output", type=Path, help="把 JSON 结果同时写入此文件")
    args = parser.parse_args(argv)

    report = {"passed": False, "stage": "not-run", "scriptErrors": []}
    for attempt in range(1, args.retries + 2):
        report["attempt"] = attempt
        try:
            run_once(args, report)
        except Exception as error:
            report.update(passed=False, stage="exception", error=f"{type(error).__name__}: {error}")
        if report["passed"] or attempt > args.retries:
            break
        report.setdefault("attempts", []).append({
            "attempt": attempt,
            "stage": report.get("stage"),
            "error": report.pop("error", None),
        })
        report.update(stage="not-run", scriptErrors=[], tokenLength=0, status=None)

    text = json.dumps(report, ensure_ascii=False, indent=2)
    print(text)
    if args.output:
        args.output.parent.mkdir(parents=True, exist_ok=True)
        args.output.write_text(text, encoding="utf-8")
    return 0 if report["passed"] else 1


if __name__ == "__main__":
    sys.exit(main())
