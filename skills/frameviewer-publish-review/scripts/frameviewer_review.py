#!/usr/bin/env python3
"""Build FrameViewer review packages and send them through a review exchange (Python 3.9+)."""
from __future__ import annotations

import argparse
import getpass
import hashlib
import http.client
import ipaddress
import json
import math
import os
from pathlib import Path
import re
import stat
import struct
import sys
import tempfile
import unicodedata
from urllib.parse import urlsplit
import uuid
import zlib

MAGIC = b"FVPK\r\n\x1a\n"
BLOCK = 1 << 20
MAX_MANIFEST = 32 << 20
MAX_BYTES = 1 << 40
MAX_CLIPS = 4096
RAW = 1 << 31
VERSION = "2025-11-25"
DEVICE = re.compile(r"^(CON|PRN|AUX|NUL|CONIN\$|CONOUT\$|COM[1-9¹²³]|LPT[1-9¹²³])(?:[ .]|$)", re.I)


def member_name(name):
    """A single NFC filename compatible with the FrameViewer Mac and Windows readers."""
    name = unicodedata.normalize("NFC", name).strip()
    name = re.sub(r'[\x00-\x1f\x7f<>:"/\\|?*]', "_", name)
    if DEVICE.match(name):
        name = "_" + name
    return name.encode("utf-8")[:160].decode("utf-8", errors="ignore").rstrip(". ") or "review"


def _file_stamp(info):
    return info.st_dev, info.st_ino, info.st_size, info.st_mtime_ns


def _validate_playback_speed(speed):
    def valid_rate(value):
        return type(value) in (float, int) and 0.1 <= value <= 8

    def valid_frame(value):
        return type(value) in (float, int) and -(2**31) <= value < 2**31 and value == int(value)

    if not isinstance(speed, dict) or not valid_rate(speed.get("global")):
        raise ValueError("playback_speed.global must be a number from 0.1 to 8.")
    ranges = speed.get("ranges")
    if not isinstance(ranges, list) or len(ranges) > 4096:
        raise ValueError("playback_speed.ranges must be an array of at most 4096 ranges.")
    previous_end = None
    for item in ranges:
        if not isinstance(item, dict) or not valid_rate(item.get("rate")):
            raise ValueError("Each local playback rate must be a number from 0.1 to 8.")
        first, last = item.get("first"), item.get("last")
        if not valid_frame(first) or not valid_frame(last) or first > last:
            raise ValueError("A playback range needs signed 32-bit frame numbers with first <= last.")
        if previous_end is not None and first <= previous_end:
            raise ValueError("Playback ranges must be sorted and cannot overlap, including their endpoints.")
        previous_end = last


def _set_scene_version(scene):
    version = scene["version"]
    marks = scene.get("annotations")
    if (version in (2, 3) or "annotations" in scene) and not isinstance(marks, dict):
        raise ValueError("This scene requires an annotations object.")
    if version == 4 or "playback_speed" in scene:
        speed = scene.get("playback_speed")
        _validate_playback_speed(speed)
        if speed["global"] != 1 or speed["ranges"]:
            scene["version"] = 4
            return
    # Preserve the original legacy scene when only rebundling media. A v4
    # scene whose speeds were reset can return to the minimum annotation format.
    if version != 4:
        return
    if marks is None:
        scene["version"] = 1
        return
    frames = marks.get("frames")
    if not isinstance(frames, list):
        raise ValueError("annotations.frames must be an array.")
    scene["version"] = 2
    for frame in frames:
        if not isinstance(frame, dict) or not isinstance(frame.get("strokes"), list):
            raise ValueError("Each annotation frame needs a strokes array.")
        if frame.get("texts"):
            scene["version"] = 3
            return
        for stroke in frame["strokes"]:
            width = stroke.get("width") if isinstance(stroke, dict) else None
            if type(width) not in (float, int) or not width > 0:
                raise ValueError("Each stroke needs a positive numeric width.")
            if not .25 <= width <= 256:
                scene["version"] = 3
                return


def _write_asset(out, path, stamp, store):
    with path.open("rb") as source:
        if _file_stamp(os.fstat(source.fileno())) != stamp:
            raise ValueError(f"Media changed before packing: {path}")
        remaining = stamp[2]
        digest = hashlib.sha256()
        while remaining:
            count = min(BLOCK, remaining)
            block = source.read(count)
            if len(block) != count:
                raise ValueError(f"Media changed while packing: {path}")
            digest.update(block)
            compressed = None if store else zlib.compress(block, 1)
            if compressed is not None and len(compressed) < count:
                out.write(struct.pack("<I", len(compressed)))
                out.write(compressed)
            else:
                out.write(struct.pack("<I", RAW | count))
                out.write(block)
            remaining -= count
        if source.read(1) or _file_stamp(os.fstat(source.fileno())) != stamp:
            raise ValueError(f"Media changed while packing: {path}")
        out.write(digest.digest())


