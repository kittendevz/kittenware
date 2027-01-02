<p align="center"><img src="assets/kittenware-long.png" width="640" alt="kittenware"></p>

<p align="center"><a href="README.md">English</a> | <a href="README.zh-CN.md">简体中文</a> | <a href="README.ru-RU.md">Русский</a></p>

# kittenware

kittenware 是一个通过 Sober 在 Linux 上运行 Roblox Android 的 Roblox 执行器。脚本执行和游戏侧 Hook 都在注入模块里运行，编辑器和菜单则放在独立的桌面程序 `kittenware-ui` 中。底层本质上是一堆 Hook，想方设法让 Roblox 引擎做一些它原本没打算做的事。

> [!NOTE]
> kittenware 还内置了一个 MCP 服务器 `kittenware-mcp`。MCP 支持在 Roblox 执行器里还算比较新，也不常见，所以这算是一个小实验。它可以让 AI 客户端列出和编辑脚本、查看保存的标签页，并通过本地控制服务器在当前运行实例里执行脚本。如果你只想正常使用执行器，完全可以忽略它。

界面快速预览：

<p align="center"><img src="assets/preview.png" width="820" alt="kittenware UI"></p>

## 当前目标版本

- Roblox Android `2.750.0.2046` (x86_64)
- `libroblox.so` build ID `13370089`
- Sober (`org.vinegarhq.Sober`)

> [!TIP]
> **Android 版 Roblox 没有 Hyperion**，这也是为什么这套方案能在 Sober 下跑通的重要原因之一。

当前构建绑定在这个 Roblox 版本上。以后**很可能**会继续适配新版本，不过你也可以随时自己 fork 一份然后手动更新。如果 Roblox 改了一个偏移量就导致所有东西都炸了，那只能说是 Roblox 又在做 Roblox 的事情了。

使用前的几点说明：

- 测试时 sUNC 结果为 83/86 (96%)。缺少的 3 项和 `getscriptbytecode` 有关：它返回的是当前 Roblox 的 v14 字节码，而 sUNC 验证器会把它当成伪造的，所以 `decompile` 和基础 `loadstring` 无法通过验证。这些功能本身在本地是正常工作的，只是验证器对字节码版本有点意见。

## kittenware 的工作原理

启动流程大致是这样的：

1. `kittenware` 启动器，或者仓库里的 `sober-launch.sh`，会先启动独立的 `kittenware-ui` 程序，然后通过 `LD_PRELOAD=/var/data/sober/libroblox_module.so` 启动 Sober。预加载会在 Roblox 启动前把我们的共享库加载进 Sober 进程。
2. 模块会等待 `libroblox.so`，检查它的 build ID，然后为这个 Roblox 版本绑定偏移槽位。如果 build ID 不匹配，模块会记录不匹配信息并直接停止，不会硬着头皮启动执行器。没必要假装它能跑。
3. Roblox 准备好以后，模块会 Hook 任务调度器，创建一个用于执行脚本的 Lua 线程，并搭建自定义的 Luau 环境。`loadstring`、`getgenv`、`fireclickdetector`、`Drawing.new` 以及其他 sUNC API 都来自这个环境。
4. 当你在编辑器里点击 Execute 时，脚本会通过本地 UI socket 从界面发送到模块。模块会编译脚本并把它排进执行线程，然后在游戏里运行，前提是游戏配合。
5. 模块还会启动一个本地回环控制服务器，并把实例注册到小猫数据目录的 `instances/` 里。`kittenware-mcp` 就是通过它来让 AI 客户端执行脚本的。
6. `decompile()` 和 saveinstance 会使用本地按需启动的 Tovek 反编译器服务器。Tovek 会在构建过程中下载，并安装到模块旁边。

编辑器是共享的，但每个运行中的模块都有自己的实例记录、界面 socket 和控制端口。同时运行多个实例时，可以用 OPTIONS 旁边的 Instance 选择器决定 Execute 和 Restart Sober 作用于哪个模块。选择器会显示每个实例上报的账号、place id 和 PID。

## 安装

### 预构建版本

