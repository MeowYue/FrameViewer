"""Observe actual secondary executable launches through the primary player's MCP endpoint."""
import json
from pathlib import Path
import subprocess
import time


def check_single_instance(client, player, env, work, pid):
    source = work / "ramp-60.y4m"
    project = work / "二次打开 Timing pass.frameview"
    project.write_bytes((work / "legacy.frameview").read_bytes())
    initial = client.text("list_tabs")
    primary_id = initial["active_tab_id"]
    primary_state = client.text("get_state")
    count = len(initial["tabs"])

    def launch(*args):
        subprocess.run([str(Path(player).resolve()), *args], cwd=work, env=env,
                       check=True, timeout=15)
        assert json.loads(Path(env["FRAMEVIEWER_MCP_READY_FILE"]).read_bytes())["pid"] == pid

    def wait_for(predicate):
        deadline = time.monotonic() + 6
        while not predicate():
            assert time.monotonic() < deadline, "Primary process did not finish a forwarded open."
            time.sleep(.025)

    launch()
    assert client.text("list_tabs") == initial
    launch(project.name)
    def opened_project():
        path = client.text("get_state")["project"]
        return path and Path(path).resolve() == project.resolve()
    wait_for(opened_project)
    opened_id = client.text("list_tabs")["active_tab_id"]
    assert opened_id != primary_id and len(client.text("list_tabs")["tabs"]) == count + 1
    launch(project.name)
    assert client.text("list_tabs")["active_tab_id"] == opened_id
    assert len(client.text("list_tabs")["tabs"]) == count + 1

    # Opening a movie from the desktop starts a new preview next to the project.
    launch(source.name)
    wait_for(lambda: client.text("list_tabs")["active_tab_id"] != opened_id)
    clip = client.text("get_state")
    assert clip["project"] is None and [Path(c["path"]).resolve() for c in clip["clips"]] == [source.resolve()]
    assert len(client.text("list_tabs")["tabs"]) == count + 2
    preserved = client.text("get_state", tab_id=primary_id)
    for field in ("project", "name", "dirty", "frame"):
        assert preserved[field] == primary_state[field], field
    assert [c["path"] for c in preserved["clips"]] == [c["path"] for c in primary_state["clips"]]
