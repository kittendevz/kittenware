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
COMMAND_PING = 2
COMMAND_EXECUTE_TRACKED = 3

data_dir = tempfile.mkdtemp(prefix="kittenware-control-test-")
with open(os.path.join(data_dir, "Logs.log"), "w") as f:
    f.write("old log line\n")

server = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
server.bind(("127.0.0.1", 0))
server.listen(4)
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

captured = {"commands": [], "scripts": []}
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
        for _ in range(3):
            conn, _ = server.accept()
            with conn:
                token = read_exact(conn, 32).decode()
                assert token == TOKEN
                header = read_exact(conn, 20)
                magic, command, request_id, payload_len = struct.unpack(">IIQI", header)
                payload = read_exact(conn, payload_len) if payload_len else b""
                captured["commands"].append((magic, command))
                if payload:
                    captured["scripts"].append(payload.decode())
                if command == COMMAND_PING:
                    message = b"pong"
                elif command == COMMAND_EXECUTE_TRACKED:
                    with open(os.path.join(data_dir, "Logs.log"), "a") as log:
                        log.write("new log line\n")
                    message = b"Executed"
                else:
                    message = b"Scheduled"
                response = struct.pack(">IQII", RESPONSE_MAGIC, request_id, 0, len(message)) + message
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


def call_tool(ident, name, args=None):
    return request(
        {
            "jsonrpc": "2.0",
            "id": ident,
            "method": "tools/call",
            "params": {"name": name, "arguments": args or {}},
        }
    )["result"]


try:
    request({"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {}})
    proc.stdin.write(json.dumps({"jsonrpc": "2.0", "method": "notifications/initialized"}) + "\n")
    proc.stdin.flush()

    ping = call_tool(2, "ping")
    ping_payload = json.loads(ping["content"][0]["text"])
    assert ping_payload["ok"] is True and ping_payload["message"] == "pong", ping_payload

    result = call_tool(3, "execute_script", {"script": SCRIPT})
    payload = json.loads(result["content"][0]["text"])
    assert payload["ok"] is True and payload["message"] == "Scheduled", payload

    captured_result = call_tool(4, "execute_script", {"script": SCRIPT, "capture_result": True})
    captured_payload = json.loads(captured_result["content"][0]["text"])
    assert captured_payload["ok"] is True, captured_payload
    assert captured_payload["message"] == "Executed", captured_payload
    assert captured_payload["captured"] is True, captured_payload
    assert "new log line" in captured_payload["logs"], captured_payload
finally:
    proc.stdin.close()
    proc.wait(timeout=5)
    thread.join(timeout=5)
    shutil.rmtree(data_dir, ignore_errors=True)

if server_error:
    print(f"mock server error: {server_error[0]}", file=sys.stderr)
    sys.exit(1)
expected_commands = [(REQUEST_MAGIC, COMMAND_PING), (REQUEST_MAGIC, COMMAND_EXECUTE), (REQUEST_MAGIC, COMMAND_EXECUTE_TRACKED)]
assert captured["commands"] == expected_commands, captured
assert captured["scripts"] == [SCRIPT, SCRIPT], captured
print("mcp control protocol ok")
