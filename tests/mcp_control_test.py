#!/usr/bin/env python3
import json
import os
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading

root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
binary = os.path.join(root, "build", "kittenware-mcp")
if not os.path.isfile(binary):
    print(f"missing binary: {binary}", file=sys.stderr)
    sys.exit(1)

TOKEN = "0123456789abcdef0123456789abcdef"
SCRIPT = "print('control test')\n"
REQUEST_MAGIC = 0x50445831
RESPONSE_MAGIC = 0x50445832
COMMAND_EXECUTE = 1

data_dir = tempfile.mkdtemp(prefix="kittenware-control-test-")
server = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
server.bind(("127.0.0.1", 0))
server.listen(1)
port = server.getsockname()[1]

with open(os.path.join(data_dir, "control.json"), "w") as f:
    json.dump(
        {
            "token": TOKEN,
            "port": port,
            "pid": 1234,
            "version": "test",
            "created_ms": "1",
            "username": "tester",
            "place_id": "0",
            "job_id": "",
        },
        f,
    )

captured = {}
server_error = []


def read_exact(conn, size):
    data = b""
    while len(data) < size:
        chunk = conn.recv(size - len(data))
        if not chunk:
            raise RuntimeError("connection closed")
        data += chunk
    return data


def serve():
    try:
        conn, _ = server.accept()
        with conn:
            captured["token"] = read_exact(conn, 32).decode()
            header = read_exact(conn, 20)
            magic, command, request_id, script_len = struct.unpack(">IIQI", header)
            captured["magic"] = magic
            captured["command"] = command
            captured["script"] = read_exact(conn, script_len).decode()
            message = b"Scheduled"
            response = (
                struct.pack(">IQII", RESPONSE_MAGIC, request_id, 0, len(message)) + message
            )
            conn.sendall(response)
    except Exception as exc:
        server_error.append(str(exc))
    finally:
        server.close()


thread = threading.Thread(target=serve, daemon=True)
thread.start()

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


try:
    request({"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {}})
    proc.stdin.write(json.dumps({"jsonrpc": "2.0", "method": "notifications/initialized"}) + "\n")
    proc.stdin.flush()
    result = request(
        {
            "jsonrpc": "2.0",
            "id": 2,
            "method": "tools/call",
            "params": {"name": "execute_script", "arguments": {"script": SCRIPT}},
        }
    )["result"]
    assert not result.get("isError"), result
    payload = json.loads(result["content"][0]["text"])
    assert payload["ok"] is True, payload
    assert payload["message"] == "Scheduled", payload
finally:
    proc.stdin.close()
    proc.wait(timeout=5)
    thread.join(timeout=5)
    shutil.rmtree(data_dir, ignore_errors=True)

if server_error:
    print(f"mock server error: {server_error[0]}", file=sys.stderr)
    sys.exit(1)
assert captured.get("token") == TOKEN, captured
assert captured.get("magic") == REQUEST_MAGIC, captured
assert captured.get("command") == COMMAND_EXECUTE, captured
assert captured.get("script") == SCRIPT, captured
print("mcp control protocol ok")
