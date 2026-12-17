"""Pre-TLS Per-URL Proxy Routing (proxy_rules) 与自定义 CA (ca_bundle) 自包含端到端示例。

Usage:
  python proxy_routing.py
  python proxy_routing.py --output proxy_routing.json
  python proxy_routing.py --direct
  python proxy_routing.py --help

说明：
  在本地启动 1 台 TLS 1.3 HTTPS 测试服务器（使用临时本地 CA，通过 ca_bundle 验证）与 3 条
  本地代理隧道（SOCKS5 Tunnel-A、HTTP CONNECT Tunnel-B、HTTP CONNECT Fallback）。
  Context 从同一个 https://127.0.0.1:<port> 源站发起 4 个路径的 fetch() 请求：
    - /tunnel-a/data          -> 匹配通配规则 "*/tunnel-a/*" -> Tunnel-A (SOCKS5)
    - /tunnel-b/data          -> 匹配子串规则 "/tunnel-b/"   -> Tunnel-B (HTTP CONNECT)
    - /direct/data            -> 匹配旁路规则 "*/direct/*"   -> 直连（绕过 Fallback）
    - /fallback/data          -> 未命中规则                  -> Fallback（或 --direct 时直连）
  并通过服务端观测到的对端 TCP 端口与隧道出站端口 1:1 核对分流是否全部在 TLS 握手前生效。
"""

import argparse
import base64
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import selectors
import socket
import socketserver
import ssl
import struct
import subprocess
import sys
import tempfile
import threading

ROOT = Path(__file__).resolve().parents[2]
sys.dont_write_bytecode = True
if (ROOT / "dist" / ("js.exe" if os.name == "nt" else "js")).is_file() or os.environ.get("RUYIJS_SHELL"):
    sys.path.insert(0, str(ROOT / "python"))

try:
    from ruyijs import Context
except ImportError:
    print("ruyijs not installed. Run: pip install ruyijs", file=sys.stderr)
    sys.exit(1)


def _find_cert_python():
    try:
        import cryptography  # noqa: F401
        return sys.executable
    except ImportError:
        pass
    for candidate in (
        os.environ.get("RUYIJS_NECKO_PYTHON", ""),
        str(ROOT / "vendor" / "necko-derived" / "python" / "python.exe"),
        str(ROOT / "vendor" / "necko-derived" / "python" / "bin" / "python3"),
    ):
        if candidate and Path(candidate).is_file():
            return candidate
    for pkg in Path(ROOT / ".venv" / "Lib").glob("site-packages"):
        if (pkg / "cryptography").exists():
            return sys.executable
    raise RuntimeError("No Python interpreter with cryptography found to generate test certificates")


def _generate_pki(cert_dir: Path):
    code = r"""
import datetime, ipaddress, sys
from pathlib import Path
from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.x509.oid import ExtendedKeyUsageOID, NameOID

out = Path(sys.argv[1])
now = datetime.datetime.now(datetime.timezone.utc)
ca_key = ec.generate_private_key(ec.SECP256R1())
ca_name = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, "RuyiJS Example CA")])
ca_ski = x509.SubjectKeyIdentifier.from_public_key(ca_key.public_key())
ca_cert = (
    x509.CertificateBuilder()
    .subject_name(ca_name).issuer_name(ca_name).public_key(ca_key.public_key())
    .serial_number(x509.random_serial_number())
    .not_valid_before(now - datetime.timedelta(hours=1))
    .not_valid_after(now + datetime.timedelta(days=2))
    .add_extension(x509.BasicConstraints(ca=True, path_length=None), critical=True)
    .add_extension(x509.KeyUsage(
        digital_signature=True, content_commitment=False, key_encipherment=False,
        data_encipherment=False, key_agreement=False, key_cert_sign=True,
        crl_sign=True, encipher_only=False, decipher_only=False,
    ), critical=True)
    .add_extension(ca_ski, critical=False)
    .sign(ca_key, hashes.SHA256())
)
srv_key = ec.generate_private_key(ec.SECP256R1())
srv_cert = (
    x509.CertificateBuilder()
    .subject_name(x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, "localhost")]))
    .issuer_name(ca_name).public_key(srv_key.public_key())
    .serial_number(x509.random_serial_number())
    .not_valid_before(now - datetime.timedelta(hours=1))
    .not_valid_after(now + datetime.timedelta(days=2))
    .add_extension(x509.BasicConstraints(ca=False, path_length=None), critical=True)
    .add_extension(x509.ExtendedKeyUsage([ExtendedKeyUsageOID.SERVER_AUTH]), critical=False)
    .add_extension(x509.SubjectAlternativeName([
        x509.DNSName("localhost"),
        x509.IPAddress(ipaddress.IPv4Address("127.0.0.1")),
    ]), critical=False)
    .add_extension(x509.AuthorityKeyIdentifier.from_issuer_subject_key_identifier(ca_ski), critical=False)
    .sign(ca_key, hashes.SHA256())
)
(out / "ca.pem").write_bytes(ca_cert.public_bytes(serialization.Encoding.PEM))
(out / "server.crt").write_bytes(srv_cert.public_bytes(serialization.Encoding.PEM))
(out / "server.key").write_bytes(srv_key.private_bytes(
    serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8, serialization.NoEncryption()
))
"""
    subprocess.run([_find_cert_python(), "-c", code, str(cert_dir)], check=True)
    return cert_dir / "ca.pem", cert_dir / "server.crt", cert_dir / "server.key"