如果你不想自己构建，可以去 GitHub Releases 页面下载最新的 `kittenware-vX-linux-x86_64.tar.gz`，解压后运行：

```bash
./install.sh
```

发布包已经包含模块、UI 程序、MCP 桥接、反编译器和许可证文件，所以安装脚本只负责把它们复制到对应位置，并添加启动器、桌面入口和图标。安装完成后，用 `kittenware` 命令或桌面入口启动即可。

### 从源码安装

安装脚本会构建所有内容，包括构建时下载的 Tovek 反编译器，然后把模块、UI 程序、MCP 桥接、启动器、桌面入口和图标复制到对应位置。

```bash
./install.sh
```

如果你已经构建过，只想安装当前 `build/` 里的产物：

```bash
./install.sh --no-build
```

以后想卸载的话：

```bash
./uninstall.sh          # 删除程序和桌面入口，保留你的数据
./uninstall.sh --purge  # 同时删除 ~/.var/app/org.vinegarhq.Sober/data/kittenware
```

## 启动

安装完成后，可以直接运行：

```bash
kittenware
```

也可以点击桌面上的 **kittenware** 图标。如果你直接在仓库里运行，`./sober-launch.sh` 效果一样。

**OPTIONS** 菜单里有功能开关、Open logs、Copy diagnostics、实例控制和更新检查。有新的发布版本时会显示 Install update 按钮，点击后会下载发布包、校验 SHA-256 并替换已安装的运行文件。在你点击之前不会下载或安装任何东西。启动器和桌面入口保持不变，安装完成后需要重启 Sober 才能使用新模块。OPTIONS 菜单还提供 Switch to main 和 Switch to dev 按钮，可以在最新正式版和滚动开发版之间切换；另外还有 Restart Sober 按钮，可以重启当前选中的 Sober 实例和界面。Instances 区域还有 Launch new instance 按钮，可以打开另一个使用独立配置的 Sober 窗口。

你也可以直接通过 Flatpak 启动并预加载模块：

```bash
flatpak run --env=LD_PRELOAD=/var/data/sober/libroblox_module.so org.vinegarhq.Sober
```

### 多实例

每个运行中的小猫模块都会在共享运行时实例注册表里注册自己的实例 id、界面 socket 和控制入口。界面窗口只有一个，会连接到当前选中的实例；OPTIONS 旁边的 Instance 选择器可以在运行中的实例之间切换，并显示账号名、place id 和 PID。Execute 和 Restart Sober 都会作用于当前选中的实例。

Sober 在同一个配置里会阻止多开，所以小猫会用独立配置启动额外实例。点击 **OPTIONS > Instances > Launch new instance**，或者运行 `kittenware --new-instance` 即可。新配置会创建在 `~/.local/share/kittenware/profiles/` 下，从当前 Sober 数据的副本开始，可以单独登录另一个账号。首次启动需要复制 Sober 数据目录（大约 550 MB）；缓存不会复制，所以新配置第一次运行时可能会重新生成缓存。新实例准备好后，界面会自动切换过去。

如果你自己启动额外实例，请保持小猫运行时目录可用，这样它们才会一起出现在选择器里。实例注册表位于 `/run/user/<uid>/app/org.vinegarhq.Sober/kittenware/instances`。

如果确实需要，`Injector/fd_launch.c` 里还有一个很小的备用启动器：

```bash
gcc -O2 Injector/fd_launch.c -o fd_launch
```

## 文件位置

所有持久化数据都存放在 `~/.var/app/org.vinegarhq.Sober/data/kittenware/` 下面：

- `Scripts/`：右侧面板显示的脚本
- `Workspace/`：工作区和反编译输出
- `autoexec/`：自动执行的脚本
- `settings/`：保存的标签页 (`tabs.json`)、saveinstance 设置和功能开关
- 共享运行时目录里的 `instances/`（`/run/user/<uid>/app/org.vinegarhq.Sober/kittenware/instances`）：每个运行实例一条记录，包含 socket、控制端口、账号、place id 和 PID
- `~/.local/share/kittenware/profiles/`：由 Launch new instance 创建的独立 Sober 配置

