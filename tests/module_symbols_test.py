#!/usr/bin/env python3
import os
import subprocess
import sys

root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
binary = sys.argv[1] if len(sys.argv) > 1 else os.path.join(root, "build", "libroblox_module.so")
if not os.path.isfile(binary):
    print(f"missing module: {binary}", file=sys.stderr)
    sys.exit(1)

result = subprocess.run(["nm", "-C", binary], capture_output=True, text=True)
if result.returncode != 0:
    print(result.stderr, file=sys.stderr)
    sys.exit(1)

project_markers = (
    "kw::",
    "standalone_ui",
    "ControlServer",
    "UpdateCheck",
    "LogFile",
    "LogManager",
    "instance_registry",
)
bad = []
for line in result.stdout.splitlines():
    fields = line.strip().split(None, 1)
    if len(fields) == 2 and fields[0] == "U" and any(marker in fields[1] for marker in project_markers):
        bad.append(fields[1])

if bad:
    print("module has unresolved project symbols:", file=sys.stderr)
    for symbol in bad:
        print(f"  {symbol}", file=sys.stderr)
    sys.exit(1)

print("module symbols ok")
