"""Run against a dedicated unfolded iPhone Duo simulator: python3 tests/ios_mirror_test.py SIMULATOR_UUID VIDEO.mp4"""
import argparse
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
import zlib

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / "exchange"), str(ROOT / "tools")]
from frameviewer_review import BLOCK, RAW, pack_review, send_review
from review_sdk_test import manifest
from server import Exchange
import storage
from storage import Spool


def check_originals(package, originals):
    document, start = manifest(package)
    assets = document["assets"]
    assert len(assets) == len(originals)
    with package.open("rb") as body:
        body.seek(start)
        for asset, path in zip(assets, originals):
            assert asset["name"] == path.name and asset["bytes"] == path.stat().st_size
            remaining = asset["bytes"]
            digest = hashlib.sha256()
            with path.open("rb") as source:
                while remaining:
                    length, = struct.unpack("<I", body.read(4))
                    encoded = body.read(length & ~RAW)
                    data = encoded if length & RAW else zlib.decompress(encoded)
                    assert len(data) == min(remaining, BLOCK) and data == source.read(len(data))
                    digest.update(data)
                    remaining -= len(data)
                assert not source.read(1) and body.read(32) == digest.digest()
        assert not body.read(1)


def collect_screens(simulator, folder):
    for signal in folder.glob("*.signal"):
        direction = {"rotate-portrait": "portrait", "restore-landscape": "landscape"}.get(signal.stem)
        if direction:
            print(f"Rotate the fully-open Duo inner display to {direction}. Current {signal.read_text()}.", flush=True)
            signal.rename(signal.with_suffix(".ready"))
    for request in folder.glob("*.capture"):
        if request.stem not in {"Connect", "Mirror", "Annotation", "InspectorCollapsed", "Receipt", "OfflineProject", "PortraitWorkspace"}:
            raise ValueError("Unknown simulator capture")
        image = request.with_suffix(".partial.png")
        subprocess.run(["xcrun", "simctl", "io", simulator, "screenshot", "--display=primary-1", image],
                       stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, check=True, timeout=8)
        with image.open("rb") as stream:
            header = stream.read(24)
        assert header.startswith(b"\x89PNG\r\n\x1a\n") and sorted(struct.unpack(">II", header[16:])) == [2007, 2853]
        image.replace(request.with_suffix(".png"))
        request.unlink()


