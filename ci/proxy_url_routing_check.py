"""End-to-end test & live traffic inspector for URL-based proxy routing rules.

Starts:
  1. A local cleartext HTTP portal/gateway server (http://127.0.0.1:<port>)
     serving a business page + HTTP->HTTPS 302 redirect.
  2. A local HTTPS business server (https://127.0.0.1:<port> & localhost:<port>)
     with real TLS 1.3 (ephemeral CA + SAN cert verified via Context(ca_bundle=...)).
  3. Three distinct outbound tunnels + one fallback tunnel + direct route:
       - Tunnel A: SOCKS5 (no-auth)           matched by glob "*/tunnel-a/*"
       - Tunnel B: HTTP CONNECT (Basic auth)  matched by substr "/tunnel-b/"
       - Tunnel C: SOCKS5h (user/pass + host) matched by regex "re:/tunnel-c/.*channel=vip"
       - Direct bypass: "*/direct/*"          explicitly bypasses fallback proxy
       - Tunnel D: HTTP CONNECT               fallback proxy=... for unmatched URLs

Every tunnel records its protocol handshake, upstream TCP local port, total
encrypted bytes tx/rx, and parses the encrypted TLS ClientHello (record 0x16,
SNI, ALPN) forwarded inside the tunnel. The HTTPS server records the decrypted
HTTP method/path, TLS cipher/version, and peer TCP port, proving 1-to-1 socket
correlation between each matched URL rule and its physical outbound tunnel.
"""

from __future__ import annotations

import base64
import json
import os
import selectors
import socket
import socketserver
import ssl
import struct
import subprocess
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import unquote, urlsplit

from ruyijs import Context, Engine, UNDEFINED

ROOT = Path(__file__).resolve().parents[1]


def _find_cert_python() -> str:
    try:
        import cryptography  # noqa: F401
        return sys.executable
    except ImportError:
        pass
    candidates = [
        os.environ.get("RUYIJS_NECKO_PYTHON", ""),
        str(ROOT / "vendor" / "necko-derived" / "python" / "python.exe"),
        str(ROOT / "vendor" / "necko-derived" / "python" / "bin" / "python3"),
    ]
    for path in candidates:
        if path and Path(path).is_file():
            return path
    raise RuntimeError("No Python interpreter with cryptography found to generate test certs")


def generate_test_pki(cert_dir: Path) -> tuple[Path, Path, Path]:
    """Create a strict X.509 CA and localhost/127.0.0.1 leaf cert PEM."""
    helper_code = r"""
import datetime, ipaddress, sys
from pathlib import Path
from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.x509.oid import ExtendedKeyUsageOID, NameOID

out = Path(sys.argv[1])
now = datetime.datetime.now(datetime.timezone.utc)

ca_key = ec.generate_private_key(ec.SECP256R1())
ca_name = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, "RuyiJS Local Test CA")])
ca_ski = x509.SubjectKeyIdentifier.from_public_key(ca_key.public_key())
ca_cert = (
    x509.CertificateBuilder()
    .subject_name(ca_name)
    .issuer_name(ca_name)
    .public_key(ca_key.public_key())
    .serial_number(x509.random_serial_number())
    .not_valid_before(now - datetime.timedelta(hours=1))
    .not_valid_after(now + datetime.timedelta(days=7))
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
srv_name = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, "localhost")])
srv_cert = (
    x509.CertificateBuilder()
    .subject_name(srv_name)
    .issuer_name(ca_name)
    .public_key(srv_key.public_key())
    .serial_number(x509.random_serial_number())
    .not_valid_before(now - datetime.timedelta(hours=1))
    .not_valid_after(now + datetime.timedelta(days=7))
    .add_extension(x509.BasicConstraints(ca=False, path_length=None), critical=True)
    .add_extension(x509.KeyUsage(
        digital_signature=True, content_commitment=False, key_encipherment=False,
        data_encipherment=False, key_agreement=False, key_cert_sign=False,
        crl_sign=False, encipher_only=False, decipher_only=False,
    ), critical=True)
    .add_extension(x509.ExtendedKeyUsage([ExtendedKeyUsageOID.SERVER_AUTH]), critical=False)
    .add_extension(x509.SubjectAlternativeName([
        x509.DNSName("localhost"),
        x509.IPAddress(ipaddress.IPv4Address("127.0.0.1")),
    ]), critical=False)
    .add_extension(x509.SubjectKeyIdentifier.from_public_key(srv_key.public_key()), critical=False)
    .add_extension(x509.AuthorityKeyIdentifier.from_issuer_subject_key_identifier(ca_ski), critical=False)
    .sign(ca_key, hashes.SHA256())
)

(out / "ca.pem").write_bytes(ca_cert.public_bytes(serialization.Encoding.PEM))
(out / "server.crt").write_bytes(srv_cert.public_bytes(serialization.Encoding.PEM))
(out / "server.key").write_bytes(srv_key.private_bytes(
    serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8, serialization.NoEncryption()
))
"""
    py = _find_cert_python()
    subprocess.run([py, "-c", helper_code, str(cert_dir)], check=True)
    return cert_dir / "ca.pem", cert_dir / "server.crt", cert_dir / "server.key"


