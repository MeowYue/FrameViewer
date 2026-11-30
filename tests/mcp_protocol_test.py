"""Exercise the packaged protocol with a real player, real video and pixel-checked annotations."""
import base64
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import time
import uuid
import zlib


class Client:
    def __init__(self, bridge, env):
        self.process = subprocess.Popen([bridge], stdin=subprocess.PIPE, stdout=subprocess.PIPE, env=env)
        self.number = 0

    def send(self, message):
        self.process.stdin.write(json.dumps(message).encode() + b"\n")
        self.process.stdin.flush()

    def rpc(self, method, params=None):
        self.number += 1
        self.send({"jsonrpc": "2.0", "id": self.number, "method": method, "params": params or {}})
        reply = json.loads(self.process.stdout.readline())
        assert reply["jsonrpc"] == "2.0" and reply["id"] == self.number, reply
        return reply

    def call(self, tool, arguments=None):
        return self.rpc("tools/call", {"name": tool, "arguments": arguments or {}})["result"]

    def text(self, tool, **arguments):
        result = self.call(tool, arguments)
        assert not result.get("isError"), result
        return json.loads(result["content"][0]["text"])

    def close(self):
        self.process.stdin.close()
        try:
            assert self.process.wait(timeout=5) == 0
        finally:
            if self.process.poll() is None:
                self.process.kill()
                self.process.wait()
            self.process.stdout.close()