编辑时，标签页和内容会自动保存到 `settings/tabs.json`，下次打开界面时恢复。如果你删除 `settings/`，执行器就会忘掉所有东西，包括你的标签页。后果自负。

## MCP 桥接

kittenware 自带 MCP 服务器 `kittenware-mcp`。大多数执行器只负责运行脚本，自动化都交给外部工具，所以在这个领域里内置 MCP 还算是比较新的做法。

它是一个很小的 stdio 服务器，可以让 AI 客户端读取和管理 `Scripts/` 里的文件、查看已保存的标签页，并在运行中的实例里执行脚本。它通过 `instances/` 里的 token 访问各实例的本地回环控制服务器，除非你的 MCP 客户端主动启动它，否则它什么也不会做。

目前提供的工具：

- `list_scripts`、`read_script`、`write_script`、`create_script`、`delete_script`
- `search_scripts`：在 `Scripts/` 中搜索文本
- `rename_script`：重命名脚本并更新保存的标签页
- `list_instances`：列出运行中的实例并标出当前选中的实例
- `select_instance`：通过实例 id、唯一 id 前缀、用户名、place id 或 job id 选择默认目标
- `get_status`、`ping`：检查当前选中或指定的实例及其控制服务器状态
- `read_logs`：查看 `Logs.log` 的最新内容
- `execute_script`：通过 `script` 传源码，或者通过 `name` 指定脚本文件；设置 `capture_result` 可等待执行结果并附带新的日志行；也可以传 `instance` 指定目标实例
- `screenshot`：默认截取 Sober 窗口，即使它没有获得焦点；也支持 `active`、`screen` 和 `full`；保存到 `Workspace/screenshots`
- `list_tabs`：读取 `settings/tabs.json`

截图功能会使用当前桌面的合成器：

- KDE Plasma：使用 KWin，无需额外工具
- Hyprland：需要 `hyprctl` 和 `grim`
- Sway/wlroots：需要 `swaymsg` 和 `grim`
- X11：内置支持
- GNOME：可以通过 GNOME Shell 截取 `active`、`screen` 和 `full`，但 GNOME 不允许截取未获得焦点的 Sober 窗口

如果你不用 MCP 客户端，完全可以忽略这部分。要连接的话，把客户端指向安装好的程序即可：

```json
{
  "mcpServers": {
    "kittenware": {
      "command": "/home/<your-user>/.var/app/org.vinegarhq.Sober/data/sober/kittenware-mcp"
    }
  }
}
```

## 从源码构建

需要 Linux x86_64 和以下依赖：

- `cmake`、支持 C++20 的 `gcc`/`g++`、`pkg-config`
- `dbus-1`：Debian 上是 `libdbus-1-dev`，Arch 上是 `dbus`
- `wayland-client`：Debian 上是 `libwayland-dev`，Arch 上是 `wayland`
- `SDL3`：Arch 上是 `sdl3`，较新的 Debian/Ubuntu 上是 `libsdl3-dev`
- `libcurl`：Debian 上是 `libcurl4-openssl-dev`，Arch 上是 `curl`
- `libzstd`：Debian 上是 `libzstd-dev`，Arch 上是 `zstd`
- `zlib`：Debian 上是 `zlib1g-dev`，Arch 上是 `zlib`
- `libx11` 头文件（Debian 上是 `libx11-dev`，Arch 上是 `libx11`；运行时通过 `dlopen` 加载，不会直接链接）

只有 `kittenware-ui` 会链接 SDL3，模块本身不依赖 SDL3。Sober 使用的 Flatpak 运行环境 (`org.gnome.Platform//51`) 已经提供了 `libwayland-client.so.0`。

也可以手动构建：

```bash
cmake -S Module -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
```

构建过程还会下载 `decompile()` 使用的 Tovek 反编译器，它的许可证会一起安装到程序旁边。

更新 Roblox 版本时涉及哪些文件和检查项，可以查看 [docs/OFFSETS.md](docs/OFFSETS.md)。

## 许可证

kittenware 使用 MIT 许可证发布，完整内容见 [LICENSE](LICENSE)。你想怎么用都可以，保留许可证文本就行。第三方组件及其许可证列在 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) 里。
