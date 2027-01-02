#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace kw::port::standalone_ui
{
struct FrameInfo
{
    uint32_t width = 0, height = 0;
    uint32_t imageCount = 0;
    int format = 0;
    bool srgb = false;
    uint64_t frame = 0;
};

using FrameCallback = bool (*)(const FrameInfo& info);
void set_frame_callback(FrameCallback cb);

// Starts the UI bridge thread.  The actual window lives in the separate
// `kittenware-ui` application process and talks to this module over a local Unix
// socket.  No Vulkan layer or Roblox swapchain hooks are used.
bool start(std::string* error = nullptr);
void shutdown();
bool running();

void new_frame();

void invalidate_fonts();

void* create_texture(const void* rgba, uint32_t width, uint32_t height);
void release_texture(void* texture);

struct Stats
{
    bool running = false;
    bool visible = false;
    bool connected = false;
    uint64_t frames = 0;
    uint64_t skipped = 0;
    uint32_t width = 0, height = 0;
    std::string lastError;
};
Stats stats();

// Show/hide the UI window.  Safe to call from any thread.
void set_window_visible(bool visible);
bool window_visible();

// Set when the user closes the window through the window manager.
bool consume_hide_request();
// Set when a UI app connects/reconnects and asks to present itself.
bool consume_show_request();

// Commands forwarded to the UI app process (minimize/maximize/close).
void request_window_command(uint8_t command);
void set_clipboard_text(const std::string& utf8);
void open_file(const std::string& path);
void open_url(const std::string& url);
void request_restart();
void request_switch_instance(const std::string& instanceId);
void request_new_instance();

struct UiEvent
{
    enum Type : uint8_t
    {
        MouseMove,
        MouseButton,
        Wheel,
        Key,
        Text,
        Focus,
        PointerLeave
    } type;
    bool down;
    uint8_t button;
    uint32_t vk;
    uint32_t evdev;
    float x, y;
    char text[32];
};
bool poll_ui_event(UiEvent& out);

using KeyFilter = bool (*)(uint32_t vk, uint32_t evdev, bool down);
void set_key_filter(KeyFilter filter);

std::string describe();
} // namespace kw::port::standalone_ui
