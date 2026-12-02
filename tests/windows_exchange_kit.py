"""Launch the delivered Windows CMDs from a clean environment and verify a persistent delivery."""
import contextlib
import http.client
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
from urllib.parse import urlsplit


def command(script, *args):
    # cmd /s strips the outer pair of quotes. Quote every individual file path too.
    quoted = " ".join('"' + str(arg) + '"' for arg in (script, *args))
    return '"' + os.environ["ComSpec"] + '" /d /v:off /s /c "' + quoted + '"'


@contextlib.contextmanager
def exchange(package, storage, env):
    process = subprocess.Popen(command(package / "Start-Exchange.cmd", "--bind", "127.0.0.1", "--port", "0",
                                       "--data-dir", storage), env=env, cwd=storage.parent,
                               stdout=subprocess.PIPE, text=True, encoding="utf-8")
    try:
        line = process.stdout.readline()
        assert line.startswith("FrameViewer Exchange serving "), line
        yield urlsplit(line.split()[-1]).port
    finally:
        # The batch launcher and its embedded interpreter are the children from this test.
        if process.poll() is None:
            subprocess.run([str(Path(os.environ["SystemRoot"]) / "System32/taskkill.exe"), "/PID",
                            str(process.pid), "/T", "/F"], check=True, stdout=subprocess.DEVNULL)
        process.wait(timeout=15)
        process.stdout.close()


def request(port, method, path, token=None, payload=None):
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=10)
    try:
        headers = {"Content-Type": "application/json"}
        if token:
            headers["Authorization"] = "Bearer " + token
        conn.request(method, path, body=payload, headers=headers)
        result = conn.getresponse()
        return result.status, result.read()
    finally:
        conn.close()


def run(folder):
    with tempfile.TemporaryDirectory(prefix="fv deployment ") as name:
        work = Path(name)
        package = work / "部署包 & exchange"
        shutil.copytree(folder, package)
        guide = (package / "DEPLOY-CODEX.md").read_text(encoding="utf-8")
        assert "45782" in guide and "Start-Exchange.cmd" in guide
        system = os.environ["SystemRoot"]
        env = {k:v for k,v in os.environ.items() if not k.startswith(("PYTHON", "FRAMEVIEWER_", "VIRTUAL_ENV"))}
        env["PATH"] = str(Path(system) / "System32") + os.pathsep + system
        runtime = str(package / "runtime/python.exe")
        subprocess.run([runtime, "-c", "import ssl, sqlite3, zlib, struct; assert struct.calcsize('P') == 8"],
                       env=env, cwd=work, check=True)
        media = work / "动作 对照.y4m"
        media.write_bytes(b"YUV4MPEG2 W2 H2 F24:1 Ip A1:1 C420jpeg\nFRAME\n" + bytes([35] * 4 + [128] * 2))
        clip = work / "测试.frameviewpkg"
        client = package / "Review-Client.cmd"
        subprocess.run(command(client, "pack", media, "-o", clip), env=env, cwd=work,
                       check=True, stdout=subprocess.DEVNULL, timeout=25)
        storage = work / "数据 & receipts"
        with exchange(package, storage, env) as port:
            token_file = storage / "exchange.token"
            token = token_file.read_text(encoding="ascii").strip()
            assert len(token) >= 32
            assert request(port, "GET", "/v1/status")[0] == 401
            assert request(port, "GET", "/")[0] == 200
            result = subprocess.check_output(command(client, "send", clip, "--server", f"127.0.0.1:{port}",
                                                     "--target", "127.0.0.1", "--token-file", token_file),
                                             cwd=work, env=env, timeout=25)
            review_id = json.loads(result)["review_id"]
            rpc = json.dumps({"jsonrpc":"2.0","id":1,"method":"resources/read",
                              "params":{"uri":"frameviewer://review/python"}})
            code, data = request(port, "POST", "/mcp", token, rpc)
            assert code == 200 and json.loads(data)["result"]["contents"][0]["text"] == (
                package / "tools/frameviewer_review.py").read_text(encoding="utf-8")

        with exchange(package, storage, env) as port:
            assert (storage / "exchange.token").read_text(encoding="ascii").strip() == token
            code, data = request(port, "GET", "/v1/inbox/next", token)
            assert code == 200 and json.loads(data)["review_id"] == review_id
            code, data = request(port, "GET", "/v1/inbox/" + review_id + "/package", token)
            assert code == 200 and data == clip.read_bytes()
            code, data = request(port, "POST", "/v1/inbox/" + review_id + "/ack", token, b"{}")
            assert code == 200 and json.loads(data)["status"] == "delivered"
            assert request(port, "GET", "/v1/inbox/next", token)[0] == 204
        print("Embedded x64 deployment: web, MCP kit, both launchers, binary delivery and restart passed.")


if __name__ == "__main__":
    run(Path(sys.argv[1]).resolve())