def run(simulator, originals, work, derived, result, arrivals, portrait):
    # XCTest abbreviates long input in console activities. The visible prefix is public.
    token = "frameviewer-simulator-fixture-" + secrets.token_hex(16)
    target = "192.0.2.41"
    fixture_id = secrets.token_hex(8)
    capture_name = "FrameViewer-Duo-" + fixture_id
    # Distinct bundle IDs give each run real, empty preferences, Keychain access group and file containers.
    bundle_prefix = "local.frameviewer.fixture" + fixture_id
    runner_bundle = bundle_prefix + ".FrameViewerMobileUITests.xctrunner"
    app_bundle = bundle_prefix + ".FrameViewerMobile"
    capture_path = None
    first_page = threading.Event()

    class FixtureSpool(Spool):
        def mirror(self, peer, before=None):
            page = super().mirror(peer, before)
            if arrivals and peer == target and before is None and not first_page.is_set():
                page["reviews"][0]["sha256"] = "0" * 64
                first_page.set()
            return page

    if arrivals:
        storage.MIRROR_PAGE_SIZE = 2
    spool = FixtureSpool(work / "spool", 1 << 32)
    def start_server(port):
        server = Exchange(("127.0.0.1", port), spool, hashlib.sha256(token.encode("ascii")).digest())
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        return server, thread

    server, thread = start_server(0)
    origin = "http://127.0.0.1:" + str(server.server_port)
    try:
        path = work / "motion.frameviewpkg"
        pack_review(originals, path, title="弹跳练习 · 动势与落点", note="Foot contact", fps=24)
        older = [send_review(path, origin, target, token, title=title)
                 for title in ("转身练习 · 第一版", "重心过渡 · 阻尼对照")]
        original = send_review(path, origin, target, token, title="弹跳练习 · 动势与落点")
        other_target_id = send_review(path, origin, "192.0.2.42", token, title="另一台审阅机 · 已下载")
        submitted = spool.targeted(target, original)["created"]
        args = ["xcodebuild", "test", "-project", str(ROOT / "ios/FrameViewerMobile.xcodeproj"),
                "-scheme", "FrameViewerMobile", "-destination", "platform=iOS Simulator,id=" + simulator,
                "-parallel-testing-enabled", "NO", "-derivedDataPath", str(derived),
                "-resultBundlePath", str(result), "ONLY_ACTIVE_ARCH=YES",
                "PRODUCT_BUNDLE_IDENTIFIER=" + bundle_prefix + ".$(TARGET_NAME)"]
        env = dict(os.environ, TEST_RUNNER_FV_TEST_ORIGIN=origin, TEST_RUNNER_FV_TEST_TOKEN=token,
                   TEST_RUNNER_FV_TEST_ID=original, TEST_RUNNER_FV_TEST_OLDER=older[0],
                   TEST_RUNNER_FV_TEST_OTHER_TARGET_ID=other_target_id,
                   TEST_RUNNER_FV_TEST_SUBMITTED=str(submitted), TEST_RUNNER_FV_TEST_CAPTURE=capture_name,
                   TEST_RUNNER_FV_TEST_PORTRAIT="1" if portrait else "0",
                   TEST_RUNNER_FV_TEST_ARRIVALS="1" if arrivals else "0")
        with subprocess.Popen(args, env=env) as process:
            deadline = time.monotonic() + 480
            offline = False
            added = False
            next_lookup = 0
            while process.poll() is None:
                if time.monotonic() > deadline:
                    process.terminate()
                    raise TimeoutError("Simulator test exceeded eight minutes")
                if capture_path is None or not capture_path.exists():
                    if time.monotonic() >= next_lookup:
                        runner = subprocess.run(
                            ["xcrun", "simctl", "get_app_container", simulator, runner_bundle, "data"],
                            stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
                        if not runner.returncode:
                            capture_path = Path(runner.stdout.strip()) / "Documents" / capture_name
                        next_lookup = time.monotonic() + 1
                if capture_path is not None and capture_path.is_dir():
                    collect_screens(simulator, capture_path)
                    resume = capture_path / "resume-exchange"
                    if resume.exists():
                        server, thread = start_server(server.server_port)
                        resume.rename(capture_path / "exchange-online")
                if arrivals and first_page.is_set() and not added:
                    send_review(path, origin, target, token, title="补交 · 落点调整")
                    added = True
                if not offline and spool.mirror("127.0.0.1")["reviews"]:
                    # The next launch opens the persisted copy with the exchange offline.
                    server.shutdown()
                    server.server_close()
                    thread.join()
                    offline = True
                time.sleep(.15)
            if process.returncode:
                raise subprocess.CalledProcessError(process.returncode, args)
        receipt, = spool.mirror("127.0.0.1")["reviews"]
        assert receipt["title"] == "Mobile QA Return" and submitted <= receipt["submitted_at"] <= time.time() + 1
        assert spool.targeted(target, original)["state"] == "queued", "Mirroring must preserve the desktop queue"
        replied = spool.blob(receipt["review_id"])
        assert hashlib.sha256(replied.read_bytes()).hexdigest() == receipt["sha256"]
        document, _ = manifest(replied)
        scene = document["scene"]
        speed = scene["playback_speed"]
        assert scene["version"] == 4
        assert speed["global"] == 2
        single, selection = speed["ranges"]
        assert single == {"first": 0, "last": 0, "rate": 0.5}
        assert 0 < selection["first"] < selection["last"] and selection["rate"] == 2.25
        assert scene["metadata"]["note"] == "Foot contact" and scene["fps"] == 24
        assert len(scene["clips"]) == len(originals) and scene["mode"] == int(len(originals) > 1)
        assert any(any(len(stroke["points"]) >= 4 for stroke in frame["strokes"])
                   and any(text["text"] == "Timing note" for text in frame.get("texts", []))
                   for frame in scene["annotations"]["frames"])
        check_originals(replied, originals)
        print("PASS: iOS mirror, offline reopen, frame step, global / local speeds, pen, text and returned media bytes")
    finally:
        for bundle in (runner_bundle, app_bundle):
            subprocess.run(["xcrun", "simctl", "uninstall", simulator, bundle],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        server.shutdown()
        server.server_close()
        thread.join()
        spool.close()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("simulator", help="UUID of a dedicated unfolded iPhone Duo simulator")
    parser.add_argument("video", type=Path, help="Short local AVFoundation-compatible video")
    parser.add_argument("--reference", type=Path, help="Optional second movie for comparing mixed source frame rates.")
    parser.add_argument("--derived-data", type=Path)
    parser.add_argument("--result", type=Path)
    parser.add_argument("--manual-portrait", action="store_true",
                        help="Follow the terminal prompts to rotate the fully-open Duo inner display and restore it.")
    parser.add_argument("--check-arrivals", action="store_true",
                        help="Also exercise automatic refresh, pagination, and an incorrect advertised SHA-256.")
    options = parser.parse_args()
    devices = json.loads(subprocess.check_output(["xcrun", "simctl", "list", "devices", "available", "-j"]))["devices"]
    if not any(d["udid"] == options.simulator and d["deviceTypeIdentifier"].endswith(".iPhone-Duo")
               for group in devices.values() for d in group):
        parser.error("Choose an available iPhone Duo simulator UUID and unfold its inner display.")
    with tempfile.TemporaryDirectory(prefix="frameviewer-ios-") as folder:
        work = Path(folder)
        run(options.simulator, [p.resolve() for p in (options.video, options.reference) if p], work,
            options.derived_data or work / "build", options.result or work / "mirror.xcresult", options.check_arrivals, options.manual_portrait)
