"""CI-only loopback peer for the real WinHTTP + DPAPI connector."""
import base64
import hashlib
import json
import pathlib
import subprocess
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer


def canonical(value):
    return json.dumps(value, sort_keys=True, separators=(",", ":"))


# Minimal Ed25519 verification for fixture-generated traffic only. Not production crypto.
P = 2**255 - 19
L = 2**252 + 27742317777372353535851937790883648493
D = -121665 * pow(121666, P - 2, P) % P


def point(raw):
    n = int.from_bytes(raw, "little")
    y, sign = n & (2**255 - 1), n >> 255
    xx = (y*y-1) * pow(D*y*y+1, P-2, P) % P
    x = pow(xx, (P+3)//8, P)
    if x*x % P != xx:
        x = x * pow(2, (P-1)//4, P) % P
    assert len(raw) == 32 and y < P and x*x % P == xx and (x or not sign)
    return (x if x % 2 == sign else P-x, y)


def add(a, b):
    x, y = a
    u, v = b
    z = D*x*u*y*v % P
    return ((x*v+y*u)*pow(1+z, P-2, P) % P, (y*v+x*u)*pow(1-z, P-2, P) % P)


def mul(n, p):
    out = (0, 1)
    while n:
        if n & 1:
            out = add(out, p)
        n >>= 1
        p = add(p, p)
    return out


def verify(key, proof, message):
    a, sig = (base64.b64decode(s, validate=True) for s in (key, proof))
    scalar = int.from_bytes(sig[32:], "little")
    assert len(sig) == 64 and scalar < L
    h = int.from_bytes(hashlib.sha512(sig[:32] + a + message.encode()).digest(), "little") % L
    base = point(bytes.fromhex("58" + "66" * 31))
    assert mul(scalar, base) == add(point(sig[:32]), mul(h, point(a)))


class Peer:
    def __init__(self, root):
        self.root = root
        self.key = None
        self.registered = False
        self.decided = False
        self.rotated = False
        self.expiry = int(time.time()) + 180
        self.message = None
        self.sessions = 0
        self.paths = []

    def dispatch(self, method, path, auth, data):
        public = {"/v1/host-bindings/redeem", "/v1/auth/device-challenge", "/v1/auth/device-token"}
        assert auth == (None if path in public else f"Bearer fixture-token-{self.sessions}")
        assert method == ("GET" if "?state=pending" in path else "POST")
        self.paths.append(path)
        if path == "/v1/host-bindings/redeem":
            assert self.key is None and set(data) == {"code", "public_key", "proof"}
            assert data["code"] == "fixture-bind-code"
            self.key = data["public_key"]
            verify(self.key, data["proof"], f"kanade.host.bind.v1\nfixture-bind-code\n{self.key}")
            return {"installation_id": "installation-one", "user_id": "owner-one"}
        if path == "/v1/auth/device-challenge":
            assert data == {"installation_id": "installation-one"} and self.key
            challenge = {"challenge_id": f"challenge-{self.sessions}", "nonce": f"nonce-{self.sessions}", "expires_at": self.expiry}
            self.message = canonical(dict(challenge, aud="kanade", v=1, type="kanade.device.login", installation_id="installation-one", user_id="owner-one", role="host"))
            return dict(challenge, canonical_message=self.message)
        if path == "/v1/auth/device-token":
            assert set(data) == {"challenge_id", "proof"} and data["challenge_id"] == f"challenge-{self.sessions}"
            verify(self.key, data["proof"], self.message)
            self.sessions += 1
            return dict(access_token=f"fixture-token-{self.sessions}", refresh_token="never-echo-refresh", access_expires_at=self.expiry,
                        installation=dict(id="installation-one", owner_id="owner-one", role="host", public_key=self.key), user=dict(id="owner-one"))
        if path == "/v1/installations/heartbeat":
            assert data == {}
            if self.registered and not (self.root / "heartbeat-release").exists():
                (self.root / "registered-heartbeat").touch()
                end = time.monotonic() + 5
                while not (self.root / "heartbeat-release").exists():
                    assert time.monotonic() < end
                    time.sleep(.01)
            return dict(installation_id="installation-one", host_id="host-one" if self.registered else None)
        if path == "/v1/hosts":
            assert not self.registered and data == {"display_name": "Foundation Sunshine"}
            self.registered = True
            return dict(host=dict(id="host-one", owner_id="owner-one"), device_code="CODEFIRST")
        if path == "/v1/hosts/host-one/pair-requests?state=pending":
            assert self.registered and data == {}
            row = dict(id="request-one", host_id="host-one", state="pending", expires_at=self.expiry, nonce="decision-nonce",
                       requester_user_id="requester-one", requester_login="Requester", client_installation_id="client-one",
                       client_label="Test device", client_key_fingerprint="0123456789ABCDEF")
            return dict(host_id="host-one", items=[] if self.decided else [row, dict(row, id="foreign", host_id="foreign-host")])
        if path == "/v1/pair-requests/request-one/decision":
            assert not self.decided and set(data) == {"decision", "nonce", "proof"}
            assert data["decision"] == "approve" and data["nonce"] == "decision-nonce"
            verify(self.key, data["proof"], canonical(dict(aud="kanade", v=1, type="kanade.pair.decision", decision="approve", nonce="decision-nonce",
                                                          request_id="request-one", host_id="host-one", installation_id="installation-one", expires_at=self.expiry)))
            self.decided = True
            return {}
        if path == "/v1/hosts/host-one/code:rotate":
            assert self.decided and not self.rotated and data == {}
            self.rotated = True
            return {"id": "host-one", "device_code": "CODEROTATED"}
        raise AssertionError("unexpected request")


def main(executable):
    errors = []

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def request(self):
            try:
                assert self.headers.get("Cookie") is None
                length = int(self.headers.get("Content-Length", "0"))
                assert 0 <= length <= 4096
                data = json.loads(self.rfile.read(length)) if length else {}
                out = json.dumps(peer.dispatch(self.command, self.path, self.headers.get("Authorization"), data)).encode()
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(out)))
                self.end_headers()
                self.wfile.write(out)
            except Exception:
                errors.append("wire assertion failed")
                self.send_error(500)

        do_POST = do_GET = request

    with tempfile.TemporaryDirectory(prefix="kanade-host-smoke-") as temp, ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
        peer = Peer(pathlib.Path(temp))
        origin = f"http://127.0.0.1:{server.server_port}"
        key_name = hashlib.sha256(origin.encode()).hexdigest()
        import winreg
        path = r"Software\FoundationSunshineTests\KanadeHostSmoke\v1"

        def cleanup():
            try:
                with winreg.OpenKey(winreg.HKEY_CURRENT_USER, path, 0, winreg.KEY_SET_VALUE) as key:
                    winreg.DeleteValue(key, key_name)
            except FileNotFoundError:
                pass

        cleanup()
        worker = threading.Thread(target=server.serve_forever, daemon=True)
        worker.start()
        try:
            child = subprocess.run([executable, origin, temp], capture_output=True, timeout=75)
            logs = child.stdout + child.stderr
            for forbidden in (b"fixture-bind-code", b"fixture-token", b"never-echo-refresh", b"decision-nonce", b"CODEFIRST", b"CODEROTATED"):
                assert forbidden not in logs, "sensitive fixture value in native process output"
            if child.returncode:
                raise RuntimeError(logs.decode(errors="replace"))
            assert not errors and peer.decided and peer.rotated and peer.sessions == 2
            assert peer.paths[0] == "/v1/host-bindings/redeem"  # No requests before consent + prepare.
            assert peer.paths.count("/v1/hosts") == 1
            with winreg.OpenKey(winreg.HKEY_CURRENT_USER, path) as key:
                sealed, kind = winreg.QueryValueEx(key, key_name)
                assert kind == winreg.REG_BINARY and len(sealed) >= 64
                for forbidden in (b"installation-one", b"owner-one", b"fixture-token", b"fixture-bind-code", peer.key.encode()):
                    assert forbidden not in sealed
        finally:
            server.shutdown()
            worker.join()
            cleanup()


def self_test():
    # RFC 8032 §7.1 TEST 1 (empty message), plus a negative control.
    key = base64.b64encode(bytes.fromhex("d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a")).decode()
    sig = base64.b64encode(bytes.fromhex("e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b")).decode()
    verify(key, sig, "")
    try:
        verify(key, sig, "modified")
    except AssertionError:
        return
    raise AssertionError("accepted modified message")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        raise SystemExit("usage: host_smoke_fixture.py <native-executable|--self-test>")
    if sys.argv[1] == "--self-test":
        self_test()
    else:
        main(sys.argv[1])
