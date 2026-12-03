"""Verify real process memory and seek correctness using the published CI artifact."""
from pathlib import Path
import csv
import json
import os
import secrets
import subprocess
import time
import winreg

import ctypes as C
from ctypes import wintypes as W
import http.client
import sys

MIB = 1 << 20

class ProcessMemoryCounters(C.Structure):
    _fields_ = [("cb", W.DWORD), ("PageFaultCount", W.DWORD)] + [
        (key, C.c_size_t) for key in ("PeakWorkingSetSize", "WorkingSetSize", "QuotaPeakPagedPoolUsage",
          "QuotaPagedPoolUsage", "QuotaPeakNonPagedPoolUsage", "QuotaNonPagedPoolUsage",
          "PagefileUsage", "PeakPagefileUsage")]


class Native:
    def __init__(self, pid):
        self.pid = pid
        self.kernel = C.WinDLL("kernel32", use_last_error=True)
        self.psapi = C.WinDLL("psapi", use_last_error=True)
        self.kernel.OpenProcess.argtypes = (W.DWORD, W.BOOL, W.DWORD)
        self.kernel.OpenProcess.restype = W.HANDLE
        self.kernel.CloseHandle.argtypes = (W.HANDLE,)
        self.psapi.GetProcessMemoryInfo.argtypes = (W.HANDLE, C.POINTER(ProcessMemoryCounters), W.DWORD)
        self.psapi.GetProcessMemoryInfo.restype = W.BOOL
        self.handle = self.kernel.OpenProcess(0x0400 | 0x0010, False, pid)
        if not self.handle:
            raise C.WinError(C.get_last_error())

    def stats(self):
        memory = ProcessMemoryCounters()
        memory.cb = C.sizeof(memory)
        if not self.psapi.GetProcessMemoryInfo(self.handle, C.byref(memory), memory.cb):
            raise C.WinError(C.get_last_error())
        return (round(memory.WorkingSetSize / MIB, 2), round(memory.PagefileUsage / MIB, 2))

    def __del__(self):
        if getattr(self, "handle", None):
            self.kernel.CloseHandle(self.handle)


class Client:
    def __init__(self, port, token):
        self.port, self.token, self.id = port, token, 0

    def send(self, method, params=None):
        self.id += 1
        connection = http.client.HTTPConnection("127.0.0.1", self.port, timeout=35)
        try:
            payload = {"jsonrpc": "2.0", "id": self.id, "method": method, "params": params or {}}
            headers = {"Content-Type": "application/json", "Accept": "application/json, text/event-stream",
                       "Authorization": "Bearer " + self.token}
            connection.request("POST", "/mcp", json.dumps(payload), headers)
            response = connection.getresponse()
            result = json.loads(response.read())
            if response.status != 200 or "error" in result:
                raise RuntimeError(str(result))
            return result["result"]
        finally:
            connection.close()

    def tool(self, name, **kwargs):
        reply = self.send("tools/call", {"name": name, "arguments": kwargs})
        if reply.get("isError"):
            raise RuntimeError(str(reply))
        return json.loads(reply["content"][0]["text"])


def wait_for(predicate, timeout, description, period=.1):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        result = predicate()
        if result is not None and result is not False:
            return result
        time.sleep(period)
    raise TimeoutError(description)


root = Path(sys.argv[1]).resolve()
work = root / "memory-result"
work.mkdir(exist_ok=True)
ready, trace = work / "ready.json", work / "frames.csv"
for path in (ready, trace):
    path.unlink(missing_ok=True)
key = r"Software\FrameViewer\FrameViewer\cache"
limits = dict(applicationMiB=6144, projectMiB=5120, fileMiB=4096, beforePercent=33)
token = secrets.token_urlsafe(32)
env = dict(os.environ, QT_QPA_PLATFORM="offscreen", FRAMEVIEWER_SOFTWARE_RENDER="1",
           FRAMEVIEWER_MCP_BIND="127.0.0.1", FRAMEVIEWER_MCP_PORT="0", FRAMEVIEWER_MCP_TOKEN=token,
           FRAMEVIEWER_MCP_READY_FILE=str(ready), FRAMEVIEWER_PROFILE_DIR=str(work / "profile"),
           FRAMEVIEWER_INBOX_DIR=str(work / "inbox"), FRAMEVIEWER_LOG_DIR=str(work / "logs"),
           FRAMEVIEWER_FRAME_TRACE=str(trace))
