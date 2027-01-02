#!/usr/bin/env python3
import os
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time

root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
binary = os.path.join(root, "build", "kittenware-ui")
if not os.path.isfile(binary):
    print(f"missing binary: {binary}", file=sys.stderr)
    sys.exit(1)

tmp = tempfile.mkdtemp(prefix="kittenware-restart-test-")
target = None
ui = None
server = None
try:
    sockpath = os.path.join(tmp, "ui.sock")
    server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    server.bind(sockpath)
    server.listen(1)

    marker = os.path.join(tmp, "launched")
    flatpak_log = os.path.join(tmp, "flatpak.log")
    bindir = os.path.join(tmp, "bin")
    os.mkdir(bindir)
    fake_flatpak = os.path.join(bindir, "flatpak")
    with open(fake_flatpak, "w") as f:
        f.write('#!/bin/sh\necho "$@" >> "${FLATLOG}"\nexit 0\n')
    os.chmod(fake_flatpak, 0o755)
    fake_launcher = os.path.join(tmp, "launcher")
    with open(fake_launcher, "w") as f:
        f.write('#!/bin/sh\necho launched > "${MARKER}"\n')
    os.chmod(fake_launcher, 0o755)

    # The helper looks for a Sober-like process before terminating it.
    target = subprocess.Popen(["-- sober", "60"], executable="/bin/sleep")

    env = os.environ.copy()
    env["SDL_VIDEODRIVER"] = "dummy"
    env["KITTENWARE_DATA_DIR"] = tmp
    env["KITTENWARE_SOBER_PID"] = str(target.pid)
    env["KITTENWARE_LAUNCHER"] = fake_launcher
    env["MARKER"] = marker
    env["FLATLOG"] = flatpak_log
    env["PATH"] = bindir + os.pathsep + env.get("PATH", "")

    ui = subprocess.Popen(
        [binary, "--hidden", "--socket", sockpath],
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    conn, _ = server.accept()
    with conn:
        time.sleep(0.2)
        # Header: magic, version, Restart message type, empty payload.
        conn.sendall(struct.pack("<IHHI", 0x55575652, 1, 13, 0))
        deadline = time.time() + 8
        while time.time() < deadline and not os.path.exists(marker):
            time.sleep(0.05)
        if not os.path.exists(marker):
            raise RuntimeError("restart helper did not launch the launcher")
        with open(marker) as f:
            assert f.read().strip() == "launched"
        with open(flatpak_log) as f:
            assert f.read().strip() == "kill org.vinegarhq.Sober"
        deadline = time.time() + 2
        while time.time() < deadline and target.poll() is None:
            time.sleep(0.05)
        assert target.poll() is not None, "old Sober process was not stopped"
    print("restart test ok")
finally:
    if target is not None and target.poll() is None:
        target.kill()
        target.wait()
    if ui is not None:
        ui.terminate()
        try:
            ui.wait(timeout=2)
        except subprocess.TimeoutExpired:
            ui.kill()
            ui.wait()
    if server is not None:
        server.close()
    shutil.rmtree(tmp, ignore_errors=True)
