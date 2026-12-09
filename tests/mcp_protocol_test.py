"""Exercise the packaged protocol with a real player, real video and pixel-checked annotations."""
from mcp_annotations import check_annotation_tools
from single_instance import check_single_instance

import base64
import http.client
import json
import os
from pathlib import Path
import secrets
import struct
import subprocess
import sys
import tempfile
import time
import zlib


RAMP_SPEED = {"global": 2, "ranges": [{"first": 3, "last": 5, "rate": .25}, {"first": 37, "last": 37, "rate": 1.5}]}


class Client:
    def __init__(self, port, token):
        self.port = port
        self.token = token
        self.number = 0

    def request(self, method, path, body, headers):
        conn = http.client.HTTPConnection("127.0.0.1", self.port, timeout=45)
        try:
            conn.request(method, path, body=body, headers=headers)
            response = conn.getresponse()
            data = response.read()
            return response.status, json.loads(data) if data else None
        finally:
            conn.close()

    def send(self, message, headers=None):
        fields = {"Authorization": "Bearer " + self.token, "Content-Type": "application/json",
                  "Accept": "application/json, text/event-stream"}
        params = message.get("params", {})
        version = params.get("_meta", {}).get("io.modelcontextprotocol/protocolVersion")
        if version:
            fields.update({"MCP-Protocol-Version": version, "Mcp-Method": message["method"]})
            if message["method"] == "tools/call":
                fields["Mcp-Name"] = params["name"]
        fields.update(headers or {})
        return self.request("POST", "/mcp", json.dumps(message).encode(), fields)

    def rpc(self, method, params=None):
        self.number += 1
        status, reply = self.send({"jsonrpc": "2.0", "id": self.number, "method": method, "params": params or {}})
        assert status == 200 and reply["jsonrpc"] == "2.0" and reply["id"] == self.number, (status, reply)
        return reply

    def call(self, tool, arguments=None):
        return self.rpc("tools/call", {"name": tool, "arguments": arguments or {}})["result"]

    def text(self, tool, **arguments):
        result = self.call(tool, arguments)
        assert not result.get("isError"), result
        return json.loads(result["content"][0]["text"])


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


def check_color(actual, expected):
    assert max(abs(a - b) for a, b in zip(actual, expected)) < 4, (actual, expected)