def parse_tls_client_hello_preview(data: bytes) -> dict:
    """Inspect only the TLS record framing / SNI / ALPN on the wire (encrypted)."""
    info = {"is_tls_handshake": False, "sni": None, "alpn": [], "first_hex": data[:16].hex()}
    if len(data) < 9 or data[0] != 0x16:
        return info
    record_len = int.from_bytes(data[3:5], "big")
    rec = data[5 : 5 + record_len]
    if len(rec) < 4 or rec[0] != 0x01:
        return info
    info["is_tls_handshake"] = True
    try:
        p = 4 + 2 + 32
        sid_len = rec[p]
        p += 1 + sid_len
        ciphers_len = int.from_bytes(rec[p : p + 2], "big")
        p += 2 + ciphers_len
        comp_len = rec[p]
        p += 1 + comp_len
        ext_len = int.from_bytes(rec[p : p + 2], "big")
        p += 2
        end = min(p + ext_len, len(rec))
        while p + 4 <= end:
            kind, size = struct.unpack("!HH", rec[p : p + 4])
            p += 4
            ext = rec[p : p + size]
            p += size
            if kind == 0 and len(ext) >= 5:
                q = 2
                l_end = min(len(ext), 2 + int.from_bytes(ext[:2], "big"))
                while q + 3 <= l_end:
                    name_type = ext[q]
                    name_len = int.from_bytes(ext[q + 1 : q + 3], "big")
                    q += 3
                    if name_type == 0 and q + name_len <= l_end:
                        info["sni"] = ext[q : q + name_len].decode("ascii", "replace")
                    q += name_len
            elif kind == 16 and len(ext) >= 3:
                q = 2
                l_end = min(len(ext), 2 + int.from_bytes(ext[:2], "big"))
                while q < l_end:
                    plen = ext[q]
                    q += 1
                    info["alpn"].append(ext[q : q + plen].decode("ascii", "replace"))
                    q += plen
    except (IndexError, ValueError, struct.error):
        pass
    return info


def exact(sock: socket.socket, size: int) -> bytes:
    buf = bytearray()
    while len(buf) < size:
        chunk = sock.recv(size - len(buf))
        if not chunk:
            raise ConnectionError("eof during handshake")
        buf.extend(chunk)
    return bytes(buf)


