"""Run a real receiver across a lost ACK and restart, using a controlled exchange."""
import hashlib
import json
import os
from pathlib import Path
import secrets
import struct
import subprocess
import sys
import tempfile
import threading
import time
import uuid
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer


def wait_until(check, name, process):
    deadline = time.monotonic() + 24
    while time.monotonic() < deadline:
        if check():
            return
        if process.poll() is not None:
            raise RuntimeError(f"Player exited while waiting for {name}")
        time.sleep(0.05)
    raise TimeoutError(name)


def empty_package():
    manifest = json.dumps({"assets": [], "scene": {"format": "FrameViewer", "version": 1,
                                                   "title": "Receiver check", "clips": []}}).encode()
    return b"FVPK\r\n\x1a\n" + struct.pack("<II", 1, len(manifest)) + manifest + hashlib.sha256(manifest).digest()


def run(player, work):
    token = secrets.token_urlsafe(36)
    ids = [str(uuid.uuid4()), str(uuid.uuid4())]
    packages = {ids[0]: b"invalid review", ids[1]: empty_package()}
    queue = list(ids)
    gets, acknowledgements, rejected = [], [], []
    redirected = threading.Event()
    wrong_credential = threading.Event()
    seen_sources = []
    start_package = threading.Event()
    allow_ack = threading.Event()

    class Exchange(BaseHTTPRequestHandler):
        def log_message(self, *_):
            pass

        def send(self, status, data=b"", kind="application/json", location=None):
            self.send_response(status)
            self.send_header("Content-Type", kind)
            self.send_header("Content-Length", str(len(data)))
            if location:
                self.send_header("Location", location)
            self.end_headers()
            self.wfile.write(data)

        def authorized(self):
            if self.headers.get("Authorization") == "Bearer " + token:
                return True
            wrong_credential.set()
            self.send(401)
            return False

        def do_GET(self):
            if not self.authorized():
                return
            if self.path == "/v1/whoami":
                seen_sources.append(True)
                self.send(200, b'{"ip":"127.0.0.1"}')
            elif self.path == "/v1/inbox/next":
                if not queue:
                    self.send(204)
                    return
                remote_id = queue[0]
                self.send(200, json.dumps({"review_id": remote_id, "size_bytes": len(packages[remote_id]),
                                           "title": "Receiver test"}).encode())
            elif self.path.endswith("/package"):
                remote_id = self.path.split("/")[3]
                if remote_id == ids[0] and not start_package.is_set():
                    start_package.set()
                    self.send(307, location="/do-not-follow")
                    return
                gets.append(remote_id)
                self.send(200, packages[remote_id], "application/octet-stream")
            elif self.path == "/do-not-follow":
                redirected.set()
                self.send(500)
            else:
                self.send(404)

        def do_POST(self):
            if not self.authorized():
                return
            body = self.rfile.read(int(self.headers["Content-Length"]))
            remote_id, action = self.path.split("/")[3:5]
            if json.loads(body) != {} or not queue or remote_id != queue[0]:
                self.send(409)
                return
            if action == "reject":
                rejected.append(remote_id)
            elif action == "ack":
                acknowledgements.append(remote_id)
                if not allow_ack.is_set():
                    self.send(503)
                    return
            else:
                self.send(404)
                return
            queue.pop(0)
            self.send(200, b"{}")

    inbox = work / "inbox"
    origin = ThreadingHTTPServer(("127.0.0.1", 0), Exchange)
    thread = threading.Thread(target=origin.serve_forever, daemon=True)
    thread.start()
    url = f"http://127.0.0.1:{origin.server_port}"
    env = {**os.environ, "FRAMEVIEWER_PROFILE_DIR": str(work / "profile"), "FRAMEVIEWER_INBOX_DIR": str(inbox),
           "FRAMEVIEWER_LOG_DIR": str(work / "logs"), "FRAMEVIEWER_EXCHANGE_URL": url,
           "FRAMEVIEWER_EXCHANGE_TOKEN": token, "FRAMEVIEWER_MCP_BIND": "127.0.0.1",
           "FRAMEVIEWER_MCP_PORT": "0", "QT_QPA_PLATFORM": "offscreen", "FRAMEVIEWER_SOFTWARE_RENDER": "1"}
    process = None
    try:
        def launch():
            return subprocess.Popen([str(player)], env=env, cwd=work)
        # Local staging unavailable. A local failure must leave the queued item available.
        inbox.write_bytes(b"temporary local obstruction")
        process = launch()
        wait_until(lambda: len(seen_sources) >= 2, "retry after unavailable local storage", process)
        assert not rejected and not gets and not start_package.is_set()
        inbox.unlink()
        wait_until(lambda: acknowledgements, "first ACK", process)
        process.terminate()
        process.wait(timeout=10)
        assert rejected == [ids[0]] and gets == ids
        assert not redirected.is_set() and not wrong_credential.is_set()
        receipts = list(inbox.glob("*/receipt.json"))
        assert len(receipts) == 1
        receipt = json.loads(receipts[0].read_bytes())
        assert receipt["exchange_origin"] == url and receipt["exchange_id"] == ids[1] and receipt["unread"]
        assert "submitted_at" not in receipt  # This older mock exchange never provided its submission time.
        original = (receipts[0].parent / "original.frameviewpkg").read_bytes()
        assert original == packages[ids[1]]

        allow_ack.set()
        process = launch()
        wait_until(lambda: not queue, "ACK after receiver restart", process)
        assert acknowledgements.count(ids[1]) >= 2 and gets == ids
        assert list(inbox.glob("*/receipt.json")) == receipts
        assert not (work / "profile/review-exchange.json").exists()
        for file in (work / "logs").glob("*.log"):
            assert token.encode() not in file.read_bytes()
    finally:
        if process and process.poll() is None:
            process.terminate()
            process.wait(timeout=10)
        origin.shutdown()
        origin.server_close()
        thread.join(timeout=5)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        run(Path(sys.argv[1]).resolve(), Path(directory))