def pack_review(inputs, output, *, title=None, note=None, fps=None, store=False):
    """Pack one .frameview or an ordered sequence of videos or still images. Return the output Path."""
    if isinstance(inputs, (str, os.PathLike)):
        inputs = [inputs]
    paths = [Path(item).absolute() for item in inputs]
    if not paths:
        raise ValueError("Provide a project or at least one media file.")
    project = paths[0] if paths[0].suffix.lower() == ".frameview" else None
    if project is not None:
        if len(paths) != 1 or fps is not None:
            raise ValueError("Supply the project on its own. Its timeline provides the frame rate.")
        scene = json.loads(project.read_text(encoding="utf-8-sig"))
        if (not isinstance(scene, dict) or scene.get("format") != "FrameViewer"
                or type(scene.get("version")) is not int or scene["version"] not in (1, 2, 3, 4)):
            raise ValueError("Unsupported FrameViewer scene.")
        base = project.parent
    else:
        if any(p.suffix.lower() in (".frameview", ".frameviewpkg") for p in paths):
            raise ValueError("Supply media files or a single .frameview scene. Use send for an existing package.")
        rate = 24.0 if fps is None else float(fps)
        if not math.isfinite(rate) or not .001 <= rate <= 1000:
            raise ValueError("Project fps must be between 0.001 and 1000.")
        scene = {"format": "FrameViewer", "version": 1, "title": paths[0].stem[:160],
                 "fps": rate, "mode": int(len(paths) > 1), "clips": [{"path": str(p)} for p in paths]}
        base = Path.cwd()
    if title is not None:
        if not title.strip() or len(title.strip().encode("utf-16-le")) > 320:
            raise ValueError("Scene title must contain 1 to 160 UTF-16 code units.")
        scene["title"] = title.strip()

    _set_scene_version(scene)
    metadata = scene.get("metadata", {})
    if not isinstance(metadata, dict):
        raise ValueError("Project metadata must be an object.")
    if note is not None:
        metadata["note"] = note
        scene["metadata"] = metadata
    if "note" in metadata:
        value = metadata["note"]
        if not isinstance(value, str) or len(value.encode("utf-16-le")) > 8192:
            raise ValueError("Project note must be text of up to 4096 UTF-16 code units.")

    clips = scene.get("clips")
    if not isinstance(clips, list) or len(clips) > MAX_CLIPS:
        raise ValueError("A review accepts a clips array with at most 4096 entries.")
    output = Path(output).absolute()
    if output.suffix.lower() != ".frameviewpkg":
        raise ValueError("The output filename must end in .frameviewpkg.")
    assets, sources, mapped = [], [], {}
    total = 0
    for clip in clips:
        if not isinstance(clip, dict) or not isinstance(clip.get("path"), str) or not clip["path"]:
            raise ValueError("Each clip needs a media path.")
        reference = base / clip["path"]
        path = reference.resolve(strict=True)
        if path not in mapped:
            info = path.stat()
            total += info.st_size
            if not stat.S_ISREG(info.st_mode) or total > MAX_BYTES:
                raise ValueError(f"Expected regular media files totalling at most 1 TiB: {path}")
            if output.exists() and output.samefile(path):
                raise ValueError("The output would overwrite source media.")
            name = member_name(reference.name)
            mapped[path] = f"media/{len(assets)}/{name}"
            assets.append({"name": name, "bytes": info.st_size})
            sources.append((path, _file_stamp(info)))
        clip["path"] = mapped[path]
    manifest = json.dumps({"scene": scene, "assets": assets}, ensure_ascii=False,
                          separators=(",", ":"), allow_nan=False).encode("utf-8")
    if not 0 < len(manifest) <= MAX_MANIFEST:
        raise ValueError("Manifest exceeds 32 MiB.")
    if project is not None and output.exists() and output.samefile(project):
        raise ValueError("The output would overwrite the project.")
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(dir=output.parent, prefix=".fvpack-", delete=False) as out:
            temporary = Path(out.name)
            out.write(MAGIC + struct.pack("<II", 1, len(manifest)))
            out.write(manifest)
            out.write(hashlib.sha256(manifest).digest())
            for path, stamp in sources:
                _write_asset(out, path, stamp, store)
            out.flush()
            os.fsync(out.fileno())
        os.replace(temporary, output)
    finally:
        if temporary is not None:
            temporary.unlink(missing_ok=True)
    return output