class _TunnelServer(socketserver.ThreadingTCPServer):
    daemon_threads = True
    allow_reuse_address = True

    def __init__(self, name: str, kind: str, auth: tuple[str, str] | None = None):
        self.tunnel_name = name
        self.tunnel_kind = kind  # "socks5" or "http_connect"
        self.auth = auth
        self.lock = threading.Lock()
        self.records: list[dict] = []
        super().__init__(("127.0.0.1", 0), _TunnelHandler)

    @property
    def port(self) -> int:
        return self.server_address[1]

    def upstream_ports(self) -> set[int]:
        with self.lock:
            return {r["upstream_local_port"] for r in self.records if r.get("upstream_local_port")}


class _TunnelHandler(socketserver.BaseRequestHandler):
    def handle(self) -> None:
        srv: _TunnelServer = self.server  # type: ignore[assignment]
        client = self.request
        upstream: socket.socket | None = None
        record: dict = {
            "tunnel": srv.tunnel_name,
            "kind": srv.tunnel_kind,
            "client_port": self.client_address[1],
            "upstream_local_port": None,
            "handshake": None,
            "target": None,
            "first_payload_peek": None,
            "bytes_up": 0,
            "bytes_down": 0,
        }
        try:
            client.settimeout(15)
            initial_upstream_bytes = b""
            if srv.tunnel_kind == "socks5":
                ver = exact(client, 1)[0]
                if ver != 5:
                    return
                nmethods = exact(client, 1)[0]
                methods = exact(client, nmethods)
                if srv.auth is not None:
                    if 2 not in methods:
                        client.sendall(b"\x05\xff")
                        return
                    client.sendall(b"\x05\x02")
                    _subver = exact(client, 1)
                    u = exact(client, exact(client, 1)[0]).decode("utf-8")
                    p = exact(client, exact(client, 1)[0]).decode("utf-8")
                    if (u, p) != srv.auth:
                        client.sendall(b"\x01\x01")
                        return
                    client.sendall(b"\x01\x00")
                    auth_info = f"userpass:{u}"
                else:
                    if 0 not in methods:
                        client.sendall(b"\x05\xff")
                        return
                    client.sendall(b"\x05\x00")
                    auth_info = "noauth"
                _, cmd, _, atyp = exact(client, 4)
                if atyp == 1:
                    host = socket.inet_ntoa(exact(client, 4))
                    atyp_name = "ipv4"
                elif atyp == 3:
                    host = exact(client, exact(client, 1)[0]).decode("idna")
                    atyp_name = "domain"
                else:
                    host = socket.inet_ntop(socket.AF_INET6, exact(client, 16))
                    atyp_name = "ipv6"
                port = struct.unpack(">H", exact(client, 2))[0]
                record["handshake"] = f"SOCKS5({auth_info},{atyp_name})"
                record["target"] = f"{host}:{port}"
                connect_host = "127.0.0.1" if host == "localhost" else host
                upstream = socket.create_connection((connect_host, port), timeout=15)
                record["upstream_local_port"] = upstream.getsockname()[1]
                client.sendall(b"\x05\x00\x00\x01\x00\x00\x00\x00\x00\x00")
            else:
                head = b""
                while b"\r\n\r\n" not in head:
                    chunk = client.recv(4096)
                    if not chunk or len(head) > 65536:
                        return
                    head += chunk
                raw_head, _, initial_upstream_bytes = head.partition(b"\r\n\r\n")
                lines = raw_head.decode("latin-1").split("\r\n")
                method, target, _ = lines[0].split(" ", 2)
                headers = {}
                for line in lines[1:]:
                    if ":" in line:
                        k, v = line.split(":", 1)
                        headers[k.strip().lower()] = v.strip()
                if srv.auth is not None:
                    expected = "Basic " + base64.b64encode(
                        f"{srv.auth[0]}:{srv.auth[1]}".encode("utf-8")
                    ).decode("ascii")
                    if headers.get("proxy-authorization") != expected:
                        client.sendall(b"HTTP/1.1 407 Proxy Authentication Required\r\nContent-Length: 0\r\n\r\n")
                        return
                    auth_info = f"basic:{srv.auth[0]}"
                else:
                    auth_info = "noauth"
                if method == "CONNECT":
                    host, _, pstr = target.rpartition(":")
                    host = host.strip("[]")
                    port = int(pstr)
                    record["handshake"] = f"HTTP-CONNECT({auth_info})"
                    record["target"] = f"{host}:{port}"
                    connect_host = "127.0.0.1" if host == "localhost" else host
                    upstream = socket.create_connection((connect_host, port), timeout=15)
                    record["upstream_local_port"] = upstream.getsockname()[1]
                    client.sendall(b"HTTP/1.1 200 Connection established\r\n\r\n")
                else:
                    parts = urlsplit(target)
                    if parts.scheme != "http" or not parts.hostname:
                        client.sendall(b"HTTP/1.1 405 Method Not Allowed\r\nContent-Length: 0\r\n\r\n")
                        return
                    host = parts.hostname
                    port = parts.port or 80
                    origin_path = (parts.path or "/") + (f"?{parts.query}" if parts.query else "")
                    rebuilt = f"{method} {origin_path} HTTP/1.1\r\n" + "\r\n".join(
                        ln for ln in lines[1:] if not ln.lower().startswith("proxy-")
                    ) + "\r\n\r\n"
                    initial_upstream_bytes = rebuilt.encode("latin-1") + initial_upstream_bytes
                    record["handshake"] = f"HTTP-FORWARD({auth_info})"
                    record["target"] = f"{host}:{port}"
                    connect_host = "127.0.0.1" if host == "localhost" else host
                    upstream = socket.create_connection((connect_host, port), timeout=15)
                    record["upstream_local_port"] = upstream.getsockname()[1]

            if initial_upstream_bytes:
                record["first_payload_peek"] = parse_tls_client_hello_preview(initial_upstream_bytes)
                record["bytes_up"] += len(initial_upstream_bytes)
                upstream.sendall(initial_upstream_bytes)

            with srv.lock:
                srv.records.append(record)

            # Bidirectional non-blocking relay + inspect first client payload if not sent yet.
            sel = selectors.DefaultSelector()
            client.setblocking(False)
            upstream.setblocking(False)
            sel.register(client, selectors.EVENT_READ, "up")
            sel.register(upstream, selectors.EVENT_READ, "down")
            active = True
            while active:
                events = sel.select(timeout=15)
                if not events:
                    break
                for key, _ in events:
                    sock = key.fileobj
                    other = upstream if key.data == "up" else client
                    try:
                        chunk = sock.recv(65536)
                    except BlockingIOError:
                        continue
                    except OSError:
                        active = False
                        break
                    if not chunk:
                        active = False
                        break
                    if key.data == "up":
                        if record["first_payload_peek"] is None:
                            record["first_payload_peek"] = parse_tls_client_hello_preview(chunk)
                        record["bytes_up"] += len(chunk)
                    else:
                        record["bytes_down"] += len(chunk)
                    other.setblocking(True)
                    other.sendall(chunk)
                    other.setblocking(False)
            sel.close()
        except OSError:
            pass
        finally:
            if record["handshake"] and record not in srv.records:
                with srv.lock:
                    srv.records.append(record)
            if upstream is not None:
                try:
                    upstream.close()
                except OSError:
                    pass


