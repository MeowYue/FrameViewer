"""Ship reviews between independent processes, including an offline receiver and an exchange restart."""
import base64
from contextlib import ExitStack, contextmanager
import json
import math
import os
from pathlib import Path
import secrets
import subprocess
import sys
import tempfile
import time
from urllib.parse import urlsplit
import uuid

from mcp_protocol_test import Client, inspect_png, write_ramp

ROOT = Path(__file__).resolve().parents[1]
RESOURCES = {"format": "docs/review-package.md", "schema": "docs/review-package.schema.json",
             "python": "tools/frameviewer_review.py"}


def wait_for(check, description, seconds=35):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        result = check()
        if result:
            return result
        time.sleep(.08)
    raise AssertionError(description)


@contextmanager
def process(args, env, **options):
    app = subprocess.Popen(args, env=env, **options)
    try:
        yield app
    finally:
        app.terminate()
        try:
            app.wait(timeout=8)
        except subprocess.TimeoutExpired:
            app.kill()
            app.wait(timeout=5)
        if app.stdout:
            app.stdout.close()


@contextmanager
def exchange(folder, token, port=0):
    env = dict(os.environ, FRAMEVIEWER_EXCHANGE_TOKEN=token)
    cmd = [sys.executable, "-u", str(ROOT / "exchange/server.py"), "--bind", "127.0.0.1", "--port", str(port),
           "--data-dir", str(folder)]
    with process(cmd, env, stdout=subprocess.PIPE, text=True) as relay:
        line = relay.stdout.readline()
        assert line.startswith("FrameViewer Exchange serving "), line
        yield Client(urlsplit(line.split()[-1]).port, token)


@contextmanager
def player(executable, root, relay=None):
    root.mkdir(exist_ok=True)
    token = secrets.token_urlsafe(32)
    ready = root / "ready.json"
    ready.unlink(missing_ok=True)
    env = {k: v for k, v in os.environ.items() if not k.startswith("FRAMEVIEWER_")}
    # Source builds can run headless; a deployed Mac bundle ships Cocoa.
    env.update(QT_QPA_PLATFORM=env.get("QT_QPA_PLATFORM", "offscreen"), FRAMEVIEWER_SOFTWARE_RENDER="1",
               FRAMEVIEWER_PROFILE_DIR=str(root / "profile"), FRAMEVIEWER_INBOX_DIR=str(root / "inbox"),
               FRAMEVIEWER_LOG_DIR=str(root / "logs"), FRAMEVIEWER_MCP_BIND="127.0.0.1", FRAMEVIEWER_MCP_PORT="0",
               FRAMEVIEWER_MCP_TOKEN=token, FRAMEVIEWER_MCP_READY_FILE=str(ready))
    if relay:
        env.update(FRAMEVIEWER_EXCHANGE_URL=f"http://127.0.0.1:{relay.port}", FRAMEVIEWER_EXCHANGE_TOKEN=relay.token,
                   FRAMEVIEWER_EXCHANGE_NAME="分镜审阅 🐈")
    with process([executable], env) as app:
        wait_for(ready.is_file, "Player did not open its MCP port")
        server = json.loads(ready.read_bytes())
        assert server["pid"] == app.pid
        yield Client(server["port"], token)


def verify_kit(client):
    uris = {item["uri"] for item in client.rpc("resources/list")["result"]["resources"]}
    for part, file in RESOURCES.items():
        uri = "frameviewer://review/" + part
        assert uri in uris
        text = (ROOT / file).read_text(encoding="utf-8")
        assert client.rpc("resources/read", {"uri": uri})["result"]["contents"][0]["text"] == text
        assert client.call("get_review_kit", {"part": part})["content"][0]["text"] == text
    assert client.call("get_review_kit", {"part": "missing"}).get("isError")
    assert client.rpc("resources/read", {"uri": "frameviewer://review/missing"})["error"]["code"] == -32002


def statuses(relay):
    code, body = relay.request("GET", "/v1/status", None, {"Authorization": "Bearer " + relay.token})
    assert code == 200
    return {r["review_id"]: r["status"] for r in body["reviews"]}


