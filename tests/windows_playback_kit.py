"""Run the shipped .cmd in Windows PowerShell with the real packaged player."""
import csv
import io
import json
import os
from pathlib import Path
import re
import secrets
import subprocess
import sys
import tempfile
import time
import zipfile

from mcp_protocol_test import Client


def wait_for(check, launcher, description):
    deadline = time.monotonic() + 45
    while time.monotonic() < deadline:
        result = check()
        if result:
            return result
        if launcher.poll() is not None:
            raise RuntimeError(f"Diagnostic launcher exited early during {description}.")
        time.sleep(0.2)
    raise TimeoutError(description)


def main():
    package = Path(sys.argv[1]).resolve()
    cmd = Path(os.environ["ComSpec"])
    powershell = cmd.parent / "WindowsPowerShell/v1.0/powershell.exe"
    desktop = subprocess.check_output([
        powershell, "-NoProfile", "-Command",
        "[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false); "
        "Write-Output ([Environment]::GetFolderPath('DesktopDirectory'))",
    ], encoding="utf-8").strip()
    with tempfile.TemporaryDirectory(prefix="FrameViewer test ") as temp:
        work = Path(temp)
        project = work / "双击 & drop.frameview"
        scene = json.loads((package / "diagnostics/FrameOrder60.frameview").read_text())
        scene["clips"][0]["path"] = str(package / "diagnostics/FrameOrder60.mp4")
        project.write_text(json.dumps(scene), encoding="utf-8")
        env = {k: v for k, v in os.environ.items() if not k.startswith(("QT_", "QML", "FRAMEVIEWER_"))}
        test_token = secrets.token_urlsafe(32)
        env.update(TEMP=temp, TMP=temp, QT_QPA_PLATFORM="windows", FRAMEVIEWER_MCP_TOKEN=test_token,
                   FRAMEVIEWER_PROFILE_DIR=str(work / "profile"),
                   PATH=str(cmd.parent) + os.pathsep + os.environ["SystemRoot"])
        command = f'"{cmd}" /d /s /c ""{package / "Test-Playback.cmd"}" "{project}""'
        launcher = subprocess.Popen(command, stdin=subprocess.PIPE, env=env)
        try:
            launcher.stdin.write(b"default round\r\nsoftware round\r\n\r\n")
            launcher.stdin.close()
            root = wait_for(lambda: next(work.glob("FrameViewer-Playback-*"), None),
                            launcher, "session folder")
            for mode in ("default", "software"):
                ready = root / mode / "mcp-ready.json"
                host = wait_for(lambda: json.loads(ready.read_bytes()) if ready.is_file() else None,
                                launcher, mode + " HTTP startup")
                pid = host["pid"]
                client = Client(host["port"], test_token)
                client.rpc("initialize", {"protocolVersion": "2025-11-25", "clientInfo": {
                    "name": "playback-kit-test", "version": "1"}, "capabilities": {}})

                def clip_ready():
                    result = client.call("get_state")
                    if not result.get("isError"):
                        clips = json.loads(result["content"][0]["text"])["clips"]
                        return clips and clips[0]["frame_count"] == 720 and clips[0]["ready"]
                wait_for(clip_ready, launcher, mode + " probe decode")
                for frame in (90, 183, 176, 719):
                    state = client.text("seek_frame", frame=frame)
                    assert state["presented_frame"] == frame and state["clips"][0]["source_frame"] == frame
                subprocess.run([powershell, "-NoProfile", "-Command",
                                f"if (!(Get-Process -Id {pid}).CloseMainWindow()) {{exit 1}}"], check=True)
            if launcher.wait(timeout=40) != 0:
                raise RuntimeError("Diagnostic launcher failed.")
            dest = Path(desktop) if desktop and Path(desktop).is_dir() else work
            archive = dest / (root.name + ".zip")
            try:
                with zipfile.ZipFile(archive) as report:
                    assert report.testzip() is None
                    assert all("token" not in entry.lower() and "mcp-ready" not in entry for entry in report.namelist())
                    assert not any(test_token.encode() in report.read(entry) for entry in report.namelist())
                    names = {p.replace("\\", "/"): p for p in report.namelist()}
                    def read(suffix, encoding):
                        return report.read(names[f"{root.name}/{suffix}"]).decode(encoding)
                    system = json.loads(read("system.json", "utf-8-sig"))
                    assert system["input"] == project.name and re.fullmatch(r"[A-Fa-f0-9]{64}", system["executable_sha256"])
                    for mode in ("default", "software"):
                        trial = json.loads(read(mode + "/trial.json", "utf-8-sig"))
                        assert trial["exit_code"] == 0 and trial["trace_bytes"] > 0
                        rows = list(csv.DictReader(io.StringIO(read(mode + "/frames.csv", "utf-8"))))
                        assert any(r["stage"] == "ready" and r["decoded_frame"] == "719" for r in rows)
                        backends = [r["detail"] for r in rows if r["stage"] == "backend"]
                        assert backends and (mode == "default" or any("raster" in x for x in backends)), backends
                        print(f"{mode} / {ascii(backends)} / {len(rows)} trace rows")
            finally:
                archive.unlink(missing_ok=True)
        finally:
            if launcher.poll() is None:
                subprocess.run([cmd.parent / "taskkill.exe", "/PID", str(launcher.pid), "/T", "/F"], check=False)
                launcher.wait(timeout=15)


if __name__ == "__main__":
    main()
