#include "port/overlay_boot.hpp"

#include "port/wl_clipboard.hpp"
#include "port/wl_input.hpp"

#include <cstdlib>

namespace kw::port
{
BootReport boot_platform_backends()
{
    BootReport r;
    // The UI itself is a normal standalone window started by the graphics
    // subsystem.  No Vulkan layer is installed into Sober/Roblox anymore.
    // The Wayland input hooks are still used for game input injection and for
    // the global show/hide key while the game window has focus.
    if (const char* off = std::getenv("KITTENWARE_NO_INPUT"); off && off[0] == '1')
        r.inputError = "disabled by KITTENWARE_NO_INPUT=1";
    else if ((r.input = wl_input::init(&r.inputError)))
        wl_clipboard::start();
    return r;
}
} // namespace kw::port
