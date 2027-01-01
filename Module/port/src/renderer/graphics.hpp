#pragma once

#include "core/globals.hpp"
#include "core/roblox/offsets/update.hpp"

#include <imgui/imgui.h>
#include <imgui/imgui_internal.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace kw::render
{
struct RenderHost
{
    static float dpi_scale;
    static bool show_ui;
    static bool standalone_ui;
    
    
    static int vsync_override;

    static void request_window_minimize();
    static void request_window_maximize();
    static void request_window_close();

    bool is_initialized = false;
    bool is_imgui_initialized = false;

    
    void initialize();
    bool initialize_imgui(uint32_t width, uint32_t height);

    static ImFont* get_font(int id);
    static float get_dpi_scale()
    {
        return dpi_scale;
    }
};

inline std::unique_ptr<RenderHost> graphics = std::make_unique<RenderHost>();
} 
