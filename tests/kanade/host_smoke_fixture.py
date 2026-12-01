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


INSTALLATION = "a0000000-0000-4000-8000-000000000001"
HOST = "a0000000-0000-4000-8000-000000000002"
SESSION = "a0000000-0000-4000-8000-000000000003"
CLIENT = "a0000000-0000-4000-8000-000000000004"
GRANT = "a0000000-0000-4000-8000-000000000005"
CURRENT = "/v1/sessions/current"
ACCEPT = f"/v1/sessions/{SESSION}/accept"
ENDPOINT = f"/v1/sessions/{SESSION}/transport-endpoint"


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
        self.grants = 0
        self.polls = 0
        self.logouts = 0
        self.rejected_access = False
        self.rejected_challenge = False
        self.offered = False
        self.accepted = False
        self.published = False

    def session(self, state, **extra):
        return dict(id=SESSION, state=state, host_id=HOST, grant_id=GRANT, host_installation_id=INSTALLATION,
                    client_installation_id=CLIENT, host_key_version=1, client_key_version=2, **extra)

    def dispatch(self, method, path, auth, data):
        assert (self.root / "allow-initial-http").exists()
        public = {"/v1/device-grants", "/v1/device-grants/poll", "/v1/auth/device-challenge", "/v1/auth/device-token"}
        assert auth == (None if path in public else f"Bearer fixture-token-{self.sessions}")
        if path == ENDPOINT:
            assert method in {"GET", "POST"}
        else:
            assert method == ("GET" if "?state=pending" in path or path == CURRENT else "DELETE" if path == "/v1/installations/self" else
                              "PUT" if path.endswith("/add-password") else "POST")
        self.paths.append(path)
        if path == "/v1/device-grants":
            assert set(data) == {"role", "public_key", "label"} and data["role"] == "host"
            assert data["label"] and len(data["label"]) <= 128 and self.key != data["public_key"]
            self.label = data["label"]
            self.key = data["public_key"]
            self.grants += 1
            self.polls = 0
            return dict(user_code="TEST-CODE", device_code="fixture-grant-secret", expires_at=self.expiry, interval=1)
        if path == "/v1/device-grants/poll":
            assert set(data) == {"device_code", "proof"} and data["device_code"] == "fixture-grant-secret"
            verify(self.key, data["proof"], f"kanade.device.grant.v1\nfixture-grant-secret\n{self.key}")
            self.polls += 1
            return dict(status="pending") if self.polls == 1 else dict(status="approved", installation_id=INSTALLATION, user_id="owner-one")
        if path == "/v1/installations/self":
            assert not data
            self.logouts += 1
            return (503, {}) if self.logouts == 1 else (204, None)
        if path not in public and (self.root / "revoke").exists():
            self.rejected_access = True
            return 401, {"detail": {"code": "token_invalid"}}
        if path == "/v1/auth/device-challenge":
            assert data == {"installation_id": INSTALLATION} and self.key
            if (self.root / "revoke").exists():
                assert self.rejected_access
                self.rejected_challenge = True
                return 404, {"detail": {"code": "installation_not_found"}}
            challenge = {"challenge_id": f"challenge-{self.sessions}", "nonce": f"nonce-{self.sessions}", "expires_at": self.expiry}
            self.message = canonical(dict(challenge, aud="kanade", v=1, type="kanade.device.login", installation_id=INSTALLATION, user_id="owner-one", role="host"))
            return dict(challenge, canonical_message=self.message)
        if path == "/v1/auth/device-token":
            assert set(data) == {"challenge_id", "proof"} and data["challenge_id"] == f"challenge-{self.sessions}"
            verify(self.key, data["proof"], self.message)
            self.sessions += 1
            return dict(access_token=f"fixture-token-{self.sessions}", refresh_token="never-echo-refresh", access_expires_at=self.expiry,
                        installation=dict(id=INSTALLATION, owner_id="owner-one", role="host", public_key=self.key), user=dict(id="owner-one"))
        if path == "/v1/installations/heartbeat":
            assert data == {}
            if self.registered and not (self.root / "heartbeat-release").exists():
                (self.root / "registered-heartbeat").touch()
                end = time.monotonic() + 5
                while not (self.root / "heartbeat-release").exists():
                    assert time.monotonic() < end
                    time.sleep(.01)
            version = 3 if self.rotated else 2 if (self.root / "admin-rotation").exists() else 1
            return dict(installation_id=INSTALLATION, host_id=HOST if self.registered else None,
                        code_version=version if self.registered else None)
        if path == CURRENT:
            assert self.registered and data == {}
            (self.root / "current-session-polled").touch()
            if self.accepted:
                return dict(role="host", session=None)
            if not self.offered:
                self.offered = True
                return dict(role="client", session=self.session("offered"))
            return dict(role="host", session=self.session("offered"))
        if path == ACCEPT:
            assert not self.accepted and data == {} and self.paths.count(CURRENT) == 2
            self.accepted = True
            now = int(time.time())
            return dict(role="host", session=self.session("active", lease_until=now + 60, closed_at=None),
                        server_time=now, ticket="fixture-session-ticket")
        if path == ENDPOINT and method == "POST":
            assert self.accepted and not self.published
            assert data == dict(address="10.23.45.67", port=50000, host_app_version="7.1.431.-1")
            self.published = True
            return {}
        if path == ENDPOINT and method == "GET":
            assert self.published and data == {}
            (self.root / "session-endpoint-read").touch()
            return dict(peer=None)  # No peer endpoint, so no media/sidecar starts.
        if path == "/v1/hosts":
            assert not self.registered and data == {"display_name": self.label}
            self.registered = True
            return dict(host=dict(id=HOST, owner_id="owner-one", code_version=1), device_code="CODEFIRST")
        if path == f"/v1/hosts/{HOST}/pair-requests?state=pending":
            assert self.registered and data == {}
            row = dict(id="request-one", host_id=HOST, state="pending", expires_at=self.expiry, nonce="decision-nonce",
                       requester_user_id="requester-one", requester_login="Requester", client_installation_id="client-one",
                       client_label="Test device", client_key_fingerprint="0123456789ABCDEF")
            return dict(host_id=HOST, items=[] if self.decided else [row, dict(row, id="foreign", host_id="foreign-host")])
        if path == "/v1/pair-requests/request-one/decision":
            assert not self.decided and set(data) == {"decision", "nonce", "proof"}
            assert data["decision"] == "approve" and data["nonce"] == "decision-nonce"
            verify(self.key, data["proof"], canonical(dict(aud="kanade", v=1, type="kanade.pair.decision", decision="approve", nonce="decision-nonce",
                                                           request_id="request-one", host_id=HOST, installation_id=INSTALLATION, expires_at=self.expiry)))
            self.decided = True
            return {}
        if path == f"/v1/hosts/{HOST}/code:rotate":
            assert self.decided and not self.rotated and data == {}
            self.rotated = True
            return {"id": HOST, "device_code": "CODEROTATED", "code_version": 3}
        if path == f"/v1/hosts/{HOST}/add-password":
            assert data == {"password": "fixture-password"} and not self.rotated
            return {"id": HOST}
        raise AssertionError("unexpected request")


