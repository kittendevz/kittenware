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

    def send_switch(self, target):
        payload = target.encode()
        self.conn.sendall(struct.pack("<IHHI", 0x55575652, 1, 14, len(payload)) + payload)

    def close(self):
        self.stop = True
        if self.conn is not None:
            try:
                self.conn.close()
            except OSError:
                pass
        self.server.close()
        self.thread.join(timeout=2)


servers = [MockUiServer("aaaa1111", now_ms - 3000), MockUiServer("bbbb2222", now_ms - 1000), MockUiServer("cccc3333", now_ms - 500)]
ui = None
try:
    env = os.environ.copy()
    env["SDL_VIDEODRIVER"] = "dummy"
    env["KITTENWARE_DATA_DIR"] = tmp
    env["KITTENWARE_INSTANCE_ID"] = "aaaa1111"
    ui = subprocess.Popen([binary, "--hidden"], env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    assert servers[0].connected.wait(5), "UI did not connect to the requested instance"
    servers[0].send_switch("bbbb2222")
    assert servers[1].connected.wait(5), "UI did not switch instances"
    os.remove(os.path.join(instances_dir, "bbbb2222.json"))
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
