"""Run against a dedicated iPhone simulator: python3 tests/ios_mirror_test.py SIMULATOR_UUID VIDEO.mp4"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import secrets
import subprocess
import sys
import tempfile
import threading
import time

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / "exchange"), str(ROOT / "tools")]
from frameviewer_review import pack_review, send_review
from review_sdk_test import manifest
from ios_package_test import verify_package
from server import Exchange
from storage import Spool


def run(simulator, video, work, derived, result):
    token = secrets.token_hex(12)
    target = "192.0.2.41"
    spool = Spool(work / "spool", 1 << 32)
    server = Exchange(("127.0.0.1", 0), spool, hashlib.sha256(token.encode("ascii")).digest())
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    origin = "http://127.0.0.1:" + str(server.server_port)
    try:
        path = work / "motion.frameviewpkg"
        pack_review([video], path, title="弹跳练习 · 动势与落点", note="Foot contact", fps=24)
        for title in ["转身练习 · 第一版", "重心过渡 · 阻尼对照"]:
            send_review(path, origin, target, token, title=title)
        original = send_review(path, origin, target, token, title="弹跳练习 · 动势与落点")
        # Paste through a user keyboard command so XCTest never logs the bearer as typed text.
        subprocess.run(["xcrun", "simctl", "pbcopy", simulator], input=token, text=True, check=True)
        args = ["xcodebuild", "test", "-project", str(ROOT / "ios/FrameViewerMobile.xcodeproj"),
                "-scheme", "FrameViewerMobile", "-destination", "platform=iOS Simulator,id=" + simulator,
                "-parallel-testing-enabled", "NO", "-derivedDataPath", str(derived),
                "-resultBundlePath", str(result), "ONLY_ACTIVE_ARCH=YES"]
        env = dict(os.environ, TEST_RUNNER_FV_TEST_ORIGIN=origin,
                   TEST_RUNNER_FV_TEST_ID=original)
        with subprocess.Popen(args, env=env) as process:
            deadline = time.monotonic() + 480
            offline = False
            while process.poll() is None:
                if time.monotonic() > deadline:
                    process.terminate()
                    raise TimeoutError("Simulator test exceeded eight minutes")
                if not offline and spool.mirror("127.0.0.1")["reviews"]:
                    # The next launch opens the persisted copy with the exchange offline.
                    server.shutdown()
                    server.server_close()
                    offline = True
                time.sleep(.15)
            if process.returncode:
                raise subprocess.CalledProcessError(process.returncode, args)
        receipt, = spool.mirror("127.0.0.1")["reviews"]
        assert receipt["title"] == "Mobile QA Return"
        assert spool.targeted(target, original)["state"] == "queued", "Mirroring must preserve the desktop queue"
        replied = spool.blob(receipt["review_id"])
        assert hashlib.sha256(replied.read_bytes()).hexdigest() == receipt["sha256"]
        document, _ = manifest(replied)
        scene = document["scene"]
        assert scene["metadata"]["note"] == "Foot contact"
        assert any(frame["strokes"] and any(text["text"] == "Timing note" for text in frame.get("texts", []))
                   for frame in scene["annotations"]["frames"])
        verify_package(replied, document, {video.name: video.read_bytes()})
        print("PASS: iOS mirror, offline reopen, frame step, pen, editable text, return receipt and original media bytes")
    finally:
        subprocess.run(["xcrun", "simctl", "pbcopy", simulator], input=b"", check=True)
        server.shutdown()
        server.server_close()
        thread.join()
        spool.close()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("simulator", help="UUID of a dedicated iOS simulator")
    parser.add_argument("video", type=Path, help="Short local AVFoundation-compatible video")
    parser.add_argument("--derived-data", type=Path)
    parser.add_argument("--result", type=Path)
    options = parser.parse_args()
    devices = json.loads(subprocess.check_output(["xcrun", "simctl", "list", "devices", "available", "-j"]))["devices"]
    assert any(d["udid"] == options.simulator for group in devices.values() for d in group)
    with tempfile.TemporaryDirectory(prefix="frameviewer-ios-") as folder:
        work = Path(folder)
        run(options.simulator, options.video.resolve(), work,
            options.derived_data or work / "build", options.result or work / "mirror.xcresult")