def capture(client, frame, mode=None, max_width=256, *, swapped=False, tab_id=None, speed=RAMP_SPEED):
    args = {"frame": frame, "max_width": max_width}
    if tab_id is not None:
        args["tab_id"] = tab_id
    if mode is not None:
        args["grease_pencil"] = mode
    result = client.call("capture_viewport", args)
    assert not result.get("isError"), result
    meta, image = result["content"]
    assert meta["type"] == "text"
    description = json.loads(meta["text"])
    assert tab_id is None or description["tab_id"] == tab_id
    assert description["frame"] == frame and image["type"] == "image"
    assert description["playback_speed"] == speed
    local = next((r["rate"] for r in speed["ranges"] if r["first"] <= frame <= r["last"]), 1)
    assert description["effective_playback_rate"] == speed["global"] * local
    assert image["mimeType"] == "image/png"
    png = base64.b64decode(image["data"], validate=True)
    width, height, pixels = inspect_png(png)
    assert 0 < width <= max_width and (width, height) == (description["width"], description["height"])
    left = round((30 + frame * 24 // 60 - 16) * 255 / 219)
    right = round((145 + frame - 16) * 255 / 219)
    if swapped:
        left, right = right, left
    check_color(pixels[0], (left,) * 3)
    check_color(pixels[2], (right,) * 3)
    pencil = description["grease_pencil"]
    assert pencil["mode"] == (mode or "overlay")
    if mode == "omit":
        assert {"layers", "reference_size", "reference_to_image"}.isdisjoint(pencil)
    elif pencil["reference_size"] is not None:
        assert pencil["reference_size"] == [100, 100]
        transform = pencil["reference_to_image"]
        for axis, extent in (("x", width), ("y", height)):
            scale, offset = transform["scale_" + axis], transform["offset_" + axis]
            assert abs(100 * scale - min(width, height)) <= 1
            assert abs(50 * scale + offset - extent / 2) <= 1
    return pencil, pixels[1], png


def over(background, color, alpha):
    return tuple((1 - alpha) * b + alpha * c for b, c in zip(background, color))


def check_pencil_modes(client, marks):
    magenta, cyan = (255, 0, 255), (0, 255, 255)
    separate, clean_pixel, clean_png = capture(client, 4, "separate", max_width=192)
    assert separate["has_strokes"] is False and separate["has_ghosts"] is True
    # Both neighbors are one tick away. Frame 3 is painted first, then frame 5.
    assert separate["layers"] == [dict(mark, opacity=0.5) for mark in marks[:2]]
    ignored, _, omitted_png = capture(client, 4, "omit", max_width=192)
    assert ignored["has_strokes"] is False and ignored["has_ghosts"] is True
    assert omitted_png == clean_png
    ghosted, ghost_pixel, _ = capture(client, 4, max_width=192)
    assert ghosted["layers"] == separate["layers"]
    # The second stroke also has its own alpha byte, independent of ghost fading.
    check_color(ghost_pixel, over(over(clean_pixel, magenta, 0.5), cyan, 0.5 * 128 / 255))

    current, _, clean_png = capture(client, 3, "separate")
    assert current["has_strokes"] is True and current["has_ghosts"] is True
    layers_at_3 = [dict(marks[3], opacity=0.5), dict(marks[0], opacity=1)]
    assert current["layers"] == layers_at_3
    ignored, _, omitted_png = capture(client, 3, "omit")
    assert ignored["has_strokes"] is True and ignored["has_ghosts"] is True
    assert clean_png == omitted_png
    layers_at_37 = [dict(marks[2], opacity=1)]
    for frame, color, layers in ((3, magenta, layers_at_3), (37, (0, 255, 0), layers_at_37), (3, magenta, layers_at_3)):
        pencil, center, png = capture(client, frame, "overlay")
        assert pencil["layers"] == layers and pencil["has_strokes"] is True
        assert pencil["has_ghosts"] == (frame == 3)
        check_color(center, color)
        if frame == 3:
            assert png != clean_png
    empty, _, _ = capture(client, 0)
    assert empty["has_strokes"] is False and empty["has_ghosts"] is False and empty["layers"] == []
    # A detailed stroke produces a single result over 64 KiB.
    # Compare every coordinate after the text and PNG have both arrived.
    detailed = marks[-1]
    pencil, _, _ = capture(client, detailed["frame"], "separate", max_width=128)
    assert pencil["layers"] == [dict(detailed, opacity=1)]
    assert len(json.dumps(pencil["layers"], separators=(",", ":"))) > 64 * 1024
    for bad_mode in (None, True, "guess"):
        assert client.call("capture_viewport", {"frame": 3, "grease_pencil": bad_mode}).get("isError")
    assert client.call("capture_viewport", {"frame": -100000}).get("isError")
    state = client.text("get_state")
    assert state["frame"] == detailed["frame"] == state["presented_frame"] and not state["dirty"]


def check_transforms(client):
    identity = {"x_percent": 0, "y_percent": 0, "rotation_degrees": 0, "scale_percent": 100,
                "pivot_x_percent": 0, "pivot_y_percent": 0, "pivot_angle_degrees": 0,
                "pivot_anchor_x_percent": 0, "pivot_anchor_y_percent": 0}
    pencil, center, _ = capture(client, 37)
    before = client.text("get_state")
    assert [clip["transform"] for clip in before["clips"]] == [identity, identity]
    assert not before["dirty"] and before["mode"] == "tiles"
    assert client.text("set_transforms", clips=[{"index": 1, "scale_percent": 100}]) == before

    # Even a valid first item must not be applied if a later edit is invalid.
    move = {"index": 0, "x_percent": 50}
    for bad_clips in (None, [], {}, [{"scale_percent": 90}], [{"index": 0}]):
        assert client.call("set_transforms", {"clips": bad_clips}).get("isError"), bad_clips
    bad_items = [
        move, {"index": 2, "x_percent": 0}, {"index": 0.5, "x_percent": 10},
        {"index": 1, "scale_percent": 0}, {"index": 1, "scale_percent": 10001},
        {"index": 1, "x_percent": 1000001}, {"index": 1, "rotation_degrees": -361},
        {"index": 1, "y_percent": True}, {"index": 1, "scale_percent": "100"}, {"index": 1, "angle": 30},
    ]
    for invalid in bad_items:
        assert client.call("set_transforms", {"clips": [move, invalid]}).get("isError"), invalid
    assert client.text("get_state") == before

    fields = {"y_percent": -12.5, "rotation_degrees": 45, "scale_percent": 75}
    edited = client.text("set_transforms", clips=[{"index": 0, **fields}])
    assert edited["dirty"] and edited["clips"][0]["transform"] == dict(identity, **fields)
    assert edited["clips"][1] == before["clips"][1]
    edited = client.text("set_transforms", clips=[move])
    assert edited["clips"][0]["transform"] == dict(identity, x_percent=50, **fields)

    swapped = client.text("set_transforms", clips=[
        {"index": 0, "y_percent": 0, "rotation_degrees": 360, "scale_percent": 100},
        {"index": 1, "x_percent": -50},
    ])
    assert [c["transform"] for c in swapped["clips"]] == [
        dict(identity, x_percent=50), dict(identity, x_percent=-50)]
    assert client.text("get_state") == swapped
    assert [c["source_frame"] for c in swapped["clips"]] == [c["source_frame"] for c in before["clips"]]
    for key in ("frame", "presented_frame", "mode", "primary", "reference", "mix"):
        assert swapped[key] == before[key], key
    after_pencil, after_center, _ = capture(client, 37, swapped=True)
    assert after_pencil == pencil
    check_color(after_center, center)

    client.text("set_transforms", clips=[{"index": 0, "x_percent": 0}, {"index": 1, "x_percent": 0}])
    capture(client, 37)
    fields = {"pivot_x_percent": -25, "pivot_y_percent": 12.5, "pivot_angle_degrees": 45}
    edited = client.text("set_transforms", clips=[{"index": 0, **fields}])
    assert edited["clips"][0]["transform"] == dict(identity, pivot_anchor_x_percent=-25, pivot_anchor_y_percent=12.5, **fields)
    # A pivot-only edit on a restored clip must not move any sampled video pixels.
    _, after_pivot, _ = capture(client, 37)
    check_color(after_pivot, center)
    client.text("set_transforms", clips=[{"index": 0, **identity}])


def check_tab_workflow(client, folder, original, project, legacy, marks):
    visible = original["tab_id"]
    tabs = client.text("list_tabs")
    assert len(tabs["tabs"]) == 2 and tabs["active_tab_id"] == visible
    assert client.text("open_project", path=str(project))["dirty"]
    assert len(client.text("get_state")["clips"]) == 3
    assert client.call("open_project", {"tab_id": visible, "path": str(legacy)}).get("isError")
    assert client.call("close_tab", {"tab_id": visible}).get("isError")
    expected = sorted((mark["frame"], len(mark["strokes"])) for mark in marks)
    listed = client.text("list_annotations", tab_id=visible)
    assert [(f["frame"], f["stroke_count"]) for f in listed["frames"]] == expected

    background = client.text("new_tab", activate=False)["tab_id"]
    assert client.text("get_state")["tab_id"] == visible
    for bad in (None, 7, "", "no-such-tab"):
        assert client.call("add_media", {"tab_id": bad, "paths": [original["clips"][0]["path"]]}).get("isError")
    assert client.call("switch_tab").get("isError") and client.call("close_tab").get("isError")
    assert client.call("save_project", {"tab_id": background}).get("isError")
    # Read marks and actual pixels from a never-shown tab in the native renderer as well as offscreen.
    copy = folder / "另一版.frameview"
    copy.write_bytes(project.read_bytes())
    client.text("open_project", tab_id=background, path=str(copy))
    pencil, center, _ = capture(client, 3, tab_id=background)
    assert pencil["has_strokes"]
    check_color(center, (255, 0, 255))
    assert client.text("get_state")["frame"] == original["frame"]
    assert client.text("get_state")["tab_id"] == visible

    for index in (-1, 2, 0.5, True):
        assert client.call("remove_media", {"index": index, "tab_id": background}).get("isError")
    removed = client.text("remove_media", index=0, tab_id=background)
    assert removed["dirty"] and [c["path"] for c in removed["clips"]] == [original["clips"][1]["path"]]
    assert Path(original["clips"][0]["path"]).is_file() and original["clips"][0]["path"] != original["clips"][1]["path"]
    assert len(client.text("get_state", tab_id=visible)["clips"]) == 3
    assert client.call("save_project", {"path": str(project), "tab_id": background}).get("isError")
    broken = folder / "invalid.frameview"
    broken.write_text("{}", encoding="utf-8")
    assert client.call("open_project", {"path": str(broken)}).get("isError")
    assert len(client.text("list_tabs")["tabs"]) == 3
    assert client.call("save_project", {"tab_id": background, "path": str(broken)}).get("isError")
    saved = folder / "复核.frameview"
    state = client.text("save_project", tab_id=background, path=str(saved))
    assert not state["dirty"] and Path(state["project"]).resolve() == saved.resolve()
    client.text("seek_frame", frame=12, tab_id=background)
    client.text("save_project", tab_id=background)
    assert json.loads(saved.read_text(encoding="utf-8"))["frame"] == 12
    new_title = "审阅稿 三"
    assert client.text("rename_tab", tab_id=background, name=new_title)["name"] == new_title
    assert client.text("get_state")["tab_id"] == visible
    renamed = client.text("save_project", tab_id=background)
    assert saved.is_file() and Path(renamed["project"]).name == new_title + ".frameview"
    saved = folder / (new_title + ".frameview")
    assert json.loads(saved.read_text(encoding="utf-8"))["title"] == new_title
    assert client.text("close_tab", tab_id=background)["active_tab_id"] == visible
    assert client.call("get_state", {"tab_id": background}).get("isError")
    reopened = client.text("open_project", path=str(saved))
    assert reopened["active"] and reopened["tab_id"] != background and len(reopened["clips"]) == 1
    assert reopened["name"] == new_title
    assert client.text("list_annotations")["frames"] == listed["frames"]
    assert client.text("switch_tab", tab_id=visible)["dirty"]

    # A new render at the same path must replace the pixels in the decoder cache.
    take = client.text("new_tab", activate=False)["tab_id"]
    preview = folder / "playblast.y4m"
    write_ramp(preview, 60, 50)
    client.text("add_media", tab_id=take, paths=[str(preview)])
    def center_gray():
        result = client.call("capture_viewport", {"tab_id": take, "frame": 4, "max_width": 128})
        assert not result.get("isError"), result
        image = base64.b64decode(result["content"][1]["data"])
        return inspect_png(image)[2][1]
    check_color(center_gray(), (44,) * 3)
    write_ramp(preview, 60, 120)
    client.text("reload_media", tab_id=take, index=0)
    check_color(center_gray(), (126,) * 3)
    assert client.text("get_state")["tab_id"] == visible


def check_review_delivery(client, work, source_clip):
    # An MP4 free-space box keeps the movie playable and guarantees a multi-block
    # transfer even when the source is a small, highly compressible test pattern.
    media = work / "delivery.mp4"
    padding = os.urandom(1 << 20)
    media.write_bytes(source_clip.read_bytes() + struct.pack(">I4s", len(padding) + 8, b"free") + padding)
    tabs_before = client.text("list_tabs")["active_tab_id"]
    draft = client.text("new_tab", activate=False)["tab_id"]
    client.text("add_media", tab_id=draft, paths=[str(media)])
    package = work / "发往远端.frameviewpkg"
    client.text("save_project", tab_id=draft, path=str(package))
    size = package.stat().st_size
    assert size > 1 << 20  # Exercise multiple socket reads and multiple archive blocks.
    reservation = client.text("submit_review", title="远端审阅", size_bytes=size)
    path = reservation["upload_path"]
    assert reservation["method"] == "PUT" and path.startswith("/reviews/upload/")
    headers = {"Content-Type": "application/octet-stream", "Content-Length": str(size)}
    assert client.request("PUT", path, b"", headers)[0] == 401
    headers["Authorization"] = "Bearer " + client.token
    with package.open("rb") as contents:
        status, reply = client.request("PUT", path, contents, headers)
    assert status == 201 and reply["review_id"] == reservation["review_id"], (status, reply)
    assert client.text("list_tabs")["active_tab_id"] == tabs_before
    dest = work / "inbox" / reply["review_id"]
    receipt = json.loads((dest / "receipt.json").read_bytes())
    assert receipt["unread"] and receipt["title"] == "远端审阅" and receipt["bytes"] == size
    delivered = client.text("open_project", path=str(next(dest.glob("*.frameview"))))
    restored = Path(delivered["clips"][0]["path"])
    assert restored != media and restored.read_bytes() == media.read_bytes()


def check_still_review(client, work, movie):
    tab = client.text("new_tab", activate=False)["tab_id"]
    plate = work / "美术参考.png"
    def chunk(tag, payload):
        return struct.pack(">I", len(payload)) + tag + payload + struct.pack(">I", zlib.crc32(tag + payload))
    color = bytes((205, 41, 109))
    plate.write_bytes(b"\x89PNG\r\n\x1a\n" +
                      chunk(b"IHDR", struct.pack(">2I5B", 16, 16, 8, 2, 0, 0, 0)) +
                      chunk(b"IDAT", zlib.compress((b"\0" + color * 16) * 16)) + chunk(b"IEND", b""))
    client.text("add_media", tab_id=tab, paths=[str(plate), str(movie)])
    def verify(target):
        for frame in (0, 38, 7):
            result = client.call("capture_viewport", {"tab_id": target, "frame": frame, "max_width": 192})
            assert not result.get("isError"), result
            _, _, pixels = inspect_png(base64.b64decode(result["content"][1]["data"]))
            check_color(pixels[0], tuple(color))
            state = client.text("get_state", tab_id=target)
            still, video = state["clips"]
            assert still["still_image"] and still["frame_count"] == 1 and still["source_frame"] == 0
            assert not video["still_image"] and video["source_frame"] == frame and state["fps"] == 60
    verify(tab)
    pkg = work / "picture-review.frameviewpkg"
    client.text("save_project", tab_id=tab, path=str(pkg))
    client.text("close_tab", tab_id=tab)
    plate.unlink()
    loaded = client.text("open_project", path=str(pkg))
    verify(loaded["tab_id"])


def run(player, media, work, native=False):
    ready = work / "http-ready.json"
    token = secrets.token_urlsafe(32)
    env = {**os.environ, "FRAMEVIEWER_MCP_BIND": "127.0.0.1", "FRAMEVIEWER_MCP_PORT": "0",
           "FRAMEVIEWER_MCP_TOKEN": token, "FRAMEVIEWER_MCP_READY_FILE": str(ready),
           "FRAMEVIEWER_PROFILE_DIR": str(work / "profile"), "FRAMEVIEWER_INBOX_DIR": str(work / "inbox"),
           "FRAMEVIEWER_LOG_DIR": str(work / "logs")}
    if not native:
        env.update(QT_QPA_PLATFORM="offscreen", FRAMEVIEWER_SOFTWARE_RENDER="1")
    app = subprocess.Popen([player], env=env)
    try:
        deadline = time.monotonic() + 25
        while not ready.exists():
            assert app.poll() is None and time.monotonic() < deadline, "Player did not start its HTTP endpoint."
            time.sleep(0.05)
        host = json.loads(ready.read_bytes())
        assert host["pid"] == app.pid
        client = Client(host["port"], token)
        ping = {"jsonrpc": "2.0", "id": 1, "method": "ping"}
        assert client.request("POST", "/mcp", json.dumps(ping), {"Content-Type": "application/json"})[0] == 401
        assert client.send(ping, {"Authorization": "Bearer wrong"})[0] == 401
        assert client.send(ping, {"Origin": "https://unrelated.example"})[0] == 403
        assert client.send(ping, {"Origin": f"http://localhost:{client.port}"})[0] == 200
        modern = {"_meta": {"io.modelcontextprotocol/protocolVersion": "2026-07-28",
                            "io.modelcontextprotocol/clientInfo": {"name": "modern-test", "version": "1"},
                            "io.modelcontextprotocol/clientCapabilities": {}}}
        discovered = client.rpc("server/discover", modern)["result"]
        assert discovered["resultType"] == "complete" and "2026-07-28" in discovered["supportedVersions"]
        info = {"name": "http-test", "version": "1"}
        init = client.rpc("initialize", {"protocolVersion": "2025-11-25", "clientInfo": info, "capabilities": {}})
        assert init["result"]["protocolVersion"] == "2025-11-25"
        assert client.send({"jsonrpc": "2.0", "method": "notifications/initialized"}) == (202, None)
        listing = client.rpc("tools/list")["result"]["tools"]
        names = {t["name"] for t in listing}
        assert {"get_state", "add_media", "open_project", "set_compare", "set_transforms",
                "seek_frame", "capture_viewport", "list_tabs", "new_tab", "switch_tab", "close_tab",
                "remove_media", "reload_media", "save_project", "list_annotations", "rename_tab",
                "add_text_annotation", "add_stroke_annotation", "submit_review", "send_review", "list_receivers", "get_review_kit"} == names
        transform_schema = next(t["inputSchema"] for t in listing if t["name"] == "set_transforms")
        assert transform_schema["required"] == ["clips"]
        item = transform_schema["properties"]["clips"]["items"]
        assert set(item["properties"]) == {"index", "x_percent", "y_percent", "rotation_degrees", "scale_percent",
                                            "pivot_x_percent", "pivot_y_percent", "pivot_angle_degrees",
                                            "pivot_anchor_x_percent", "pivot_anchor_y_percent"}
        schema = next(t["inputSchema"] for t in listing if t["name"] == "capture_viewport")
        pencil_option = schema["properties"]["grease_pencil"]
        assert pencil_option["type"] == "string" and pencil_option["default"] == "overlay"
        assert set(pencil_option["enum"]) == {"overlay", "separate", "omit"}
        assert client.rpc("tools/call", {"name": "unknown"})["error"]["code"] == -32602
        template = json.loads((media / "compare.frameview").read_text(encoding="utf-8"))
        for clip, fps, luma in zip(template["clips"], (24, 60), (30, 145)):
            path = work / f"ramp-{fps}.y4m"
            write_ramp(path, fps, luma)
            clip["path"] = str(path)
        # Older, unannotated projects have no pencil reference coordinate system yet.
        legacy = work / "legacy.frameview"
        legacy.write_text(json.dumps(template), encoding="utf-8")
        legacy_state = client.text("open_project", path=str(legacy))
        default_speed = {"global": 1, "ranges": []}
        assert legacy_state["playback_speed"] == default_speed and legacy_state["effective_playback_rate"] == 1
        empty, _, _ = capture(client, 0, speed=default_speed)
        assert empty["reference_size"] is None and empty["reference_to_image"] is None
        assert empty["layers"] == [] and not empty["has_strokes"] and not empty["has_ghosts"]

        marks = [
            {"frame": 3, "strokes": [{"color": "#ffff00ff", "width": 22, "points": [50, 50]}]},
            {"frame": 5, "strokes": [{"color": "#8000ffff", "width": 12.5, "points": [43.25, 50, 56.5, 50]}]},
            {"frame": 37, "strokes": [{"color": "#ff00ff00", "width": 22, "points": [50, 50]}]},
            {"frame": 2, "strokes": [{"color": "#ffffff00", "width": 13, "points": [50, 50]}]},
        ]
        points = []
        for i in range(6500):
            points.extend((i % 97 + 0.125, i // 97 + 0.375))
        marks.append({"frame": 45, "strokes": [{"color": "#ff123456", "width": 1.25, "points": points}]})
        template.update(version=2, playback_speed=RAMP_SPEED, annotations={"color": "#ffff00ff", "width": 22, "ghosting": True,
                        "fade": True, "before": 1, "after": 1, "referenceSize": [100, 100], "frames": marks})
        project = work / "带标记的对比.frameview"
        project.write_text(json.dumps(template, ensure_ascii=False), encoding="utf-8")
        state = client.text("open_project", path=str(project))
        assert len(state["clips"]) == 2 and Path(state["project"]).resolve() == project.resolve()
        assert client.text("get_state")["playback_speed"] == RAMP_SPEED
        for frame, effective in [(2, 2), (3, .5), (5, .5), (6, 2), (37, 3), (38, 2)]:
            capture(client, frame, "omit")
            assert client.text("get_state")["effective_playback_rate"] == effective
        check_pencil_modes(client, marks)
        check_transforms(client)
        state = client.text("set_compare", mode="wipe", primary=1, reference=0, mix=0.3)
        assert state["mode"] == "wipe" and state["primary"] == 1 and state["reference"] == 0
        assert abs(state["mix"] - 0.3) < 0.01
        state = client.text("seek_frame", frame=37)
        assert state["frame"] == 37 and state["presented_frame"] == 37
        client.text("set_compare", mode="tiles")
        _, center, _ = capture(client, 37)
        check_color(center, (0, 255, 0))
        assert client.call("capture_viewport", {"frame": "bad"}).get("isError")
        state = client.text("add_media", paths=[str(media / "reference24.mp4")])
        assert len(state["clips"]) == 3 and state["dirty"]
        check_tab_workflow(client, work, state, project, legacy, marks)
        check_annotation_tools(client, work, inspect_png)
        check_review_delivery(client, work, media / "frame60.mp4")
        check_single_instance(client, player, env, work, app.pid)
        check_still_review(client, work, media / "frame60.mp4")
    finally:
        app.kill()
        app.wait(timeout=10)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="fv-mcp-", dir=None if os.name == "nt" else "/tmp") as folder:
        run(sys.argv[1], Path(sys.argv[2]).resolve(), Path(folder), "--native" in sys.argv[3:])