def check_live_feedback(reviewer, project, tab, exchange_token):
    authored = project.read_bytes()
    frame = 6

    def capture(client, tab_id):
        reply = client.call("capture_viewport", {"frame": frame, "tab_id": tab_id,
                                                "max_width": 192, "grease_pencil": "separate"})
        assert not reply.get("isError"), reply
        meta, image = reply["content"]
        assert meta["type"] == "text" and image["mimeType"] == "image/png"
        return json.loads(meta["text"]), base64.b64decode(image["data"], validate=True)

    wait_for(lambda: reviewer.text("get_state", tab_id=tab)["clips"][0]["ready"], "Review media not ready")
    _, original = capture(reviewer, tab)
    w, h, _ = inspect_png(original)
    common = dict(frame=frame, tab_id=tab, image_width=w, image_height=h)
    points = [w // 4, h // 3, w // 2, h // 2]
    note = "肩膀晚两帧 ↗\n保持弧线 🐈"
    reviewer.text("add_stroke_annotation", **common, points=points, color="#ff00ff", width=4)
    reviewer.text("add_text_annotation", **common, x=5, y=8, text=note)

    wrong = Client(reviewer.port, exchange_token)
    code, _ = wrong.send({"jsonrpc": "2.0", "id": 1, "method": "tools/call", "params": {"name": "list_tabs"}})
    assert code == 401
    maker = Client(reviewer.port, reviewer.token)
    tabs = maker.text("list_tabs")["tabs"]
    received, = [item for item in tabs if item["name"] == "镜头复核"]
    assert received["tab_id"] == tab and received["dirty"]
    assert maker.text("list_annotations", tab_id=received["tab_id"])["frames"] == [
        {"frame": frame, "stroke_count": 1, "text_count": 1}]
    meta, clean = capture(maker, received["tab_id"])
    pencil = meta["grease_pencil"]
    assert meta["tab_id"] == tab and meta["frame"] == frame and clean == original
    assert pencil["mode"] == "separate" and pencil["has_strokes"] and pencil["has_text"]
    layer, = pencil["layers"]
    assert layer["frame"] == frame and layer["texts"][0]["text"] == note
    stroke, = layer["strokes"]
    transform = pencil["reference_to_image"]
    assert len(stroke["points"]) == len(points) and stroke["color"] == "#ffff00ff"
    for index, (value, expected) in enumerate(zip(stroke["points"], points)):
        axis = "xy"[index % 2]
        actual = value * transform["scale_" + axis] + transform["offset_" + axis]
        assert math.isclose(actual, expected, abs_tol=1e-6)
    assert project.read_bytes() == authored


def run(executable, work):
    token = secrets.token_urlsafe(32)
    movie = work / "镜头.y4m"
    write_ramp(movie, 24, 30)
    with exchange(work / "relay", token) as relay, player(executable, work / "source") as sender:
        verify_kit(sender)
        verify_kit(relay)
        port = relay.port
        addr = f"127.0.0.1:{port}"
        with player(executable, work / "destination", relay) as recipient:
            named = wait_for(lambda: [r for r in relay.text("list_receivers")["receivers"] if r["receiver_id"]],
                             "Receiver did not register its name")[0]
            assert named["display_name"] == "分镜审阅 🐈" and named["online"]
            assert named["receiver_id"] == recipient.text("list_receivers")["receivers"][0]["receiver_id"]
        listed = sender.text("list_receivers", server_ip=addr, server_token=token)["receivers"]
        assert [r["receiver_id"] for r in listed] == [named["receiver_id"]]
        assert sender.call("list_receivers", {"server_ip": addr, "server_token": "wrong"}).get("isError")
        sender.text("add_media", paths=[str(movie)])
        sender.text("rename_tab", name="镜头复核")
        tab = sender.text("get_state")["tab_id"]
        package_note = "请检查重心转换。\n第 16 帧 <hold> 🐈"
        sender_args = {"server_ip": addr, "target_id": named["receiver_id"], "tab_id": tab,
                       "note": package_note, "request_id": str(uuid.uuid4())}
        assert sender.call("send_review", {**sender_args, "server_token": "incorrect"}).get("isError")
        for invalid in (12, "🐈" * 2048 + "x"):
            bad = sender.call("send_review", {**sender_args, "server_token": token, "note": invalid})
            assert bad.get("isError") and "note" in bad["content"][0]["text"]
        result = sender.text("send_review", **sender_args, server_token=token)
        review_id = result["review_id"]
        assert result["status"] == "queued" and result["request_id"] == sender_args["request_id"]
        assert sender.text("send_review", **sender_args, server_token=token)["review_id"] == review_id
        state = sender.text("get_state")
        assert state["tab_id"] == tab and state["dirty"] and not state["project"] and state["project_note"] == ""

        # Exercise the client source obtained through MCP, in an empty directory outside the repository.
        script = work / "downloaded_client.py"
        script.write_text(relay.call("get_review_kit", {"part":"python"})["content"][0]["text"], encoding="utf-8")
        package = work / "另一份.frameviewpkg"
        subprocess.run([sys.executable, str(script), "pack", str(movie), "-o", str(package)],
                       cwd=work, check=True, stdout=subprocess.DEVNULL, timeout=25)
        subprocess.run([sys.executable, str(script), "send", str(package), "--server", addr, "--target", "192.0.2.33"],
                       cwd=work, env=dict(os.environ, FRAMEVIEWER_EXCHANGE_TOKEN=token),
                       check=True, stdout=subprocess.DEVNULL, timeout=25)
        env = dict(os.environ, FRAMEVIEWER_EXCHANGE_TOKEN=token)
        def cli(*args, check=True):
            return subprocess.run([sys.executable, str(script), *args, "--server", addr], cwd=work,
                                  env=env, check=check, capture_output=True, timeout=25)
        choices = json.loads(cli("receivers").stdout)["receivers"]
        assert [r["receiver_id"] for r in choices] == [named["receiver_id"]]
        assert cli("send", str(package), "--target-name", "missing", check=False).returncode
        assert json.loads(cli("send", str(package), "--target-name", named["display_name"],
                              "--title", "另一份").stdout)["review_id"]
        duplicate_id = str(uuid.uuid4())
        code, _ = relay.request("GET", "/v1/whoami", None, {"Authorization": "Bearer " + token,
            "FrameViewer-Receiver-Id": duplicate_id,
            "FrameViewer-Receiver-Name": base64.b64encode(named["display_name"].encode()).decode()})
        assert code == 200
        ambiguous = cli("send", str(package), "--target-name", named["display_name"], check=False)
        assert ambiguous.returncode and b"--target-id" in ambiguous.stderr
        other = json.loads(cli("send", str(package), "--target-id", duplicate_id).stdout)["review_id"]
        queued_before = statuses(relay)
    with ExitStack() as desktop:
        with exchange(work / "relay", token, port) as restarted:
            assert statuses(restarted) == queued_before and all(s == "queued" for s in queued_before.values())
            headers = {"Authorization": "Bearer " + token,
                       "FrameViewer-Receiver-Id": named["receiver_id"],
                       "FrameViewer-Receiver-Name": base64.b64encode(named["display_name"].encode()).decode()}
            assert restarted.request("GET", "/v1/inbox/next", None, {"Authorization": "Bearer " + token})[0] == 204
            code, queued = restarted.request("GET", "/v1/inbox/next", None, headers)
            assert code == 200 and queued["review_id"] == review_id and queued["submitted_at"] > 0
            receiver = desktop.enter_context(player(executable, work / "destination", restarted))
            wait_for(lambda: statuses(restarted).get(review_id) == "delivered", "Receiver did not confirm storage")
            assert statuses(restarted)[other] == "queued"
            idle = receiver.text("list_tabs")
            assert len(idle["tabs"]) == 1 and idle["tabs"][0]["clip_count"] == 0
            receipt_file, = [p for p in (work / "destination/inbox").glob("*/receipt.json")
                             if json.loads(p.read_bytes())["exchange_id"] == review_id]
            receipt = json.loads(receipt_file.read_bytes())
            assert receipt["exchange_id"] == review_id and receipt["unread"]
            assert receipt["submitted_at"] == queued["submitted_at"]
            project, = receipt_file.parent.glob("*.frameview")
            opened = receiver.text("open_project", path=str(project))
            assert opened["name"] == "镜头复核" and opened["project_note"] == package_note
            assert json.loads(project.read_bytes())["metadata"]["note"] == package_note
            assert Path(opened["clips"][0]["path"]).read_bytes() == movie.read_bytes()
            # Saved credentials may only be reused for the configured origin.
            denied = receiver.call("send_review", {"server_ip":"127.0.0.1:1", "target_ip":"127.0.0.1"})
            assert denied.get("isError") and "token" in denied["content"][0]["text"].lower()
        # The exchange has exited; the reviewer and maker both talk directly to the open desktop.
        check_live_feedback(receiver, project, opened["tab_id"], token)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="fv-exchange-") as path:
        run(str(Path(sys.argv[1]).resolve()), Path(path).resolve())