class _HttpsBusinessServer(ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True

    def __init__(self, cert: Path, key: Path):
        self.events_lock = threading.Lock()
        self.events: list[dict] = []
        self.ssl_ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        self.ssl_ctx.load_cert_chain(certfile=str(cert), keyfile=str(key))
        self.ssl_ctx.set_alpn_protocols(["http/1.1"])
        super().__init__(("127.0.0.1", 0), _HttpsBusinessHandler)


class _HttpsBusinessHandler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def setup(self):
        self.request = self.server.ssl_ctx.wrap_socket(self.request, server_side=True)  # type: ignore[attr-defined]
        super().setup()

    def log_message(self, *args):
        pass

    def _send_cors(self):
        self.send_header("Access-Control-Allow-Origin", "*")
        self.send_header("Access-Control-Allow-Headers", "Content-Type")
        self.send_header("Access-Control-Allow-Methods", "GET, POST, OPTIONS")

    def do_OPTIONS(self):
        self.send_response(204)
        self._send_cors()
        self.send_header("Content-Length", "0")
        self.end_headers()

    def _serve(self):
        length = int(self.headers.get("Content-Length") or "0")
        req_body = self.rfile.read(length).decode("utf-8", "replace") if length > 0 else ""
        tls_ver = self.connection.version() if isinstance(self.connection, ssl.SSLSocket) else ""
        cipher = self.connection.cipher() if isinstance(self.connection, ssl.SSLSocket) else ("", "", 0)
        event = {
            "method": self.command,
            "path": self.path,
            "host": self.headers.get("Host", ""),
            "peer_port": self.client_address[1],
            "tls_version": tls_ver,
            "tls_cipher": cipher[0] if cipher else "",
            "body": req_body,
        }
        with self.server.events_lock:  # type: ignore[attr-defined]
            self.server.events.append(event)  # type: ignore[attr-defined]
        payload = json.dumps({"ok": True, **event}).encode("utf-8")
        self.send_response(200)
        self._send_cors()
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)

    def do_GET(self):
        self._serve()

    def do_POST(self):
        self._serve()


