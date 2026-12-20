"""Run a private TLS fixture. No credentials, system trust changes or external requests."""

from contextlib import contextmanager
from hashlib import sha256
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import ssl
import subprocess
import sys
import tempfile
from threading import Thread
from urllib.parse import parse_qs, urlsplit


class Handler(BaseHTTPRequestHandler):
    def do_GET(self):
        """Serve metadata, authorized full packages, ranges and a rejected downgrade."""
        request = urlsplit(self.path)
        params = parse_qs(request.query)
        base = f"https://127.0.0.1:{self.server.server_port}"
        status = 200
        headers = {}
        if request.path == "/api/resources/Demo/latest":
            assert "current_version" not in params
            data = {"version_name": "v2.0.0"}
            if "cdk" in params:
                assert params["cdk"] == ["test-only"]
                data.update(url=base + "/asset", filesize=3, sha256=sha256(b"abc").hexdigest(), update_type="full")
            self.server.calls.append("authorize" if "cdk" in params else "check")
            body = json.dumps({"code": 0, "data": data}).encode()
        elif request.path == "/asset":
            body = b"abc"
            if self.headers.get("Range") == "bytes=2-":
                status = 206
                body = b"c"
                headers["Content-Range"] = "bytes 2-2/3"
                self.server.calls.append("resume")
            else:
                self.server.calls.append("full")
        elif request.path == "/denied":
            status = 403
            body = b'{"code":7003}'
            self.server.calls.append("denied")
        elif request.path == "/redirect":
            status = 302
            headers["Location"] = f"http://127.0.0.1:{self.server.server_port}/insecure"
            body = b""
            self.server.calls.append("redirect")
        else:
            self.send_error(404)
            return
        self.send_response(status)
        for name, value in headers.items():
            self.send_header(name, value)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *_):
        """Never echo request query strings."""


@contextmanager
def fixture(openssl, handler):
    """Run an isolated HTTPS server with a temporary loopback certificate."""
    with tempfile.TemporaryDirectory() as folder:
        root = Path(folder)
        (root / "test.cnf").write_text(
            "[req]\ndistinguished_name=dn\nx509_extensions=ext\nprompt=no\n"
            "[dn]\nCN=localhost\n[ext]\nsubjectAltName=IP:127.0.0.1\nbasicConstraints=critical,CA:TRUE\n",
            encoding="ascii",
        )
        subprocess.run(
            [openssl, "req", "-newkey", "rsa:2048", "-x509", "-nodes", "-days", "1",
             "-config", "test.cnf", "-keyout", "key.pem", "-out", "test.pem"],
            check=True, cwd=root, stderr=subprocess.PIPE,
        )
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(root / "test.pem", root / "key.pem")
        with ThreadingHTTPServer(("127.0.0.1", 0), handler) as server:
            server.socket = context.wrap_socket(server.socket, server_side=True)
            server.calls = []
            Thread(target=server.serve_forever, daemon=True).start()
            try:
                yield server, root
            finally:
                server.shutdown()


def main():
    """Exercise the test-only trust store and transfer retry path."""
    openssl, client = sys.argv[1:]
    with fixture(openssl, Handler) as (server, root):
        subprocess.run(
            [client, f"https://127.0.0.1:{server.server_port}"], check=True, cwd=root,
            env={**os.environ, "MAAPICLI_TEST_CA": str(root / "test.pem")}, timeout=30,
        )
        assert server.calls == ["denied", "check", "authorize", "resume", "full", "redirect"], server.calls


if __name__ == "__main__":
    main()
