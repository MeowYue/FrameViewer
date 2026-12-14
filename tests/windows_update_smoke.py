"""Restart a disposable copy of the actual portable player with its shipped updater."""
import json
import os
from pathlib import Path
import secrets
import shutil
import subprocess
import sys
import tempfile
import time

from mcp_protocol_test import Client


def wait_ready(path, token, process):
    deadline = time.monotonic() + 25
    while not path.is_file():
        if process.poll() not in (None, 0) or time.monotonic() >= deadline:
            raise RuntimeError(f"Player did not start ({path.name})")
        time.sleep(.1)
    host = json.loads(path.read_bytes())
    client = Client(host["port"], token)
    assert "result" in client.rpc("ping")
    return host["pid"]


def close_player(exe, pid):
    # The restarted process belongs to the helper. Check its path and PID before
    # closing, even when a failure left only the readiness file behind.
    shell = Path(os.environ["SystemRoot"]) / "System32/WindowsPowerShell/v1.0/powershell.exe"
    subprocess.run([shell, "-NoProfile", "-Command", """
        $p = Get-Process -Id ([int]$env:TEST_PLAYER_PID) -ErrorAction SilentlyContinue
        if ($p -and $p.Path -eq $env:TEST_PLAYER_EXE) {
            if (!$p.CloseMainWindow() -or !$p.WaitForExit(8000)) {
                $p.Kill()
                $p.WaitForExit()
            }
        }
    """], env={**os.environ, "TEST_PLAYER_EXE": str(exe), "TEST_PLAYER_PID": str(pid)},
                   timeout=15, check=True)


def exercise(package, work):
    target = work / "便携 版"
    stage = work / ".frameviewer-update-abc123"
    for folder in (target, stage / "payload"):
        shutil.copytree(package, folder, ignore=shutil.ignore_patterns(".frameviewer-package"))
    helper = stage / "FrameViewerUpdater.exe"
    shutil.copy2(target / helper.name, helper)
    exe = target / "FrameViewer.exe"
    personal = target / "我的工程.frameview"
    personal.write_bytes(b"keep me")
    tag = target / "FrameViewer-version.txt"
    tag.write_bytes(b"0.0.1")  # Distinguish the two copies without changing either executable.
    token = secrets.token_urlsafe(32)
    before, after = work / "before.json", work / "after.json"
    env = {k: v for k, v in os.environ.items() if not k.startswith(("QT_", "QML", "FRAMEVIEWER_"))}
    env.update(PATH=os.environ["SystemRoot"] + r"\System32;" + os.environ["SystemRoot"],
               QT_QPA_PLATFORM="windows", FRAMEVIEWER_PROFILE_DIR=str(work / "profile"),
               FRAMEVIEWER_LOG_DIR=str(work / "logs"), FRAMEVIEWER_INBOX_DIR=str(work / "inbox"),
               FRAMEVIEWER_MCP_BIND="127.0.0.1", FRAMEVIEWER_MCP_PORT="0", FRAMEVIEWER_MCP_TOKEN=token)
    old = subprocess.Popen([exe], cwd=target, env={**env, "FRAMEVIEWER_MCP_READY_FILE": str(before)})
    updater = None
    try:
        assert wait_ready(before, token, old) == old.pid
        updater = subprocess.Popen([helper, "--wait-pid", str(old.pid), "--target", target],
                                   cwd=stage, env={**env, "FRAMEVIEWER_MCP_READY_FILE": str(after)})
        time.sleep(.5)
        assert updater.poll() is None and tag.read_bytes() == b"0.0.1"
        close_player(exe, old.pid)
        assert old.wait(timeout=10) == 0
        if updater.wait(timeout=45):
            error = stage / "update-error.txt"
            raise RuntimeError(error.read_text() if error.exists() else "Updater failed")
        assert wait_ready(after, token, updater) != old.pid
        assert (stage / "installed").exists() and not (stage / "backup").exists()
        assert tag.read_bytes() == (package / tag.name).read_bytes()
        assert personal.read_bytes() == b"keep me"
        print("Portable update passed: original exited, files replaced, project preserved, new MCP responded.")
    finally:
        for child in (updater, old):
            if child and child.poll() is None:
                child.terminate()
                child.wait(timeout=10)
        if after.exists():
            close_player(exe, json.loads(after.read_bytes())["pid"])


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="FrameViewer update ") as temp:
        exercise(Path(sys.argv[1]).resolve(), Path(temp).resolve())