def _server_origin(value):
    value = value.strip()
    default_port = None
    if "://" not in value:
        default_port = 45782
        try:
            if ipaddress.ip_address(value).version == 6:
                value = f"[{value}]"
        except ValueError:
            pass  # An optional port will be parsed and checked below.
        value = "http://" + value
    url = urlsplit(value)
    if (url.scheme not in ("https", "http") or not url.hostname or url.username is not None
            or url.password is not None or url.path not in ("", "/") or url.query or url.fragment
            or "%" in url.hostname):
        raise ValueError("Use an IPv4 or IPv6 server address, optionally with a scheme and port.")
    host = str(ipaddress.ip_address(url.hostname))
    port = url.port if url.port is not None else default_port or (443 if url.scheme == "https" else 80)
    if not 1 <= port <= 65535:
        raise ValueError("Invalid exchange server port.")
    return url.scheme, host, port


def _request(origin, method, path, token, body, length, media_type, protocol=False, limit=65536):
    scheme, host, port = origin
    connection = (http.client.HTTPSConnection if scheme == "https" else http.client.HTTPConnection)(
        host, port, timeout=60, blocksize=BLOCK)
    headers = {"Authorization": "Bearer " + token, "Content-Length": str(length), "Content-Type": media_type,
               "Accept": "application/json, text/event-stream" if path == "/mcp" else "application/json"}
    if protocol:
        headers["MCP-Protocol-Version"] = VERSION
    try:
        connection.request(method, path, body=body, headers=headers)
        response = connection.getresponse()
        if not 200 <= response.status < 300:
            raise ValueError(f"Exchange returned HTTP {response.status} for {method} {path}.")
        # Negotiation, reservations and receipts contain only small JSON records.
        data = response.read(limit + 1)
        if len(data) > limit:
            raise ValueError("Exchange JSON response too large.")
        return json.loads(data) if data else None
    finally:
        connection.close()


def _validate_token(token):
    if not isinstance(token, str) or not re.fullmatch(r"[!-~]{1,1024}", token):
        raise ValueError("Use a printable exchange token of 1 to 1024 characters.")


def list_receivers(server, token):
    """Return known desktop receivers, including offline and unnamed legacy machines."""
    _validate_token(token)
    data = _request(_server_origin(server), "GET", "/v1/receivers", token, None, 0, "application/json",
                    limit=8 * 1024 * 1024)
    if not isinstance(data, dict) or not isinstance(data.get("receivers"), list):
        raise ValueError("The exchange did not return a receiver directory.")
    return data["receivers"]


