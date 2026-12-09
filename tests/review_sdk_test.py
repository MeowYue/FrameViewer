"""Verify public Python package output against FrameViewer's independent C++ inbox/scene readers."""
import copy
import hashlib
import json
import os
from pathlib import Path
import random
import secrets
import struct
import subprocess
import sys
import tempfile
import time

from mcp_protocol_test import Client

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from frameviewer_review import BLOCK, RAW, pack_review


def manifest(package):
    with package.open("rb") as source:
        magic, version, length = struct.unpack("<8sII", source.read(16))
        assert (magic, version) == (b"FVPK\r\n\x1a\n", 1)
        text = source.read(length)
        assert source.read(32) == hashlib.sha256(text).digest()
        return json.loads(text), source.tell()


def run(player, work):
    # Agents may copy just the skill folder from GitHub without the repository or a ZIP.
    skill = ROOT / "skills/frameviewer-publish-review"
    assert (skill / "scripts/frameviewer_review.py").read_bytes() == (ROOT / "tools/frameviewer_review.py").read_bytes(), (
        "Refresh the standalone copy using scripts/package-publish-skill.py --sync-client")
    video = work / "重复素材.y4m"
    # The first 1 MiB is stored raw; the remaining half frame is highly compressible.
    video.write_bytes(b"YUV4MPEG2 W1024 H1024 F60:1 Ip A1:1 C420jpeg\nFRAME\n"
                      + random.Random(31).randbytes(BLOCK) + bytes(BLOCK // 2))
    quick = work / "quick.frameviewpkg"
    subprocess.run([sys.executable, str(ROOT / "tools/frameviewer_review.py"), "pack", str(video),
                    str(video), "-o", str(quick), "--fps", "59.94", "--title", "Timing",
                    "--note", "注意肩部\n延后两帧 🎬"], check=True)
    data, start = manifest(quick)
    assert data["assets"] == [{"name": video.name, "bytes": video.stat().st_size}]
    assert data["scene"]["fps"] == 59.94 and data["scene"]["title"] == "Timing"
    assert data["scene"]["metadata"]["note"] == "注意肩部\n延后两帧 🎬"
    assert data["scene"]["clips"] == [{"path": "media/0/" + video.name}] * 2
    with quick.open("rb") as source:
        source.seek(start)
        word, = struct.unpack("<I", source.read(4))
        assert word == RAW | BLOCK, "first block must exercise raw storage"
        source.seek(BLOCK, 1)
        assert 0 < struct.unpack("<I", source.read(4))[0] < BLOCK // 2, "second block must exercise zlib"

    stored = pack_review(video, work / "stored.frameviewpkg", store=True)
    _, first_block = manifest(stored)
    with stored.open("rb") as source:
        source.seek(first_block + 4 + BLOCK)
        assert struct.unpack("<I", source.read(4))[0] == RAW | (video.stat().st_size - BLOCK)

    # Reference vector published in the format specification.
    empty = work / "empty.frameview"
    empty.write_text('{"format":"FrameViewer","version":1,"clips":[]}', encoding="utf-8")
    packed_empty = pack_review(empty, work / "empty.frameviewpkg")
    assert hashlib.sha256(packed_empty.read_bytes()).hexdigest() == (
        "e486e55ae9e73550fa6cc46b67ac01cd88c20899dcdd5f8063ab567a47262f88")
    plain = {"format": "FrameViewer", "version": 4, "clips": [], "playback_speed": {"global": 2, "ranges": []}}
    empty.write_text(json.dumps(plain), encoding="utf-8")
    assert manifest(pack_review(empty, packed_empty))[0]["scene"] == plain
    plain["playback_speed"]["global"] = 1
    empty.write_text(json.dumps(plain), encoding="utf-8")
    assert manifest(pack_review(empty, packed_empty))[0]["scene"]["version"] == 1

    scene = copy.deepcopy(data["scene"])
    scene["version"] = 3
    scene["clips"][0].update(path=video.name, crop=[2, 0, 1, 2], transform={"x": -.2, "scale": .75})
    scene["clips"][1]["path"] = video.name
    scene["playback_speed"] = {"global": 1.25, "ranges": [
        {"first": -4, "last": -1, "rate": 2}, {"first": 0, "last": 0, "rate": .5}]}
    scene["annotations"] = {
        "color": "#ffffffff", "width": 3, "before": 2, "after": 1, "fade": True, "ghosting": True,
        "referenceSize": [800, 600], "frames": [{"frame": 0,
            "strokes": [{"color": "#ffaabbcc", "width": .125, "points": [1, 2, 3, 4]}],
            "texts": [{"index": 0, "color": "#ff9988aa", "x": 1, "y": 9, "font_size": 23, "text": "起势\n🖐"}]}]}
    document = work / "场景.frameview"
    document.write_text(json.dumps(scene, ensure_ascii=False), encoding="utf-8")
    packed = pack_review(document, work / "editorial.frameviewpkg")
    expected = copy.deepcopy(scene)
    expected["version"] = 4
    for clip in expected["clips"]:
        clip["path"] = "media/0/" + video.name
    assert manifest(packed)[0]["scene"] == expected
    saved_digest = hashlib.sha256(packed.read_bytes()).digest()
    bad = copy.deepcopy(scene)
    bad["playback_speed"]["ranges"][1]["first"] = -1   # First range includes this frame.
    document.write_text(json.dumps(bad, ensure_ascii=False), encoding="utf-8")
    try:
        pack_review(document, packed)
    except ValueError as error:
        assert "overlap" in str(error)
    else:
        raise AssertionError("Python packer accepted overlapping playback speed ranges")
    assert hashlib.sha256(packed.read_bytes()).digest() == saved_digest

    ready = work / "ready.json"
    token = secrets.token_urlsafe(32)
    env = {**os.environ, "QT_QPA_PLATFORM": "offscreen", "FRAMEVIEWER_SOFTWARE_RENDER": "1",
           "FRAMEVIEWER_MCP_BIND": "127.0.0.1", "FRAMEVIEWER_MCP_PORT": "0", "FRAMEVIEWER_MCP_TOKEN": token,
           "FRAMEVIEWER_PROFILE_DIR": str(work / "profile"), "FRAMEVIEWER_INBOX_DIR": str(work / "inbox"),
           "FRAMEVIEWER_MCP_READY_FILE": str(ready), "FRAMEVIEWER_LOG_DIR": str(work / "logs")}
    app = subprocess.Popen([player], env=env)
    try:
        deadline = time.monotonic() + 30
        while not ready.exists():
            assert app.poll() is None and time.monotonic() < deadline, "Player HTTP endpoint failed to start."
            time.sleep(.05)
        host = json.loads(ready.read_bytes())
        assert host["pid"] == app.pid
        client = Client(host["port"], token)
        size = packed.stat().st_size
        slot = client.text("submit_review", title="Python 送审", size_bytes=size)
        with packed.open("rb") as body:
            status, reply = client.request("PUT", slot["upload_path"], body, {
                "Authorization": "Bearer " + token, "Content-Type": "application/octet-stream",
                "Content-Length": str(size)})
        assert status == 201 and reply["review_id"] == slot["review_id"]
        received = work / "inbox" / slot["review_id"]
        local = next(received.glob("*.frameview"))
        assert json.loads(local.read_bytes()) == expected
        state = client.text("open_project", path=str(local))
        assert state["fps"] == 59.94 and len(state["clips"]) == 2
        assert state["playback_speed"] == scene["playback_speed"] and state["effective_playback_rate"] == .625
        assert state["clips"][0]["transform"]["scale_percent"] == 75
        assert Path(state["clips"][0]["path"]).read_bytes() == video.read_bytes()
        notes = client.text("list_annotations")
        assert notes["frames"] == [{"frame": 0, "stroke_count": 1, "text_count": 1}]
    finally:
        app.kill()
        app.wait(timeout=10)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="fv-sdk-") as folder:
        run(str(Path(sys.argv[1]).resolve()), Path(folder))
