"""Assemble the portable Windows x64 exchange with the official embeddable CPython runtime."""
import argparse
import hashlib
from pathlib import Path
import shutil
import struct
import tempfile
from urllib.request import urlopen
from zipfile import ZipFile

from exchange_bundle import FILES


ROOT = Path(__file__).resolve().parents[1]
WINDOWS_FILES = ("DEPLOY-CODEX.md", "Start-Exchange.cmd", "Review-Client.cmd")
VERSION = "3.14.10"
RUNTIME_URL = f"https://www.python.org/ftp/python/{VERSION}/python-{VERSION}-embed-amd64.zip"
# SHA-256 published at https://www.python.org/downloads/release/python-31410/
RUNTIME_SHA256 = "90905e64a840557d8c1bc4f5b74db3d7ee85e3ffb217611cac1c7813acea4159"
RUNTIME_FILES = frozenset("""
    LICENSE.txt python.exe pythonw.exe python314.dll python3.dll python314.zip python314._pth python.cat
    vcruntime140.dll vcruntime140_1.dll libcrypto-3.dll libffi-8.dll libssl-3.dll libtommath.dll sqlite3.dll
    pyexpat.pyd select.pyd unicodedata.pyd winsound.pyd _asyncio.pyd _bz2.pyd _ctypes.pyd _decimal.pyd
    _elementtree.pyd _hashlib.pyd _lzma.pyd _multiprocessing.pyd _overlapped.pyd _queue.pyd _remote_debugging.pyd
    _socket.pyd _sqlite3.pyd _ssl.pyd _uuid.pyd _wmi.pyd _zoneinfo.pyd _zstd.pyd
""".split())


def add_runtime(stage, archive_path):
    # The pinned upstream binary archive is 12 MB.
    with archive_path.open("rb") as source:
        digest = hashlib.sha256()
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(chunk)
        if digest.hexdigest() != RUNTIME_SHA256:
            raise ValueError(f"Official CPython {VERSION} x64 runtime SHA-256 mismatch")
        source.seek(0)
        with ZipFile(source) as archive:
            names = archive.namelist()
            if len(names) != len(RUNTIME_FILES) or set(names) != RUNTIME_FILES:
                raise ValueError("Unexpected members in the pinned runtime archive")
            exe = archive.read("python.exe")
            pe_offset = struct.unpack_from("<I", exe, 0x3c)[0]
            if exe[:2] != b"MZ" or exe[pe_offset:pe_offset + 6] != b"PE\0\0\x64\x86":
                raise ValueError("The embedded interpreter is not a Windows x64 executable")
            runtime = stage / "runtime"
            runtime.mkdir()
            for name in names:
                with archive.open(name) as member, (runtime / name).open("wb") as dest:
                    shutil.copyfileobj(member, dest)
    # Embedded mode omits the script directory from sys.path. Explicitly allow
    # the server's sibling modules; retain the upstream isolation from site-packages.
    (runtime / "python314._pth").write_bytes(b"python314.zip\r\n.\r\n..\\exchange\r\n")


def build(output, runtime_zip):
    output = output.absolute()
    output.parent.mkdir(parents=True, exist_ok=True)
    files = set(FILES) | set(WINDOWS_FILES) | {"runtime/" + name for name in RUNTIME_FILES}
    # Never replace a directory containing live server data or other user files.
    if output.is_symlink() or (output.exists() and not output.is_dir()):
        raise ValueError("Choose a directory for --output")
    if output.exists():
        old_entries = list(output.rglob("*"))
        old_files = {p.relative_to(output).as_posix() for p in old_entries if p.is_file()}
        if old_entries and (old_files != files or any(p.is_symlink() for p in old_entries)):
            raise ValueError("Choose an empty directory or a prior Windows exchange build for --output")
    with tempfile.TemporaryDirectory(dir=output.parent) as folder:
        work = Path(folder)
        if runtime_zip is None:
            runtime_zip = work / "python-embed.zip"
            with urlopen(RUNTIME_URL, timeout=60) as response, runtime_zip.open("wb") as dest:
                shutil.copyfileobj(response, dest)
        stage = work / "package"
        stage.mkdir()
        add_runtime(stage, runtime_zip)
        for name in FILES:
            destination = stage / name
            destination.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(ROOT / name, destination)
        for name in WINDOWS_FILES:
            shutil.copyfile(ROOT / "packaging" / "exchange-windows" / name, stage / name)
        previous = work / "previous"
        if output.exists():
            output.rename(previous)
        try:
            stage.rename(output)
        except OSError:
            if previous.exists():
                previous.rename(output)
            raise
    print(f"Windows x64 exchange package: {output}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime-zip", type=Path, help="Supply a previously downloaded official x64 runtime")
    parser.add_argument("--output", type=Path, default=Path("dist/FrameViewer-exchange-windows-x64"))
    args = parser.parse_args()
    try:
        build(args.output, args.runtime_zip)
    except (ValueError, OSError) as exc:
        parser.exit(1, f"Windows packaging failed: {exc}\n")