class _HttpPortalServer(ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True

    def __init__(self, https_port: int):
        self.https_port = https_port
        self.events: list[dict] = []
        super().__init__(("127.0.0.1", 0), _HttpPortalHandler)


class _HttpPortalHandler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):
        pass

    def do_GET(self):
        https_port = self.server.https_port  # type: ignore[attr-defined]
        self.server.events.append({  # type: ignore[attr-defined]
            "method": "GET",
            "path": self.path,
            "peer_port": self.client_address[1],
        })
        if urlsplit(self.path).path == "/redirect-a":
            self.send_response(302)
            self.send_header("Location", f"https://127.0.0.1:{https_port}/tunnel-a/from-http-redirect")
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        html = f"""<!doctype html>
<title>HTTP Business Portal</title>
<script>
window.__bizResults = null;
window.__bizError = null;
(async () => {{
  try {{
    const calls = [
      ["a_order", "https://127.0.0.1:{https_port}/tunnel-a/order", "POST", '{{"sku":"A-100"}}'],
      ["a_profile", "https://127.0.0.1:{https_port}/tunnel-a/profile", "GET", null],
      ["b_pay", "https://127.0.0.1:{https_port}/tunnel-b/pay", "POST", '{{"amount":88}}'],
      ["c_audit", "https://127.0.0.1:{https_port}/tunnel-c/audit?channel=vip", "GET", null],
      ["c_sni", "https://localhost:{https_port}/tunnel-c/sni-vip?channel=vip", "GET", null],
      ["fallback", "https://127.0.0.1:{https_port}/fallback/status", "GET", null],
      ["direct", "https://127.0.0.1:{https_port}/direct/ping", "GET", null],
      ["redir_a", "http://127.0.0.1:{self.server.server_address[1]}/redirect-a", "GET", null]
    ];
    const out = {{}};
    for (const [name, url, method, body] of calls) {{
      try {{
        const res = await fetch(url, body ? {{ method, body, headers: {{"Content-Type": "application/json"}} }} : {{ method }});
        if (!res.ok) throw new Error(name + " HTTP " + res.status);
        out[name] = await res.json();
      }} catch (stepErr) {{
        throw new Error(name + " (" + url + "): " + String(stepErr && stepErr.message ? stepErr.message : stepErr));
      }}
    }}
    window.__bizResults = out;
  }} catch (e) {{
    window.__bizError = String(e) + "\\n" + String(e && e.stack ? e.stack : "");
  }}
}})();
</script>
""".encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(html)))
        self.end_headers()
        self.wfile.write(html)