def fixture_handler(dispatch, errors):
    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def request(self):
            try:
                assert self.headers.get("Cookie") is None
                length = int(self.headers.get("Content-Length", "0"))
                assert 0 <= length <= 4096
                data = json.loads(self.rfile.read(length)) if length else {}
                reply = dispatch(self.command, self.path, self.headers.get("Authorization"), data)
                status, content = reply if isinstance(reply, tuple) else (200, reply)
                out = json.dumps(content).encode() if content is not None else b""
                self.send_response(status)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(out)))
                self.end_headers()
                self.wfile.write(out)
            except Exception:
                errors.append("wire assertion failed")
                self.send_error(500)

        do_POST = do_GET = do_DELETE = do_PUT = request

    return Handler


def main(executable):
    errors = []
    def dispatch(*args):
        return peer.dispatch(*args)

    with tempfile.TemporaryDirectory(prefix="kanade-host-smoke-") as temp, ThreadingHTTPServer(("127.0.0.1", 0), fixture_handler(dispatch, errors)) as server:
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
            for forbidden in (b"fixture-grant-secret", b"fixture-token", b"fixture-session-ticket", b"never-echo-refresh", b"decision-nonce", b"CODEFIRST", b"CODEROTATED"):
                assert forbidden not in logs, "sensitive fixture value in native process output"
            if child.returncode:
                raise RuntimeError(logs.decode(errors="replace"))
            assert not errors and peer.decided and peer.rotated and peer.sessions == 5 and peer.logouts == 2 and peer.grants == 2
            assert peer.rejected_access and peer.rejected_challenge
            assert peer.paths[0] == "/v1/device-grants"  # No requests before consent.
            assert peer.paths.index("/v1/installations/heartbeat") < peer.paths.index(CURRENT) < peer.paths.index(ACCEPT) < peer.paths.index(ENDPOINT)
            assert peer.accepted and peer.published and (peer.root / "session-endpoint-read").exists()
            assert peer.paths.count("/v1/hosts") == 1
            password = peer.paths.index(f"/v1/hosts/{HOST}/add-password")
            rotate = peer.paths.index(f"/v1/hosts/{HOST}/code:rotate")
            assert peer.paths[password - 1] == "/v1/installations/heartbeat"
            assert password < rotate and peer.paths.count(f"/v1/hosts/{HOST}/code:rotate") == 1
            with winreg.OpenKey(winreg.HKEY_CURRENT_USER, path) as key:
                try:
                    winreg.QueryValueEx(key, key_name)
                except FileNotFoundError:
                    pass
                else:
                    raise AssertionError("revocation left the stored identity")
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
        pass
    else:
        raise AssertionError("accepted modified message")

    with tempfile.TemporaryDirectory() as temp:
        peer = Peer(pathlib.Path(temp))
        peer.registered = True
        auth = "Bearer fixture-token-0"
        try:
            peer.dispatch("GET", CURRENT, auth, {})
        except AssertionError:
            pass
        else:
            raise AssertionError("fixture accepted pre-consent signaling")
        (peer.root / "allow-initial-http").touch()
        assert peer.dispatch("GET", CURRENT, auth, {})["role"] == "client"
        assert peer.dispatch("GET", CURRENT, auth, {})["role"] == "host"
        accepted = peer.dispatch("POST", ACCEPT, auth, {})
        assert accepted["session"]["client_key_version"] == 2 and accepted["session"]["state"] == "active"
        peer.dispatch("POST", ENDPOINT, auth, dict(address="10.23.45.67", port=50000, host_app_version="7.1.431.-1"))
        assert peer.dispatch("GET", ENDPOINT, auth, {}) == {"peer": None}


if __name__ == "__main__":
    if len(sys.argv) != 2:
        raise SystemExit("usage: host_smoke_fixture.py <native-executable|--self-test>")
    if sys.argv[1] == "--self-test":
        self_test()
    else:
        main(sys.argv[1])
