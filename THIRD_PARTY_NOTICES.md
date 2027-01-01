# Third-Party Notices

kittenware includes or depends on the following third-party components. Their
license texts are kept alongside the vendored sources where applicable.

| Component | Usage | License | License file |
| --- | --- | --- | --- |
| [Luau](https://github.com/luau-lang/luau) | Lua/Luau compiler and VM | MIT | `Module/third_party/luau/LICENSE.txt` |
| [Dear ImGui](https://github.com/ocornut/imgui) | UI framework (with TextEditor and imgui_notify addons) | MIT | `Module/third_party/proton/imgui/LICENSE.txt` |
| [cpr](https://github.com/libcpr/cpr) | HTTP client wrapper around libcurl | MIT | `Module/third_party/proton/cpr/LICENSE` |
| [nlohmann/json](https://github.com/nlohmann/json) | JSON | MIT | `Module/third_party/proton/nlohmann/LICENSE.MIT` |
| [zstd](https://github.com/facebook/zstd) | Compression | BSD-3-Clause OR GPL-2.0 | `Module/third_party/proton/zstd/LICENSE` |
| [stb](https://github.com/nothings/stb) | `stb_image.h` | MIT OR Public Domain | `Module/third_party/stb/LICENSE` |
| [Tovek](https://github.com/Kiet1308/Tovek) | Decompiler (downloaded by the build, not vendored) | MIT | `build/Tovek-LICENSE.txt` (created by `Module/fetch-tovek.sh`) |

Runtime system libraries such as SDL3, Wayland, D-Bus, libcurl, and libzstd
are linked from the host distribution and are not vendored in this repository.
