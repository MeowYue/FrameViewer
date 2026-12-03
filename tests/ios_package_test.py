"""Run with python3 tests/ios_package_test.py on a Mac with xcrun swiftc."""
import copy
import hashlib
import json
from pathlib import Path
import random
import struct
import subprocess
import sys
import tempfile
import zlib

from mcp_protocol_test import write_ramp
from review_sdk_test import manifest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from frameviewer_review import BLOCK, RAW, pack_review


def verify_package(package, expected_manifest, originals):
    """Read independently of Swift and compare every asset byte with the original footage."""
    document, start = manifest(package)
    assert document == expected_manifest, document
    block_types = set()
    with package.open("rb") as source:
        source.seek(start)
        for asset in document["assets"]:
            recovered = bytearray()
            while len(recovered) < asset["bytes"]:
                word, = struct.unpack("<I", source.read(4))
                block = source.read(word & ~RAW)
                if word & RAW:
                    block_types.add("raw")
                else:
                    block_types.add("zlib")
                    inflater = zlib.decompressobj()
                    block = inflater.decompress(block)
                    assert inflater.eof and not inflater.unused_data
                assert len(block) == min(BLOCK, asset["bytes"] - len(recovered))
                recovered.extend(block)
            assert recovered == originals[asset["name"]]
            assert source.read(32) == hashlib.sha256(recovered).digest()
        assert not source.read(1)
    return block_types


def archive_with_manifest(data, document, payload_offset):
    # Recompute the digest so a rejected filename actually reaches path validation.
    raw = json.dumps(document, ensure_ascii=False).encode("utf-8")
    return data[:12] + struct.pack("<I", len(raw)) + raw + hashlib.sha256(raw).digest() + data[payload_offset:]


