#!/usr/bin/env python3
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib

root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
binary = os.path.join(root, "build", "kittenware-mcp")
if not os.path.isfile(binary):
    print(f"missing binary: {binary}", file=sys.stderr)
    sys.exit(1)


def make_png(width, height):
    scan = b"".join(b"\x00" + bytes([255, 0, 0, 255]) * width for _ in range(height))

    def chunk(tag, data):
        return (
            struct.pack(">I", len(data))
            + tag
            + data
            + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)
        )

    return (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0))
        + chunk(b"IDAT", zlib.compress(scan))
        + chunk(b"IEND", b"")
    )


def run_screenshot(data_dir, fakebin, extra_env):
    env = {
        "HOME": os.environ.get("HOME", "/tmp"),
        "PATH": fakebin + ":" + os.environ.get("PATH", "/usr/bin:/bin"),
        "KITTENWARE_DATA_DIR": data_dir,
    }
    env.update(extra_env)
    proc = subprocess.Popen(
        [binary], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, env=env
    )

    def request(message):
        proc.stdin.write(json.dumps(message) + "\n")
        proc.stdin.flush()
        line = proc.stdout.readline()
        if not line:
            raise RuntimeError("mcp server closed stdout")
        return json.loads(line)

    try:
        request({"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {}})
        proc.stdin.write(
            json.dumps({"jsonrpc": "2.0", "method": "notifications/initialized"}) + "\n"
        )
        proc.stdin.flush()
        reply = request(
            {
                "jsonrpc": "2.0",
                "id": 2,
                "method": "tools/call",
                "params": {"name": "screenshot", "arguments": {}},
            }
        )
        result = reply["result"]
        assert not result.get("isError"), result
        payload = json.loads(result["content"][0]["text"])
        assert payload["ok"] is True, payload
        assert payload["scope"] == "sober", payload
        assert payload["width"] == 4 and payload["height"] == 3, payload
        assert os.path.isfile(payload["path"]), payload
        assert open(payload["path"], "rb").read(8) == b"\x89PNG\r\n\x1a\n"
        return payload
    finally:
        proc.stdin.close()
        proc.wait(timeout=5)


data_dir = tempfile.mkdtemp(prefix="kittenware-shot-test-")
fakebin = os.path.join(data_dir, "bin")
os.makedirs(fakebin)
tiny_png = os.path.join(data_dir, "tiny.png")
with open(tiny_png, "wb") as f:
    f.write(make_png(4, 3))

hypr_clients = [
    {
        "address": "0xabc",
        "mapped": True,
        "hidden": False,
        "at": [10, 20],
        "size": [400, 300],
        "workspace": {"id": 1, "name": "1"},
        "class": "org.vinegarhq.Sober",
        "initialClass": "org.vinegarhq.Sober",
        "title": "Roblox",
        "pid": 12345,
        "focusHistoryID": 4,
    }
]
sway_tree = {
    "type": "root",
    "name": "root",
    "nodes": [
        {
            "type": "output",
            "name": "eDP-1",
            "nodes": [
                {
                    "type": "workspace",
                    "name": "1",
                    "visible": True,
                    "nodes": [
                        {
                            "type": "con",
                            "name": "Roblox",
                            "app_id": "org.vinegarhq.Sober",
                            "pid": 12345,
                            "focused": False,
                            "visible": True,
                            "window": 2,
                            "rect": {"x": 15, "y": 25, "width": 500, "height": 350},
                            "nodes": [],
                        }
                    ],
                    "floating_nodes": [],
                }
            ],
            "floating_nodes": [],
        }
    ],
    "floating_nodes": [],
}

with open(os.path.join(data_dir, "hypr_clients.json"), "w") as f:
    json.dump(hypr_clients, f)
with open(os.path.join(data_dir, "sway_tree.json"), "w") as f:
    json.dump(sway_tree, f)

hyprctl = os.path.join(fakebin, "hyprctl")
with open(hyprctl, "w") as f:
    f.write(
        f"""#!/bin/sh
case "$*" in
  *clients*) cat "{data_dir}/hypr_clients.json" ;;
  *activeworkspace*) echo '{{"id": 1}}' ;;
  *) echo '{{}}' ;;
esac
"""
    )
os.chmod(hyprctl, 0o755)

swaymsg = os.path.join(fakebin, "swaymsg")
with open(swaymsg, "w") as f:
    f.write(
        f"""#!/bin/sh
case "$*" in
  *get_tree*) cat "{data_dir}/sway_tree.json" ;;
  *get_outputs*) echo '[{{"name": "eDP-1", "focused": true}}]' ;;
esac
"""
    )
os.chmod(swaymsg, 0o755)

grim_log = os.path.join(data_dir, "grim.log")
grim = os.path.join(fakebin, "grim")
with open(grim, "w") as f:
    f.write(
        f"""#!/bin/sh
echo "$@" >> "{grim_log}"
out=""
for arg in "$@"; do out="$arg"; done
cp "{tiny_png}" "$out"
"""
    )
os.chmod(grim, 0o755)

try:
    payload = run_screenshot(
        data_dir,
        fakebin,
        {
            "XDG_CURRENT_DESKTOP": "Hyprland",
            "HYPRLAND_INSTANCE_SIGNATURE": "test",
        },
    )
    assert payload["backend"] == "hyprland", payload
    assert payload["window_title"] == "Roblox", payload
    with open(grim_log) as f:
        assert "-g 10,20 400x300" in f.read(), "wrong Hyprland geometry"

    open(grim_log, "w").close()
    payload = run_screenshot(
        data_dir,
        fakebin,
        {
            "XDG_CURRENT_DESKTOP": "Sway",
            "SWAYSOCK": "/tmp/fake-sway.sock",
        },
    )
    assert payload["backend"] == "sway", payload
    assert payload["window_title"] == "Roblox", payload
    with open(grim_log) as f:
        assert "-g 15,25 500x350" in f.read(), "wrong Sway geometry"
finally:
    shutil.rmtree(data_dir, ignore_errors=True)

print("mcp screenshot fallback ok")