out = {"limits_mib": limits, "passed": False}
def report(**entries):
    out.update(entries)
    (work / "metrics.json").write_text(json.dumps(out, indent=2))
    print(json.dumps(out), flush=True)
def memory():
    return native.stats()
def clip_state(tab):
    status = client.tool("get_state", tab_id=tab)
    if status["clips"] and status["clips"][0]["error"]:
        raise RuntimeError(status["clips"][0]["error"])
    return status if status["clips"] and status["clips"][0]["ready"] and status["presented_frame"] is not None else None
def capture(tab, frame):
    result = client.tool("capture_viewport", tab_id=tab, frame=frame, max_width=256)
    if result.get("frame") != frame:
        raise RuntimeError("Wrong capture frame")
    return result

process = None
with winreg.CreateKey(winreg.HKEY_CURRENT_USER, key) as cache:
    previous = {}
    for name, limit in limits.items():
        try:
            previous[name] = winreg.QueryValueEx(cache, name)
        except FileNotFoundError:
            previous[name] = None
        winreg.SetValueEx(cache, name, 0, winreg.REG_SZ, str(limit))
    try:
        with (work/"player.log").open("wb") as log:
            player = root/"player"/"FrameViewer.exe"
            process = subprocess.Popen([str(player)], cwd=player.parent, env=env, stdout=log, stderr=log)
            native = Native(process.pid)
            endpoint = wait_for(lambda: json.loads(ready.read_bytes()) if ready.exists() else None, 75, "Start")
            client = Client(endpoint["port"], token)
            client.send("initialize", dict(protocolVersion="2025-11-25", clientInfo={"name": "Hosted Windows large-cache check", "version": "1"}, capabilities={}))
            report(baseline_working_and_commit_mib=memory())
            tab = client.tool("list_tabs")["active_tab_id"]
            client.tool("add_media", tab_id=tab, paths=[str(root/"test"/"reference.mp4")])
            wait_for(lambda: clip_state(tab), 35, "Reference")
            capture(tab, 72)
            client.tool("new_tab", activate=True)
            active = client.tool("list_tabs")["active_tab_id"]
            start = time.monotonic()
            client.tool("add_media", tab_id=active, paths=[str(root/"test"/"review-15min.mkv")])
            first = wait_for(lambda: clip_state(active), 35, "First frame")
            report(first_frame_ms=round(1000*(time.monotonic()-start)),
                   first_index_complete=first["clips"][0]["index_complete"])
            if first["clips"][0]["index_complete"]:
                raise RuntimeError("The initial picture waited for the full video index")
            target = 12*60*24 + 72
            start = time.monotonic()
            capture(active, target)
            report(far_seek_and_capture_ms=round(1000*(time.monotonic()-start)))
            start = time.monotonic()
            def warm():
                size = memory()
                return size if size[0] >= 3840 and size[1] >= 3840 else None
            warm_size = wait_for(warm, 250, "4 GiB cache warmup", 2)
            report(warm_working_and_commit_mib=warm_size, warm_seconds=round(time.monotonic()-start))
            for frame in (target-480, target+960, target):
                capture(active, frame)
            client.tool("remove_media", tab_id=active, index=0)
            def cold():
                size = memory()
                return size if size[0] < 1000 and size[1] < 1300 else None
            report(evicted_working_and_commit_mib=wait_for(cold, 100, "Physical frame eviction", 1))
            capture(tab, 72)
            with trace.open(encoding="utf-8") as file:
                rows = list(csv.DictReader(file))
            def hashes(frame):
                return {r["pixel_sample"] for r in rows if r["stage"]=="ready" and r["project_frame"]==str(frame) and r["pixel_sample"]}
            if not hashes(72) or hashes(72) != hashes(target):
                raise RuntimeError("Far seek pixel signature mismatch")
            report(passed=True, pixel_match=True)
    except Exception as exc:
        report(error=str(exc))
        raise
    finally:
        if process is not None and process.poll() is None:
            process.terminate()
            process.wait(timeout=30)
        for name, value in previous.items():
            if value is None:
                winreg.DeleteValue(cache, name)
            else:
                winreg.SetValueEx(cache, name, 0, value[1], value[0])
        ready.unlink(missing_ok=True)