def _drive_portal(ctx: Context, portal_url: str) -> dict:
    ctx.configure_clock("system")
    ctx.navigate(portal_url)
    deadline = time.monotonic() + 20.0
    while time.monotonic() < deadline:
        ctx.advance(50)
        err = ctx.eval("window.__bizError")
        if err not in (None, UNDEFINED):
            raise AssertionError(f"Page business JS failed: {err}")
        results = ctx.eval("window.__bizResults")
        if results not in (None, UNDEFINED):
            return results
    raise TimeoutError("Timed out waiting for portal HTTPS workflow completion")


def main() -> int:
    with tempfile.TemporaryDirectory(prefix="ruyijs-proxy-routing-") as tmp:
        ca_pem, srv_crt, srv_key = generate_test_pki(Path(tmp))

        tunnel_a = _TunnelServer("Tunnel-A", "socks5", auth=None)
        tunnel_b = _TunnelServer("Tunnel-B", "http_connect", auth=("userB", "passB!"))
        tunnel_c = _TunnelServer("Tunnel-C", "socks5", auth=("userC", "passC#"))
        tunnel_d = _TunnelServer("Tunnel-D-Fallback", "http_connect", auth=None)
        https_srv = _HttpsBusinessServer(srv_crt, srv_key)
        http_portal = _HttpPortalServer(https_srv.server_address[1])

        servers = (tunnel_a, tunnel_b, tunnel_c, tunnel_d, https_srv, http_portal)
        for s in servers:
            threading.Thread(target=s.serve_forever, daemon=True).start()

        try:
            proxy_a = f"socks5://127.0.0.1:{tunnel_a.port}"
            proxy_b = f"http://userB:passB%21@127.0.0.1:{tunnel_b.port}"
            proxy_c = f"socks5h://userC:passC%23@127.0.0.1:{tunnel_c.port}"
            proxy_d = f"http://127.0.0.1:{tunnel_d.port}"

            rules = [
                ("*/tunnel-a/*", proxy_a),
                ("/tunnel-b/", proxy_b),
                {"regex": r"/tunnel-c/.*channel=vip", "proxy": proxy_c},
                {"match": "*/direct/*", "proxy": "direct"},
            ]

            portal_url = f"http://127.0.0.1:{http_portal.server_address[1]}/portal"

            net1 = []
            try:
                with Context(timeout=30, proxy=proxy_d, proxy_rules=rules, ca_bundle=ca_pem) as ctx:
                    try:
                        res1 = _drive_portal(ctx, portal_url)
                    finally:
                        net1 = ctx.net_log()
            except Exception as exc:
                print("FAILURE DURING Context TEST:", exc)
                print("net_log:", net1)
                print("http_portal.events:", http_portal.events)
                for srv in (tunnel_a, tunnel_b, tunnel_c, tunnel_d):
                    print(srv.tunnel_name, srv.records)
                print("https_srv.events:", https_srv.events)
                raise

            # 2) Shared Engine multi-session test
            with Engine(timeout=30, prewarm=0) as eng:
                with eng.context(timeout=30, proxy=proxy_d, proxy_rules=rules, ca_bundle=ca_pem) as ctx2:
                    res2 = _drive_portal(ctx2, portal_url)

            # Verify live traffic mapping for EVERY business endpoint
            ports_a = tunnel_a.upstream_ports()
            ports_b = tunnel_b.upstream_ports()
            ports_c = tunnel_c.upstream_ports()
            ports_d = tunnel_d.upstream_ports()
            all_tunnel_ports = ports_a | ports_b | ports_c | ports_d

            def check_res(tag: str, res: dict):
                assert res["a_order"]["peer_port"] in ports_a, f"{tag} a_order missed Tunnel A: {res['a_order']}"
                assert res["a_profile"]["peer_port"] in ports_a, f"{tag} a_profile missed Tunnel A: {res['a_profile']}"
                # Connection reuse over Tunnel A for same origin + same proxy rule!
                assert res["a_order"]["peer_port"] == res["a_profile"]["peer_port"], (
                    f"{tag} Tunnel A should reuse connection across /tunnel-a/order and /tunnel-a/profile"
                )
                assert res["redir_a"]["peer_port"] in ports_a, f"{tag} HTTP->HTTPS redirect missed Tunnel A: {res['redir_a']}"
                assert res["b_pay"]["peer_port"] in ports_b, f"{tag} b_pay missed Tunnel B: {res['b_pay']}"
                assert res["c_audit"]["peer_port"] in ports_c, f"{tag} c_audit missed Tunnel C: {res['c_audit']}"
                assert res["c_sni"]["peer_port"] in ports_c, f"{tag} c_sni missed Tunnel C: {res['c_sni']}"
                assert res["fallback"]["peer_port"] in ports_d, f"{tag} fallback missed Tunnel D: {res['fallback']}"
                assert res["direct"]["peer_port"] not in all_tunnel_ports, (
                    f"{tag} direct rule unexpectedly hit a tunnel: {res['direct']}"
                )
                for k, v in res.items():
                    assert v["tls_version"] == "TLSv1.3", f"{tag} {k} expected TLSv1.3, got {v}"

            check_res("Context", res1)
            check_res("Engine", res2)

            # Verify wire telemetry on each tunnel
            assert any(r["handshake"] == "SOCKS5(noauth,ipv4)" for r in tunnel_a.records), tunnel_a.records
            assert any(r["handshake"] == "HTTP-CONNECT(basic:userB)" for r in tunnel_b.records), tunnel_b.records
            assert any(r["handshake"] == "SOCKS5(userpass:userC,domain)" and r["target"].startswith("localhost:")
                       for r in tunnel_c.records), tunnel_c.records
            assert any(r["handshake"] == "HTTP-CONNECT(noauth)" for r in tunnel_d.records), tunnel_d.records
            for srv in (tunnel_a, tunnel_b, tunnel_c, tunnel_d):
                for rec in srv.records:
                    peek = rec["first_payload_peek"]
                    if rec["handshake"] == "HTTP-FORWARD(noauth)":
                        assert peek and not peek["is_tls_handshake"], f"HTTP-FORWARD expected cleartext HTTP: {rec}"
                    else:
                        assert peek and peek["is_tls_handshake"], (
                            f"Tunnel {srv.tunnel_name} did not see encrypted TLS record 0x16: {rec}"
                        )

            # Print real traffic inspection summary
            print("=== URL -> Outbound Tunnel Real Traffic Report ===")
            print(f"Cleartext HTTP portal hits: {len(http_portal.events)} (paths: {[e['path'] for e in http_portal.events]})")
            for srv in (tunnel_a, tunnel_b, tunnel_c, tunnel_d):
                print(f"\n[{srv.tunnel_name}] 127.0.0.1:{srv.port} | conns={len(srv.records)}")
                for rec in srv.records:
                    print(
                        f"  handshake={rec['handshake']} target={rec['target']} "
                        f"up_port={rec['upstream_local_port']} bytes_up={rec['bytes_up']} bytes_down={rec['bytes_down']} "
                        f"wire={rec['first_payload_peek']}"
                    )
            print("\n[HTTPS Business Server] decrypted requests (Context run):")
            for key, ev in res1.items():
                print(
                    f"  route={key:<10} {ev['method']} {ev['path']:<36} "
                    f"peer_port={ev['peer_port']} tls={ev['tls_version']}/{ev['tls_cipher']}"
                )
            print(f"\nnet_log entries recorded in Context: {len(net1)}")
            print("ALL PROXY URL ROUTING CHECKS PASSED!")
            return 0
        finally:
            for s in servers:
                s.shutdown()
                s.server_close()


if __name__ == "__main__":
    raise SystemExit(main())
