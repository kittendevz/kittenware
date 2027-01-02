<p align="center"><img src="assets/kittenware-long.png" width="640" alt="kittenware"></p>

<p align="center"><a href="README.md">English</a> | <a href="README.zh-CN.md">简体中文</a> | <a href="README.ru-RU.md">Русский</a></p>

# kittenware

kittenware is a Roblox executor for Roblox Android on Linux through Sober. Execution and the game-side hooks run inside an injected module, while the editor and menu live in their own desktop app called `kittenware-ui`. Under the hood it is a pile of hooks built to troll the Roblox engine into doing things it was not planning to do.

> [!NOTE]
> kittenware also includes a built-in MCP server, `kittenware-mcp`. MCP support is still pretty new and uncommon in Roblox executors, so this is a bit of an experiment. It lets AI clients list and edit scripts, inspect saved tabs, and execute scripts in the running instance through the local control server. You can ignore it completely if you just want to use the executor normally.

A quick look at the UI:

<p align="center"><img src="assets/preview.png" width="820" alt="kittenware UI"></p>

## Current target

- Roblox Android `2.750.0.2046` (x86_64)
- `libroblox.so` build ID `13370089`
- Sober (`org.vinegarhq.Sober`)

> [!TIP]
> **Android Roblox does not ship Hyperion**, which is a big part of why this approach works under Sober in the first place.

This build is tied to that Roblox version. It will PROBABLY be updated for newer versions, though you can always fork and update it yourself manually. If Roblox moves one offset and everything breaks, that is just Roblox doing Roblox things.

Some notes before you try it:

- sUNC results were 83/86 (96%) during testing. The 3 missing checks come from `getscriptbytecode` returning Roblox v14 bytecode, which the sUNC verifier treats as spoofed, so `decompile` and basic `loadstring` cannot be verified. The functions still work locally. The verifier is just throwing a small tantrum about the bytecode version.

## How kittenware works

The launch flow looks like this:

1. The `kittenware` launcher (or `sober-launch.sh` from the repo) starts the separate `kittenware-ui` app, then launches Sober with `LD_PRELOAD=/var/data/sober/libroblox_module.so`. The preload loads our shared library into the Sober process before Roblox starts.
2. The module waits for `libroblox.so`, checks its build ID and binds the offset slots for that Roblox version. If the build does not match, it logs the mismatch and does not start the executor. No point pretending it works.
3. Once Roblox is ready, the module hooks into the task scheduler, creates an exploit Lua thread and builds a custom Luau environment. That environment is where functions like `loadstring`, `getgenv`, `fireclickdetector`, `Drawing.new` and the other sUNC APIs come from.
4. When you press Execute in the editor, the script goes from the UI to the module through the local UI socket. The module compiles it and schedules it on the exploit thread, which runs it inside the game, assuming the game agrees.
5. The module also starts a small loopback control server and registers the instance under `instances/` in the kittenware data directory. This is what `kittenware-mcp` talks to when an AI client runs a script.
6. `decompile()` and saveinstance use the local Tovek decompiler server that gets started on demand. Tovek is downloaded during the build and installed next to the module.

The script editor is shared, but each running module keeps its own instance entry, UI socket and control port. When more than one instance is running, use the Instance picker near OPTIONS to choose which module Execute and Restart Sober target. The picker shows the account, place id and PID reported by each instance.

## Installing

### Prebuilt release

If you do not want to build anything, download the latest `kittenware-vX-linux-x86_64.tar.gz` from the GitHub Releases page, extract it, and run:

```bash
./install.sh
```

The release package already contains the module, UI app, MCP bridge, decompiler and licenses, so the install script just copies them into place and adds the launcher, desktop entry and icon. Then start it with `kittenware` or the desktop entry.

### From source

The install script builds everything, including the Tovek decompiler that gets downloaded during the build, then copies the module, UI app, MCP bridge, launcher, desktop entry and icon into place.

```bash
./install.sh
```

If you already built everything and just want to install the current `build/` output:

```bash
./install.sh --no-build
```

To remove the installed files later:

```bash
./uninstall.sh          # removes binaries and desktop entry, keeps your data
./uninstall.sh --purge  # also removes ~/.var/app/org.vinegarhq.Sober/data/kittenware
```

## Launching

After installing, you can start everything with:

```bash
kittenware
```

Or click the **kittenware** desktop entry. If you are running straight from the repo, `./sober-launch.sh` does the same thing.

The **OPTIONS** menu has feature toggles, Open logs, Copy diagnostics, instance controls and an update check. When a newer release exists it offers an Install update button that downloads the release archive, verifies its SHA-256 checksum, and replaces the installed runtime binaries. Nothing is downloaded or installed until you click it. The launcher and desktop entry are left as they are, and you need to restart Sober to use the new module. The options menu also has Switch to main and Switch to dev buttons for moving between the latest release build and the rolling dev build, plus a Restart Sober button that restarts the selected Sober instance and the UI. The Instances section has a Launch new instance button that opens another Sober window with its own profile.

You can also start Flatpak directly with the module preloaded:

```bash
flatpak run --env=LD_PRELOAD=/var/data/sober/libroblox_module.so org.vinegarhq.Sober
```

### Multiple instances

