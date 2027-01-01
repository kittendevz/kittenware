#!/usr/bin/env python3
import json
import os
import shutil
import subprocess
import sys
import tempfile

root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
binary = os.path.join(root, "build", "kittenware-mcp")
if not os.path.isfile(binary):
    print(f"missing binary: {binary}", file=sys.stderr)
    sys.exit(1)

data_dir = tempfile.mkdtemp(prefix="kittenware-mcp-test-")
env = os.environ.copy()
env["KITTENWARE_DATA_DIR"] = data_dir

proc = subprocess.Popen([binary], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, env=env)


def request(message):
    proc.stdin.write(json.dumps(message) + "\n")
    proc.stdin.flush()
    line = proc.stdout.readline()
    if not line:
        raise RuntimeError("mcp server closed stdout")
    return json.loads(line)


def call_tool(ident, name, args=None):
    result = request(
        {
            "jsonrpc": "2.0",
            "id": ident,
            "method": "tools/call",
            "params": {"name": name, "arguments": args or {}},
        }
    )
    return result["result"]


try:
    init = request({"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {}})
    assert init["result"]["serverInfo"]["name"] == "kittenware-mcp"

    proc.stdin.write(json.dumps({"jsonrpc": "2.0", "method": "notifications/initialized"}) + "\n")
    proc.stdin.flush()

    tools = request({"jsonrpc": "2.0", "id": 2, "method": "tools/list", "params": {}})
    names = {tool["name"] for tool in tools["result"]["tools"]}
    for expected in (
        "list_scripts",
        "write_script",
        "execute_script",
        "list_tabs",
        "get_status",
        "ping",
        "search_scripts",
        "rename_script",
        "read_logs",
        "screenshot",
    ):
        assert expected in names, f"missing tool: {expected}"

    created = call_tool(3, "create_script", {"name": "smoke.lua"})
    assert not created.get("isError"), created

    written = call_tool(4, "write_script", {"name": "smoke.lua", "content": "return 1\n"})
    assert not written.get("isError"), written

    read = call_tool(5, "read_script", {"name": "smoke.lua"})
    assert read["content"][0]["text"] == "return 1\n", read

    listed = call_tool(6, "list_scripts")
    assert "smoke.lua" in listed["content"][0]["text"], listed

    search = call_tool(61, "search_scripts", {"query": "RETURN 1"})
    assert "smoke.lua" in search["content"][0]["text"], search

    renamed = call_tool(62, "rename_script", {"name": "smoke.lua", "new_name": "smoke-renamed.lua"})
    assert not renamed.get("isError"), renamed
    read_renamed = call_tool(63, "read_script", {"name": "smoke-renamed.lua"})
    assert read_renamed["content"][0]["text"] == "return 1\n", read_renamed

    status = call_tool(64, "get_status")
    assert '"running": false' in status["content"][0]["text"], status

    logs = call_tool(65, "read_logs", {"lines": 5})
    assert '"exists": false' in logs["content"][0]["text"], logs

    bad = call_tool(7, "read_script", {"name": "../outside.lua"})
    assert bad.get("isError"), bad

    execute = call_tool(8, "execute_script", {"script": "print(1)"})
    assert execute.get("isError"), execute

    removed = call_tool(9, "delete_script", {"name": "smoke-renamed.lua"})
    assert not removed.get("isError"), removed
finally:
    proc.stdin.close()
    proc.wait(timeout=5)
    shutil.rmtree(data_dir, ignore_errors=True)

print("mcp smoke ok")