def _exact(sock, size):
    buf = bytearray()
    while len(buf) < size:
        chunk = sock.recv(size - len(buf))
        if not chunk:
            raise ConnectionError("eof during proxy handshake")
        buf.extend(chunk)
    return bytes(buf)


class _TunnelServer(socketserver.ThreadingTCPServer):
    daemon_threads = True
    allow_reuse_address = True

    def __init__(self, name, kind):
        self.name = name
        self.kind = kind
        self.lock = threading.Lock()
        self.upstream_ports = set()
        self.connections = 0
        super().__init__(("127.0.0.1", 0), _TunnelHandler)

    @property
    def url(self):
        scheme = "socks5" if self.kind == "socks5" else "http"
        return f"{scheme}://127.0.0.1:{self.server_address[1]}"


class _TunnelHandler(socketserver.BaseRequestHandler):
    def handle(self):
        srv = self.server
        client = self.request
        upstream = None
        pending = b""
        try:
            client.settimeout(15)
            if srv.kind == "socks5":
                if _exact(client, 1)[0] != 5:
                    return
                methods = _exact(client, _exact(client, 1)[0])
                if 0 not in methods:
                    client.sendall(b"\x05\xff")
                    return
                client.sendall(b"\x05\x00")
                _, _, _, atyp = _exact(client, 4)
                if atyp == 1:
                    host = socket.inet_ntoa(_exact(client, 4))
                elif atyp == 3:
                    host = _exact(client, _exact(client, 1)[0]).decode("idna")
                else:
                    host = socket.inet_ntop(socket.AF_INET6, _exact(client, 16))
                port = struct.unpack(">H", _exact(client, 2))[0]
                upstream = socket.create_connection(("127.0.0.1" if host == "localhost" else host, port), timeout=15)
                client.sendall(b"\x05\x00\x00\x01\x00\x00\x00\x00\x00\x00")
            else:
                head = b""
                while b"\r\n\r\n" not in head:
                    chunk = client.recv(4096)
                    if not chunk:
                        return
                    head += chunk
                raw_head, _, pending = head.partition(b"\r\n\r\n")
                first_line = raw_head.decode("latin-1").split("\r\n", 1)[0]
                method, target, _ = first_line.split(" ", 2)
                if method != "CONNECT":
                    client.sendall(b"HTTP/1.1 405 Method Not Allowed\r\n\r\n")
                    return
                host, _, pstr = target.rpartition(":")
                upstream = socket.create_connection(("127.0.0.1" if host == "localhost" else host.strip("[]"), int(pstr)), timeout=15)
                client.sendall(b"HTTP/1.1 200 Connection established\r\n\r\n")

            with srv.lock:
                srv.upstream_ports.add(upstream.getsockname()[1])
                srv.connections += 1
            if pending:
                upstream.sendall(pending)

            sel = selectors.DefaultSelector()
            client.setblocking(False)
            upstream.setblocking(False)
            sel.register(client, selectors.EVENT_READ, upstream)
            sel.register(upstream, selectors.EVENT_READ, client)
            while True:
                events = sel.select(timeout=15)
                if not events:
                    break
                for key, _ in events:
                    data = key.fileobj.recv(65536)
                    if not data:
                        return
                    key.data.sendall(data)
        except OSError:
            pass
        finally:
            if upstream is not None:
                try:
                    upstream.close()
                except OSError:
                    pass


