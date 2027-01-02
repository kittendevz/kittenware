#!/usr/bin/env python3
# launching new instances is too messy to add right now
# import os
# import shutil
# import subprocess
# import sys
# import tempfile
#
# root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
# tmp = tempfile.mkdtemp(prefix="kittenware-new-instance-test-")
# try:
#     fakebin = os.path.join(tmp, "bin")
#     os.mkdir(fakebin)
#     flatlog = os.path.join(tmp, "flatpak.log")
#     setsid_log = os.path.join(tmp, "setsid.log")
#     pkill_log = os.path.join(tmp, "pkill.log")
#
#     def write_script(path, text):
#         with open(path, "w") as f:
#             f.write(text)
#         os.chmod(path, 0o755)
#
#     write_script(
#         os.path.join(fakebin, "flatpak"),
#         """#!/bin/sh
# if [ "${1:-}" = "info" ]; then
#     exit 0
# fi
# printf 'HOME=%s\\nARGS=%s\\n' "$HOME" "$*" >> "${FLATLOG}"
# """,
#     )
#     write_script(
#         os.path.join(fakebin, "setsid"),
#         '#!/bin/sh\necho called >> "${SETSID_LOG}"\nexec "$@"\n',
#     )
#     write_script(
#         os.path.join(fakebin, "pkill"),
#         '#!/bin/sh\necho called >> "${PKILL_LOG}"\n',
#     )
#
#     base = os.path.join(tmp, "basehome")
#     app = os.path.join(base, ".var", "app", "org.vinegarhq.Sober")
#     sober = os.path.join(app, "data", "sober")
#     os.makedirs(os.path.join(sober, "appData"))
#     os.makedirs(os.path.join(app, "data", "sober_services"))
#     os.makedirs(os.path.join(app, "data", "kittenware", "autoexec"))
#     os.makedirs(os.path.join(app, "data", "kittenware", "settings"))
#     os.makedirs(os.path.join(app, "config", "sober"))
#
#     with open(os.path.join(sober, "libroblox_module.so"), "wb") as f:
#         f.write(b"\x7fELFdummy")
#     write_script(os.path.join(sober, "decompiler-linux"), "#!/bin/sh\nexit 0\n")
#     with open(os.path.join(sober, "kittenware-mcp"), "wb") as f:
#         f.write(b"mcp")
#     with open(os.path.join(sober, "state"), "w") as f:
#         f.write("state\n")
#     with open(os.path.join(sober, "cookies"), "w") as f:
#         f.write("cookie\n")
#     with open(os.path.join(sober, "appData", "storage.db"), "w") as f:
#         f.write("data\n")
#     with open(os.path.join(app, "data", "sober_services", "salt"), "w") as f:
#         f.write("salt\n")
#     with open(os.path.join(app, "data", "kittenware", "autoexec", "auto.lua"), "w") as f:
#         f.write("print('auto')\n")
#     with open(os.path.join(app, "data", "kittenware", "settings", "feature"), "w") as f:
#         f.write("on\n")
#     with open(os.path.join(app, "config", "sober", "config.json"), "w") as f:
#         f.write("{}\n")
#
#     pkg = os.path.join(tmp, "pkg")
#     os.mkdir(pkg)
#     write_script(os.path.join(pkg, "sober-launch.sh"), open(os.path.join(root, "sober-launch.sh")).read())
#
#     profiles = os.path.join(tmp, "profiles")
#     env = os.environ.copy()
#     env["HOME"] = base
#     env["PATH"] = fakebin + os.pathsep + env["PATH"]
#     env["KITTENWARE_PROFILE_ROOT"] = profiles
#     env["KITTENWARE_NEW_INSTANCE_ID"] = "abc123"
#     env["KITTENWARE_PROFILE_ID"] = "p-abc123"
#     env["FLATLOG"] = flatlog
#     env["SETSID_LOG"] = setsid_log
#     env["PKILL_LOG"] = pkill_log
#
#     run = subprocess.run(
#         [os.path.join(pkg, "sober-launch.sh"), "--new-instance"],
#         env=env,
#         capture_output=True,
#         text=True,
#     )
#     assert run.returncode == 0, run.stderr
#     profile = os.path.join(profiles, "p-abc123")
#     prof_app = os.path.join(profile, ".var", "app", "org.vinegarhq.Sober")
#     assert os.path.isfile(os.path.join(profile, ".kittenware-seeded"))
#     assert open(os.path.join(prof_app, "data", "sober", "cookies")).read() == "cookie\n"
#     assert open(os.path.join(prof_app, "data", "sober", "appData", "storage.db")).read() == "data\n"
#     assert open(os.path.join(prof_app, "data", "sober", "state")).read() == "state\n"
#     assert os.path.isfile(os.path.join(prof_app, "data", "sober", "libroblox_module.so"))
#     assert open(os.path.join(prof_app, "data", "kittenware", "autoexec", "auto.lua")).read() == "print('auto')\n"
#     assert open(os.path.join(prof_app, "data", "kittenware", "settings", "feature")).read() == "on\n"
#     assert os.path.isfile(os.path.join(prof_app, "config", "sober", "config.json"))
#     assert not os.path.exists(setsid_log), "new instance should not launch a second UI"
#     assert not os.path.exists(pkill_log), "new instance should not kill the current UI"
#
#     flat = open(flatlog).read()
#     assert f"HOME={profile}\n" in flat, flat
#     assert "--env=KITTENWARE_INSTANCE_ID=abc123" in flat, flat
#     assert "--env=KITTENWARE_SOBER_PID=" in flat, flat
#     assert "--env=KITTENWARE_PROFILE_ID=p-abc123" in flat, flat
#     assert f"--env=KITTENWARE_PROFILE_HOME={profile}" in flat, flat
#     assert "--env=LD_PRELOAD=/var/data/sober/libroblox_module.so" in flat, flat
#     assert "org.vinegarhq.Sober" in flat, flat
#
#     # Reusing the same profile keeps its state instead of reseeding over it.
#     with open(os.path.join(prof_app, "data", "sober", "cookies"), "w") as f:
#         f.write("changed\n")
#     run = subprocess.run(
#         [os.path.join(pkg, "sober-launch.sh"), "--new-instance"],
#         env=env,
#         capture_output=True,
#         text=True,
#     )
#     assert run.returncode == 0, run.stderr
#     assert open(os.path.join(prof_app, "data", "sober", "cookies")).read() == "changed\n"
# finally:
#     shutil.rmtree(tmp, ignore_errors=True)
#
# print("new instance launcher ok")