def send_review(package, server, target_ip=None, token=None, *, title=None, request_id=None,
                target_id=None, target_name=None):
    """Send by stable receiver ID, unique computer name, or legacy IP. Return the review_id."""
    origin = _server_origin(server)
    _validate_token(token)
    if sum(x is not None for x in (target_ip, target_id, target_name)) != 1:
        raise ValueError("Choose exactly one target ID, computer name or IP.")
    if target_name is not None:
        key_name = unicodedata.normalize("NFC", target_name.strip()).casefold()
        matches = [r for r in list_receivers(server, token) if r.get("receiver_id") and
                   r.get("display_name", "").casefold() == key_name]
        if len(matches) != 1:
            raise ValueError("No unique receiver matches that name. Run receivers and choose --target-id.")
        target_id = matches[0]["receiver_id"]
    if target_id is not None:
        target_fields = {"target_id": str(uuid.UUID(target_id))}
    else:
        if "%" in target_ip:
            raise ValueError("Use a routable target IP without an interface suffix.")
        address = ipaddress.ip_address(target_ip)
        address = getattr(address, "ipv4_mapped", None) or address
        if address.is_multicast or address.is_unspecified or str(address) == "255.255.255.255":
            raise ValueError("Use the unicast IP of the receiving machine.")
        target_fields = {"target_ip": str(address)}
    path = Path(package)
    title = path.stem if title is None else title.strip()
    if not title or len(title.encode("utf-16-le")) > 512:
        raise ValueError("Delivery title must contain 1 to 256 UTF-16 code units.")
    key = str(uuid.UUID(str(request_id))) if request_id is not None else str(uuid.uuid4())

    def rpc(message, negotiated=True):
        body = json.dumps(message).encode()
        return _request(origin, "POST", "/mcp", token, body, len(body), "application/json", negotiated)

    with path.open("rb") as source:
        size = os.fstat(source.fileno()).st_size
        if not 0 < size <= MAX_BYTES or source.read(12) != MAGIC + struct.pack("<I", 1):
            raise ValueError("Expected a FrameViewer v1 review package of at most 1 TiB.")
        source.seek(0)
        init = rpc({"jsonrpc": "2.0", "id": 1, "method": "initialize",
                    "params": {"protocolVersion": VERSION, "capabilities": {},
                               "clientInfo": {"name": "frameviewer-review-python", "version": "1"}}}, False)
        if not isinstance(init, dict) or init.get("result", {}).get("protocolVersion") != VERSION:
            raise ValueError("The exchange could not negotiate the MCP protocol.")
        rpc({"jsonrpc": "2.0", "method": "notifications/initialized"})
        reply = rpc({"jsonrpc": "2.0", "id": 2, "method": "tools/call",
                     "params": {"name": "submit_review", "arguments": {
                         **target_fields, "title": title, "size_bytes": size, "request_id": key}}})
        if not isinstance(reply, dict) or "error" in reply or reply.get("result", {}).get("isError"):
            raise ValueError("The exchange rejected the review reservation.")
        result = json.loads(reply["result"]["content"][0]["text"])
        review_id = str(uuid.UUID(result["review_id"]))
        upload = result.get("upload_path")
        if result.get("method") != "PUT" or upload != "/v1/uploads/" + review_id:
            raise ValueError("Invalid exchange upload destination.")
        receipt = _request(origin, "PUT", upload, token, source, size, "application/octet-stream")
        if (not isinstance(receipt, dict) or receipt.get("review_id") != review_id
                or receipt.get("status") not in ("queued", "delivered")):
            raise ValueError("Exchange did not confirm the reserved review and its delivery state.")
        return review_id


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    actions = parser.add_subparsers(dest="action", required=True)
    pack = actions.add_parser("pack", help="Pack an existing project or one or more videos or still images")
    pack.add_argument("inputs", nargs="+", metavar="INPUT")
    pack.add_argument("-o", "--output", required=True, metavar="FILE.frameviewpkg")
    pack.add_argument("--title", help="Project tab name")
    pack.add_argument("--note", help="Global review note, preserved as plain text in the project")
    pack.add_argument("--fps", type=float, help="Project frame rate for media (default 24)")
    pack.add_argument("--store", action="store_true", help="Store original blocks directly to speed up packaging compressed media")
    send = actions.add_parser("send", help="Send a package through a FrameViewer exchange")
    send.add_argument("package", metavar="FILE.frameviewpkg")
    receivers = actions.add_parser("receivers", help="List review computers on the exchange, including offline ones")
    for command in (receivers, send):
        command.add_argument("--server", required=True, help="Exchange IP[:port] or HTTP(S) origin")
        command.add_argument("--token-file", type=Path, help="Read exchange token from a private file")
    target = send.add_mutually_exclusive_group(required=True)
    target.add_argument("--target", help="Legacy recipient IP as seen by the exchange")
    target.add_argument("--target-id", help="Stable receiver_id from the receivers command")
    target.add_argument("--target-name", help="Exact, unique computer display name (case-insensitive)")
    send.add_argument("--title", help="Inbox item name (default: package filename stem)")
    send.add_argument("--request-id", help="Stable UUID for retrying this upload")
    args = parser.parse_args()
    try:
        if args.action == "pack":
            print(pack_review(args.inputs, args.output, title=args.title, note=args.note, fps=args.fps, store=args.store))
        else:
            token = args.token_file.read_text(encoding="utf-8").strip() if args.token_file else os.environ.get(
                "FRAMEVIEWER_EXCHANGE_TOKEN")
            if not token:
                if args.token_file or not sys.stdin.isatty():
                    raise ValueError("Provide FRAMEVIEWER_EXCHANGE_TOKEN or --token-file.")
                token = getpass.getpass("Exchange token: ")
            if args.action == "receivers":
                print(json.dumps({"receivers": list_receivers(args.server, token)}, ensure_ascii=True))
                return
            review_id = send_review(args.package, args.server, args.target, token,
                                    title=args.title, request_id=args.request_id,
                                    target_id=args.target_id, target_name=args.target_name)
            print(json.dumps({"review_id": review_id}))
    except (OSError, ValueError, KeyError, IndexError, TypeError, http.client.HTTPException) as exc:
        parser.exit(1, f"frameviewer_review: {exc}\n")


if __name__ == "__main__":
    main()
