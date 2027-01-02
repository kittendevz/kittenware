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
import time

root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
binary = os.path.join(root, "build", "kittenware-mcp")
if not os.path.isfile(binary):
    print(f"missing binary: {binary}", file=sys.stderr)
    sys.exit(1)

TOKEN = "0123456789abcdef0123456789abcdef"
REQUEST_MAGIC = 0x50445831
RESPONSE_MAGIC = 0x50445832
COMMAND_EXECUTE = 1
COMMAND_PING = 2


def read_exact(conn, size):
    data = b""
    while len(data) < size:
        chunk = conn.recv(size - len(data))
        if not chunk:
            raise RuntimeError("connection closed")
        data += chunk
    return data


class MockInstance:
    def __init__(self, name):
        self.name = name
        self.commands = []
        self.scripts = []
        self.error = None
        self.stop = False
        self.server = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.server.bind(("127.0.0.1", 0))
        self.server.listen(8)
        self.server.settimeout(0.2)
        self.port = self.server.getsockname()[1]
        self.thread = threading.Thread(target=self.serve, daemon=True)
        self.thread.start()

    def serve(self):
        try:
            while not self.stop:
                try:
                    conn, _ = self.server.accept()
                except socket.timeout:
                    continue
                with conn:
                    token = read_exact(conn, 32).decode()
                    if token != TOKEN:
                        self.error = "bad token"
                        return
                    header = read_exact(conn, 20)
                    magic, command, request_id, payload_len = struct.unpack(">IIQI", header)
                    payload = read_exact(conn, payload_len) if payload_len else b""
                    self.commands.append((magic, command))
                    if payload:
                        self.scripts.append(payload.decode())
                    message = b"pong" if command == COMMAND_PING else b"Scheduled"
                    response = struct.pack(">IQII", RESPONSE_MAGIC, request_id, 0, len(message)) + message
                    conn.sendall(response)
        except Exception as exc:
            self.error = str(exc)
        finally:
            self.server.close()

    def close(self):
        self.stop = True
        self.thread.join(timeout=2)


data_dir = tempfile.mkdtemp(prefix="kittenware-instances-test-")
instances_dir = os.path.join(data_dir, "instances")
os.makedirs(instances_dir, mode=0o700)
now_ms = int(time.time() * 1000)
instances = [MockInstance("a"), MockInstance("b")]
records = [
    {
        "id": "aaaa1111",
        "ui_socket": os.path.join(data_dir, "ui-aaaa1111.sock"),
        "token": TOKEN,
        "version": "test",
        "username": "alice",
        "job_id": "job-a",
        "pid": 10,
        "host_pid": 1010,
        "port": instances[0].port,
        "place_id": "111",
        "created_ms": str(now_ms - 2000),
        "last_seen_ms": str(now_ms),
    },
    {
        "id": "bbbb2222",
        "ui_socket": os.path.join(data_dir, "ui-bbbb2222.sock"),
        "token": TOKEN,
        "version": "test",
        "username": "bob",
        "job_id": "job-b",
        "pid": 20,
        "host_pid": 2020,
        "port": instances[1].port,
        "place_id": "222",
        "created_ms": str(now_ms - 1000),
        "last_seen_ms": str(now_ms),
    },
    {
        "id": "cccc3333",
        "ui_socket": os.path.join(data_dir, "ui-cccc3333.sock"),
        "token": TOKEN,
        "version": "test",
        "username": "stale",
        "job_id": "",
        "pid": 30,
        "port": 1,
        "place_id": "333",
        "created_ms": str(now_ms + 5000),
        "last_seen_ms": str(now_ms - 60000),
    },
]
for record in records:
    path = os.path.join(instances_dir, record["id"] + ".json")
    with open(path, "w") as f:
        json.dump(record, f)
    os.chmod(path, 0o600)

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


def payload(result):
    return json.loads(result["content"][0]["text"])


try:
    request({"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {}})
    proc.stdin.write(json.dumps({"jsonrpc": "2.0", "method": "notifications/initialized"}) + "\n")
    proc.stdin.flush()

    tools = request({"jsonrpc": "2.0", "id": 2, "method": "tools/list", "params": {}})
    names = {tool["name"] for tool in tools["result"]["tools"]}
    assert {"list_instances", "select_instance"} <= names, names

    listed = payload(call_tool(3, "list_instances"))
    assert listed["count"] == 2, listed
    assert listed["selected"] == "bbbb2222", listed
    assert {item["id"] for item in listed["instances"]} == {"aaaa1111", "bbbb2222"}, listed
    assert all("host_pid" in item for item in listed["instances"]), listed

    default_exec = payload(call_tool(4, "execute_script", {"script": "print('b')"}))
    assert default_exec["ok"] and default_exec["id"] == "bbbb2222", default_exec
    assert instances[1].scripts == ["print('b')"], instances[1].scripts

    selected = payload(call_tool(5, "select_instance", {"instance": "alice"}))
    assert selected["selected"] == "aaaa1111", selected
    pong = payload(call_tool(6, "ping"))
    assert pong["ok"] and pong["id"] == "aaaa1111", pong
    assert instances[0].commands[-1] == (REQUEST_MAGIC, COMMAND_PING)

    override = payload(call_tool(7, "execute_script", {"script": "print('a')", "instance": "222"}))
    assert override["ok"] and override["id"] == "bbbb2222", override
    assert instances[1].scripts[-1] == "print('a')", instances[1].scripts

    selected = payload(call_tool(8, "select_instance", {"instance": "aaaa"}))
    assert selected["selected"] == "aaaa1111", selected
    assert payload(call_tool(9, "ping"))["id"] == "aaaa1111"

    status = payload(call_tool(10, "get_status", {"instance": "bbbb2222"}))
    assert status["running"] and status["reachable"] and status["id"] == "bbbb2222", status
    assert status["instance_count"] == 2, status

    stale = payload(call_tool(11, "list_instances"))
    assert all(item["id"] != "cccc3333" for item in stale["instances"]), stale

    missing = call_tool(12, "select_instance", {"instance": "nobody"})
    assert missing.get("isError"), missing
finally:
    proc.stdin.close()
    proc.wait(timeout=5)
    for instance in instances:
        instance.close()
    shutil.rmtree(data_dir, ignore_errors=True)

assert all(instance.error is None for instance in instances), [instance.error for instance in instances]
assert instances[0].commands == [(REQUEST_MAGIC, COMMAND_PING), (REQUEST_MAGIC, COMMAND_PING)], instances[0].commands
assert instances[1].commands == [(REQUEST_MAGIC, COMMAND_EXECUTE), (REQUEST_MAGIC, COMMAND_EXECUTE), (REQUEST_MAGIC, COMMAND_PING)], instances[1].commands
print("mcp instances ok")