class _HttpsServer(ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True

    def __init__(self, cert_file, key_file):
        self.lock = threading.Lock()
        self.seen = {}
        super().__init__(("127.0.0.1", 0), _HttpsHandler)
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.load_cert_chain(certfile=str(cert_file), keyfile=str(key_file))
        self.socket = ctx.wrap_socket(self.socket, server_side=True)


class _HttpsHandler(BaseHTTPRequestHandler):
    def log_message(self, format, *args):
        return

    def do_GET(self):
        peer_port = self.client_address[1]
        with self.server.lock:
            self.server.seen[self.path] = peer_port
        if self.path == "/portal":
            body = b"<!doctype html><html><body>proxy-routing-portal</body></html>"
            ctype = "text/html; charset=utf-8"
        else:
            body = json.dumps({"path": self.path, "peerPort": peer_port}).encode("utf-8")
            ctype = "application/json"
        self.send_response(200)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


def run_demo(args):
    with tempfile.TemporaryDirectory(prefix="ruyijs-proxy-routing-") as tmp:
        ca_pem, srv_crt, srv_key = _generate_pki(Path(tmp))
        tunnel_a = _TunnelServer("tunnel-a", "socks5")
        tunnel_b = _TunnelServer("tunnel-b", "http_connect")
        tunnel_fb = _TunnelServer("tunnel-fallback", "http_connect")
        https_srv = _HttpsServer(srv_crt, srv_key)

        servers = (tunnel_a, tunnel_b, tunnel_fb, https_srv)
        for srv in servers:
            threading.Thread(target=srv.serve_forever, daemon=True).start()

        try:
            origin = f"https://127.0.0.1:{https_srv.server_address[1]}"
            fallback = None if args.direct else (args.proxy or tunnel_fb.url)
            rules = [
                ("*/tunnel-a/*", tunnel_a.url),
                ("/tunnel-b/", tunnel_b.url),
                ("*/direct/*", "direct"),
            ]

            with Context(
                proxy=fallback,
                proxy_rules=rules,
                ca_bundle=str(ca_pem),
                timeout=30,
            ) as ctx:
                ctx.navigate(f"{origin}/portal")
                ctx.eval("""
                    window.__OUT = {};
                    Promise.all([
                        fetch('/tunnel-a/data').then(r => r.json()),
                        fetch('/tunnel-b/data').then(r => r.json()),
                        fetch('/direct/data').then(r => r.json()),
                        fetch('/fallback/data').then(r => r.json()),
                    ]).then(rows => { window.__OUT = {done: true, rows: rows}; })
                     .catch(err => { window.__OUT = {done: true, error: String(err)}; });
                """)
                for _ in range(30):
                    ctx.advance(200)
                    if ctx.eval("!!(window.__OUT && window.__OUT.done)"):
                        break
                out = ctx.eval("window.__OUT") or {}
        finally:
            for srv in servers:
                srv.shutdown()
                srv.server_close()

    rows = {r["path"]: r["peerPort"] for r in out.get("rows", []) if "path" in r}
    all_tunnel_ports = tunnel_a.upstream_ports | tunnel_b.upstream_ports | tunnel_fb.upstream_ports
    port_a = rows.get("/tunnel-a/data")
    port_b = rows.get("/tunnel-b/data")
    port_direct = rows.get("/direct/data")
    port_fb = rows.get("/fallback/data")

    checks = {
        "tunnelA_socks5": port_a in tunnel_a.upstream_ports,
        "tunnelB_httpConnect": port_b in tunnel_b.upstream_ports,
        "directBypass": port_direct is not None and port_direct not in all_tunnel_ports,
        "fallbackRoute": (
            (port_fb is not None and port_fb not in all_tunnel_ports)
            if args.direct
            else (port_fb in tunnel_fb.upstream_ports if args.proxy is None else port_fb is not None)
        ),
        "caBundleVerified": len(rows) == 4 and not out.get("error"),
    }
    return {
        "passed": all(checks.values()),
        "origin": origin,
        "rules": rules,
        "fallbackProxy": fallback or "direct",
        "checks": checks,
        "observedPeerPorts": rows,
        "tunnelUpstreamPorts": {
            "tunnelA": sorted(tunnel_a.upstream_ports),
            "tunnelB": sorted(tunnel_b.upstream_ports),
            "fallback": sorted(tunnel_fb.upstream_ports),
        },
        "error": out.get("error", ""),
    }


def main(argv=None):
    parser = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    parser.add_argument("--proxy", help="覆盖默认未命中规则时的 fallback 代理 URL")
    parser.add_argument("--direct", action="store_true", help="未命中规则的请求直接直连，不走 fallback 隧道")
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