Each running kittenware module registers its own instance id, UI socket and control entry in the shared runtime instance registry. The single UI window connects to the selected instance, and the Instance picker near OPTIONS lets you switch between live instances. The picker shows the account name, place id and PID when they are available. Execute and Restart Sober both apply to the selected instance.

Sober blocks multiple instances inside one profile, so kittenware launches extra instances with separate profiles. Use **OPTIONS > Instances > Launch new instance** or run `kittenware --new-instance`. The new profile is created under `~/.local/share/kittenware/profiles/`, starts from a copy of your current Sober data, and can sign in separately from the first instance. The first launch copies the Sober data directory (around 550 MB); the cache is not copied, so a new profile may rebuild caches on its first run. The UI switches to the new instance once it is ready.

If you start extra instances yourself, keep kittenware's runtime directory available so they appear together in the picker. The instance registry is shared under `/run/user/<uid>/app/org.vinegarhq.Sober/kittenware/instances`.

There is also a tiny fallback launcher in `Injector/fd_launch.c` if you need it:

```bash
gcc -O2 Injector/fd_launch.c -o fd_launch
```

## Where files go

Everything persistent is stored under `~/.var/app/org.vinegarhq.Sober/data/kittenware/`:

- `Scripts/`: scripts shown in the right-hand panel
- `Workspace/`: workspace and decompiler output
- `autoexec/`: scripts that run automatically
- `settings/`: saved tabs in `tabs.json`, save-instance settings, and feature toggles
- `instances/` in the shared runtime directory (`/run/user/<uid>/app/org.vinegarhq.Sober/kittenware/instances`): one record per running instance with its socket, control port, account, place id and PID
- `~/.local/share/kittenware/profiles/`: separate Sober profiles created by Launch new instance

Tabs and their contents are saved in `settings/tabs.json` when you edit them and are restored next time you open the UI. Delete `settings/` if you want the executor to forget everything, including your tabs. You have been warned.

## MCP bridge

kittenware ships with its own MCP server, `kittenware-mcp`. Most executors only run scripts and leave automation to external tools, so having MCP built in is relatively new for this space.

It is a small stdio server that lets an AI client read and manage files in `Scripts/`, look through saved tabs, and execute scripts in a running instance. It talks to modules through their local loopback control servers using the tokens in `instances/` and does nothing unless your MCP client starts it.

It currently exposes these tools:

- `list_scripts`, `read_script`, `write_script`, `create_script`, `delete_script`
- `search_scripts` (search text across `Scripts/`)
- `rename_script` (rename a script and update saved tabs)
- `list_instances` (list live instances and show the selected one)
- `select_instance` (choose the default target by instance id, unique id prefix, username, place id or job id)
- `get_status`, `ping` (check the selected or specified instance and its control server)
- `read_logs` (tail `Logs.log`)
- `execute_script` (pass source with `script` or a file with `name`; set `capture_result` to wait for the result and include new log lines; optionally pass `instance` to target a specific instance)
- `screenshot` (capture the Sober window by default, even when it is not focused; `active`, `screen` and `full` are also available; saved under `Workspace/screenshots`)
- `list_tabs` (reads from `settings/tabs.json`)

Screenshot capture uses your desktop's own compositor:

- KDE Plasma: KWin, no extra tools needed
- Hyprland: `hyprctl` and `grim`
- Sway/wlroots: `swaymsg` and `grim`
- X11: built in
- GNOME: `active`, `screen` and `full` work through GNOME Shell, but GNOME does not allow capturing an unfocused Sober window

If you do not use MCP clients, you can ignore this completely. To connect one, point it at the installed binary:

```json
{
  "mcpServers": {
    "kittenware": {
      "command": "/home/<your-user>/.var/app/org.vinegarhq.Sober/data/sober/kittenware-mcp"
    }
  }
}
```

## Building from source

You need Linux x86_64 and these dependencies:

- `cmake`, `gcc`/`g++` with C++20 support, `pkg-config`
- `dbus-1` (`libdbus-1-dev` on Debian, `dbus` on Arch)
- `wayland-client` (`libwayland-dev` on Debian, `wayland` on Arch)
- `SDL3` (`sdl3` on Arch, `libsdl3-dev` on newer Debian/Ubuntu)
- `libcurl` (`libcurl4-openssl-dev` on Debian, `curl` on Arch)
- `libzstd` (`libzstd-dev` on Debian, `zstd` on Arch)
- `zlib` (`zlib1g-dev` on Debian, `zlib` on Arch)
- `libx11` headers (`libx11-dev` on Debian, `libx11` on Arch; loaded at runtime with `dlopen`, not linked)

SDL3 is only linked by the `kittenware-ui` app. The module itself does not link SDL3. Sober's Flatpak runtime (`org.gnome.Platform//51`) provides `libwayland-client.so.0`.

Build manually if you prefer:

```bash
cmake -S Module -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
```

The build also downloads Tovek, the decompiler used by `decompile()`. Its license is installed next to the binaries.

See [docs/OFFSETS.md](docs/OFFSETS.md) for the files and checks involved when updating for a new Roblox build.

## License

kittenware is released under the MIT License. See [LICENSE](LICENSE) for the full text. Do whatever you want with it, just keep the license text around. Third-party components and their licenses are listed in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
