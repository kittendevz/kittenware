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
binary = os.path.join(root, "build", "kittenware-ui")
if not os.path.isfile(binary):
    print(f"missing binary: {binary}", file=sys.stderr)
    sys.exit(1)

tmp = tempfile.mkdtemp(prefix="kittenware-ui-switch-")
instances_dir = os.path.join(tmp, "instances")
os.makedirs(instances_dir, mode=0o700)
now_ms = int(time.time() * 1000)
servers = []


class MockUiServer:
    def __init__(self, instance_id, created_ms):
        self.id = instance_id
        self.socket_path = os.path.join(tmp, f"ui-{instance_id}.sock")
        self.connected = threading.Event()
        self.error = None
        self.stop = False
        self.conn = None
        self.record = {
            "id": instance_id,
            "ui_socket": self.socket_path,
            "token": "0" * 32,
            "version": "test",
            "username": instance_id,
            "job_id": "",
            "pid": 100,
            "host_pid": 1000,
            "port": 1,
            "place_id": "1",
            "created_ms": str(created_ms),
            "last_seen_ms": str(now_ms),
        }
        path = os.path.join(instances_dir, instance_id + ".json")
        with open(path, "w") as f:
            json.dump(self.record, f)
        os.chmod(path, 0o600)
        self.server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.server.bind(self.socket_path)
        self.server.listen(1)
        self.server.settimeout(0.2)
        self.thread = threading.Thread(target=self.serve, daemon=True)
        self.thread.start()

    def serve(self):
        try:
            while not self.stop and not self.connected.is_set():
                try:
                    conn, _ = self.server.accept()
                except socket.timeout:
                    continue
                self.conn = conn
                self.connected.set()
                return
        except Exception as exc:
            self.error = str(exc)

    def send_message(self, msg_type, payload=b""):
        self.conn.sendall(struct.pack("<IHHI", 0x55575652, 1, msg_type, len(payload)) + payload)

    def close(self):
        self.stop = True
        if self.conn is not None:
            try:
                self.conn.close()
            except OSError:
                pass
        self.server.close()
        self.thread.join(timeout=2)


ui = None
try:
    launcher = os.path.join(tmp, "launcher")
    launch_marker = os.path.join(tmp, "launched.json")
    with open(launcher, "w") as f:
        f.write(
            "#!/bin/sh\n"
            'printf \'{"instance":"%s","profile":"%s"}\\n\' '
            '"$KITTENWARE_NEW_INSTANCE_ID" "$KITTENWARE_PROFILE_ID" > "$LAUNCH_MARKER"\n'
        )
    os.chmod(launcher, 0o755)

    servers.append(MockUiServer("aaaa1111", now_ms - 3000))
    servers.append(MockUiServer("bbbb2222", now_ms - 1000))
    servers.append(MockUiServer("cccc3333", now_ms - 500))

    env = os.environ.copy()
    env["SDL_VIDEODRIVER"] = "dummy"
    env["KITTENWARE_DATA_DIR"] = tmp
    env["KITTENWARE_INSTANCE_ID"] = "aaaa1111"
    env["KITTENWARE_LAUNCHER"] = launcher
    env["LAUNCH_MARKER"] = launch_marker
    ui = subprocess.Popen([binary, "--hidden"], env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    assert servers[0].connected.wait(5), "UI did not connect to the requested instance"

    servers[0].send_message(15)
    deadline = time.time() + 5
    while time.time() < deadline and not os.path.exists(launch_marker):
        time.sleep(0.05)
    assert os.path.exists(launch_marker), "UI did not invoke the launcher for a new instance"
    with open(launch_marker) as f:
        launched = json.load(f)
    new_id = launched["instance"]
    assert len(new_id) >= 6 and launched["profile"] == "p-" + new_id, launched
    servers.append(MockUiServer(new_id, now_ms + 5000))
    assert servers[-1].connected.wait(5), "UI did not switch to the launched instance"

    servers[-1].send_message(14, b"bbbb2222")
    assert servers[1].connected.wait(5), "UI did not switch instances"
    os.remove(os.path.join(instances_dir, "bbbb2222.json"))
    os.remove(os.path.join(instances_dir, new_id + ".json"))
    assert servers[2].connected.wait(5), "UI did not fall back after the instance disappeared"
finally:
    if ui is not None:
        ui.terminate()
        try:
            ui.wait(timeout=2)
        except subprocess.TimeoutExpired:
            ui.kill()
            ui.wait()
    for server in servers:
        server.close()
    shutil.rmtree(tmp, ignore_errors=True)

assert all(server.error is None for server in servers), [server.error for server in servers]
print("instance switch ok")