def inspect_png(data):
    """Read the middle scanline of the RGB(A) PNG emitted by Qt."""
    assert data[:8] == b"\x89PNG\r\n\x1a\n"
    pos, compressed = 8, bytearray()
    while pos < len(data):
        size, tag = struct.unpack_from(">I4s", data, pos)
        payload = data[pos + 8:pos + 8 + size]
        if tag == b"IHDR":
            width, height, depth, kind, _, _, interlace = struct.unpack(">IIBBBBB", payload)
            assert depth == 8 and kind in (2, 6) and not interlace
            channels = {2: 3, 6: 4}[kind]
        if tag == b"IDAT":
            compressed.extend(payload)
        pos += 12 + size

    stride = width * channels
    raw = zlib.decompress(compressed)
    assert len(raw) == (stride + 1) * height
    prev = bytearray(stride)
    for y in range(height // 2 + 1):
        offset = y * (stride + 1)
        filt = raw[offset]
        row = bytearray(raw[offset + 1:offset + 1 + stride])
        for x in range(stride):
            left = row[x - channels] if x >= channels else 0
            up = prev[x]
            diag = prev[x - channels] if x >= channels else 0
            if filt == 4:
                p = left + up - diag
                prediction = min((left, up, diag), key=lambda n: abs(n - p))
            else:
                prediction = (0, left, up, (left + up) // 2)[filt]
            row[x] = (row[x] + prediction) & 255
        prev = row
    positions = [width // 4, width // 2, 3 * width // 4]
    return width, height, [tuple(prev[x*channels:x*channels+3]) for x in positions]


def write_ramp(path, fps, first_luma):
    """Y4M video whose grey level identifies both the source and its frame."""
    with path.open("wb") as file:
        file.write(f"YUV4MPEG2 W32 H18 F{fps}:1 Ip A1:1 C420jpeg\n".encode())
        for index in range(64):
            file.write(b"FRAME\n" + bytes([first_luma + index]) * (32 * 18) +
                       bytes([128]) * (32 * 18 // 2))


def capture(client, frame, color):
    result = client.call("capture_viewport", {"frame": frame, "max_width": 256})
    assert not result.get("isError"), result
    meta, image = result["content"]
    description = json.loads(meta["text"])
    assert description["frame"] == frame and image["type"] == "image"
    assert image["mimeType"] == "image/png"
    width, height, pixels = inspect_png(base64.b64decode(image["data"], validate=True))
    assert 0 < width <= 256 and (width, height) == (description["width"], description["height"])
    left = round((30 + frame * 24 // 60 - 16) * 255 / 219)
    right = round((145 + frame - 16) * 255 / 219)
    expected = [(left,) * 3, color, (right,) * 3]
    for actual, target in zip(pixels, expected):
        assert max(abs(a - b) for a, b in zip(actual, target)) < 4, (frame, pixels, expected)


def run(bridge, player, media, work, native=False):
    endpoint = "FrameViewer-test-" + uuid.uuid4().hex if os.name == "nt" else str(work / "review.sock")
    env = {**os.environ, "FRAMEVIEWER_MCP_ENDPOINT": endpoint}
    if not native:
        env.update(QT_QPA_PLATFORM="offscreen", FRAMEVIEWER_SOFTWARE_RENDER="1")
    client = Client(bridge, env)
    app = None
    try:
        modern = {"_meta": {"io.modelcontextprotocol/protocolVersion": "2026-07-28",
                            "io.modelcontextprotocol/clientInfo": {"name": "modern-test", "version": "1"},
                            "io.modelcontextprotocol/clientCapabilities": {}}}
        discovered = client.rpc("server/discover", modern)["result"]
        assert discovered["resultType"] == "complete" and "2026-07-28" in discovered["supportedVersions"]
        info = {"name": "stdio-test", "version": "1"}
        init = client.rpc("initialize", {"protocolVersion": "2025-11-25", "clientInfo": info, "capabilities": {}})
        assert init["result"]["protocolVersion"] == "2025-11-25"
        client.send({"jsonrpc": "2.0", "method": "notifications/initialized"})
        listing = client.rpc("tools/list")["result"]["tools"]
        names = {t["name"] for t in listing}
        assert {"get_state", "add_media", "open_project", "set_compare", "seek_frame", "capture_viewport"} == names
        assert client.rpc("tools/call", {"name": "unknown"})["error"]["code"] == -32602
        assert client.call("get_state").get("isError")  # No player listening on test endpoint.

        app = subprocess.Popen([player], env=env)
        deadline = time.monotonic() + 25
        while client.call("get_state").get("isError"):
            assert app.poll() is None and time.monotonic() < deadline, "Player did not start its endpoint."
            time.sleep(0.1)

        template = json.loads((media / "compare.frameview").read_text(encoding="utf-8"))
        for clip, fps, luma in zip(template["clips"], (24, 60), (30, 145)):
            path = work / f"ramp-{fps}.y4m"
            write_ramp(path, fps, luma)
            clip["path"] = str(path)
        marks = [{"frame": frame, "strokes": [{"color": color, "width": 22, "points": [50, 50]}]}
                 for frame, color in ((3, "#ffff00ff"), (37, "#ff00ff00"))]
        template.update(version=2, annotations={"color": "#ffff00ff", "width": 22, "ghosting": False,
                        "fade": False, "before": 1, "after": 1, "referenceSize": [100, 100], "frames": marks})
        project = work / "带标记的对比.frameview"
        project.write_text(json.dumps(template, ensure_ascii=False), encoding="utf-8")
        state = client.text("open_project", path=str(project))
        assert len(state["clips"]) == 2 and Path(state["project"]).resolve() == project.resolve()
        state = client.text("set_compare", mode="wipe", primary=1, reference=0, mix=0.3)
        assert state["mode"] == "wipe" and state["primary"] == 1 and state["reference"] == 0
        assert abs(state["mix"] - 0.3) < 0.01
        state = client.text("seek_frame", frame=37)
        assert state["frame"] == 37 and state["presented_frame"] == 37
        client.text("set_compare", mode="tiles")
        for frame, color in ((3, (255, 0, 255)), (37, (0, 255, 0)), (3, (255, 0, 255))):
            capture(client, frame, color)
        assert client.call("capture_viewport", {"frame": "bad"}).get("isError")
        state = client.text("add_media", paths=[str(media / "reference24.mp4")])
        assert len(state["clips"]) == 3 and state["dirty"]
        assert client.call("open_project", {"path": str(project)}).get("isError")
        assert len(client.text("get_state")["clips"]) == 3
    finally:
        try:
            client.close()
        finally:
            if app is not None:
                app.kill()
                app.wait(timeout=10)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="fv-mcp-", dir=None if os.name == "nt" else "/tmp") as folder:
        run(sys.argv[1], sys.argv[2], Path(sys.argv[3]).resolve(), Path(folder), "--native" in sys.argv[4:])