def run(work):
    harness = work / "package-test"
    subprocess.run(["xcrun", "--sdk", "macosx", "swiftc",
                    ROOT / "ios/FrameViewerMobile/ReviewPackage.swift", ROOT / "tests/ios_package_harness.swift",
                    "-o", harness], check=True, timeout=180)

    def invoke(*args):
        subprocess.run([harness, *args], check=True, timeout=30)

    first, second = work / "走位 A.y4m", work / "参考 B.y4m"
    first.write_bytes(b"YUV4MPEG2 W1024 H1024 F60:1 Ip A1:1 C420jpeg\nFRAME\n"
                      + random.Random(31).randbytes(BLOCK) + bytes(BLOCK // 2))
    write_ramp(second, 24, 10)
    originals = {path.name: path.read_bytes() for path in (first, second)}
    scene = {
        "format": "FrameViewer", "version": 3, "fps": 59.94, "frame": 7, "title": "动作审阅",
        "metadata": {"note": "先看重心变化。\n镜头乙 🐈", "shot": "B-03"}, "futureOption": {"preserve": True},
        "playback_speed": {"global": 1.5, "ranges": [{"first": -1, "last": 20, "rate": 0.5,
                                                     "label": "extended field"}], "custom": "preserved"},
        "clips": [{"path": first.name, "crop": [0, 4, 0, 8], "transform": {"x": -.3, "scale": .75}},
                  {"path": second.name, "in": 2, "out": 48, "offset": 1}],
        "annotations": {"color": "#ff123456", "width": 3, "font_size": 17, "ghosting": True,
                        "before": 1, "after": 2, "fade": True, "referenceSize": [128, 96],
                        "frames": [{"frame": 7, "strokes": [{"color": "#ffaabbcc", "width": 2,
                                                             "points": [3, 5, 10, 30]}],
                                    "texts": [{"index": 0, "x": 3, "y": 8, "font_size": 12,
                                               "color": "#ff223344", "text": "原始意见"}]}]},
    }
    project = work / "原工程.frameview"
    project.write_text(json.dumps(scene, ensure_ascii=False), encoding="utf-8")
    original_doc = project.read_bytes()
    package = pack_review(project, work / "原包.frameviewpkg")
    original_pkg = package.read_bytes()
    expected_scene = copy.deepcopy(scene)
    expected_scene["version"] = 4
    expected_assets = []
    for index, clip in enumerate(expected_scene["clips"]):
        name = clip["path"]
        expected_assets.append({"name": name, "bytes": len(originals[name])})
        clip["path"] = f"media/{index}/{name}"
    original_manifest = {"scene": expected_scene, "assets": expected_assets}
    assert verify_package(package, original_manifest, originals) == {"raw", "zlib"}

    cache = work / "解包缓存"
    invoke("open-and-edit", package, cache)
    for index, asset in enumerate(expected_assets):
        assert (cache / "media" / str(index) / asset["name"]).read_bytes() == originals[asset["name"]]
    output = work / "导出"
    output.mkdir()
    reply = output / "修改后.frameviewpkg"
    # Open the on-disk cache in a fresh process, including the saved annotations.
    invoke("reopen-and-write", cache, reply)
    edited = copy.deepcopy(original_manifest)
    speed = edited["scene"]["playback_speed"]
    speed["global"] = 1.75
    speed["ranges"][0].update(first=-3, rate=0.375)
    speed["ranges"].append({"first": 21, "last": 21, "rate": 2.5})
    marks = edited["scene"]["annotations"]["frames"]
    marks[0]["strokes"][0]["width"] = 5.5
    marks[0]["texts"][0]["text"] = "提前一帧\n↗"
    marks.append({"frame": 18, "strokes": [{"width": 2, "color": "#ff00ff00", "points": [17, 8, 20, 15]}],
                  "texts": [{"index": 1, "x": 20, "y": 13, "color": "#ffffffff",
                             "font_size": 24, "text": "右手落下 🐈"}]})
    verify_package(reply, edited, originals)
    assert json.loads((cache / "manifest.json").read_bytes()) == edited
    # Returning untouched content upgrades speed-bearing drafts even without any annotation edit.
    draft = work / "draft"
    draft.mkdir()
    for i, (version, speed, marks, expected) in enumerate([
        (1, {"global": 2, "ranges": []}, None, 4),
        (4, {"global": 0.75, "ranges": []}, None, 4),
        (4, {"global": 1, "ranges": []}, None, 1),
        (4, {"global": 1, "ranges": []}, dict(scene["annotations"], frames=[]), 2),
        (4, {"global": 1, "ranges": []}, scene["annotations"], 3),
    ]):
        test_scene = {"format": "FrameViewer", "version": version, "clips": [], "playback_speed": speed}
        if marks is not None:
            test_scene["annotations"] = marks
        (draft / "manifest.json").write_text(json.dumps({"scene": test_scene, "assets": []}))
        repacked = work / f"converted-{i}.frameviewpkg"
        invoke("reopen-and-write", draft, repacked)
        test_scene["version"] = expected
        verify_package(repacked, {"scene": test_scene, "assets": []}, {})
    malformed_v4 = {"format": "FrameViewer", "version": 4, "clips": []}
    (draft / "manifest.json").write_text(json.dumps({"scene": malformed_v4, "assets": []}))
    invoke("reject-load", draft)
    assert package.read_bytes() == original_pkg and project.read_bytes() == original_doc
    assert all((work / name).read_bytes() == data for name, data in originals.items())

    # A cancelled export cannot replace an existing file or leave a temporary output.
    cancelled = output / "取消.frameviewpkg"
    invoke("cancel-write", cache, cancelled)
    assert list(output.iterdir()) == [reply]
    rejected = work / "无效包测试"
    rejected.mkdir()
    dest = rejected / "解包"
    invoke("cancel-open", package, dest)
    assert not list(rejected.iterdir())
    invoke("reject-open", package, cache)
    assert json.loads((cache / "manifest.json").read_bytes()) == edited

    _, start = manifest(package)
    variants = {"truncated": original_pkg[:start + 10], "trailing": original_pkg + b"x",
                "manifest-checksum": original_pkg[:start - 1] + bytes([original_pkg[start - 1] ^ 1]) + original_pkg[start:],
                "asset-checksum": original_pkg[:-1] + bytes([original_pkg[-1] ^ 1])}
    for name in ("../escape", "sub\\escape", str(work / "escape"), "CON.mp4", "lpt¹.mov", "COM2 .m4v",
                 "CONIN$.mov", "aux\u007f.m4v", "cafe\u0301.mov", " 前导.mov", "尾部\u00a0"):
        invalid = copy.deepcopy(original_manifest)
        invalid["assets"][0]["name"] = name
        invalid["scene"]["clips"][0]["path"] = "media/0/" + name
        variants["unsafe " + name] = archive_with_manifest(original_pkg, invalid, start)
    mismatched = copy.deepcopy(original_manifest)
    old = original_manifest["scene"]["playback_speed"]["ranges"][0]
    for i, bad in enumerate([None, {"global": 2}, {"global": False, "ranges": []},
                             {"global": 8.01, "ranges": []}, {"global": 1, "ranges": [old, old]},
                             {"global": 1, "ranges": [dict(old, last=-2)]},
                             {"global": 1, "ranges": [dict(old, last=2**31)]},
                             {"global": 1, "ranges": [dict(old, rate=-1)]}]):
        invalid = copy.deepcopy(original_manifest)
        invalid["scene"]["playback_speed"] = bad
        variants[f"invalid speed {i}"] = archive_with_manifest(original_pkg, invalid, start)
    mismatched["assets"][0]["name"] = "café.mov"
    mismatched["scene"]["clips"][0]["path"] = "media/0/cafe\u0301.mov"
    variants["non-NFC clip reference"] = archive_with_manifest(original_pkg, mismatched, start)
    canary = work / "escape"
    canary.write_bytes(b"unchanged")
    malformed = work / "malformed.frameviewpkg"
    for reason, data in variants.items():
        malformed.write_bytes(data)
        invoke("reject-open", malformed, dest)
        assert not list(rejected.iterdir()), reason
        assert canary.read_bytes() == b"unchanged", reason
    (cache / "media" / "1" / second.name).write_bytes(b"truncated")
    invoke("reject-load", cache)
    print("Passed Python → Swift edit/cache → Python verification, invalid archives and cancellation cleanup.")


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="frameviewer-ios-package-") as folder:
        run(Path(folder))
