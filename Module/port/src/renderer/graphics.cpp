#include "renderer/graphics.hpp"

#include "client/env/libs/drawing/drawing.hpp"
#include "client/env/libs/drawing/helpers/immediate.hpp"
#include "client/env/libs/luaui/luaui.hpp"
#include "core/diagnostics/log.hpp"
#include "core/features/feature_gates.hpp"
#include "renderer/ui/ui.hpp"
#include "renderer/ui/logo_long_data.hpp"

#include "port/clipboard.hpp"
#include "port/paths.hpp"
#include "port/standalone_ui.hpp"
#include "port/ui_ipc.hpp"
#include "port/wl_input.hpp"

#include <imgui/addons/imgui_notify.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#include <stb/stb_image.h>

#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cfloat>
#include <climits>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <shared_mutex>

float kw::render::RenderHost::dpi_scale = 1.0f;
bool kw::render::RenderHost::show_ui = false;
bool kw::render::RenderHost::standalone_ui = true;
int kw::render::RenderHost::vsync_override = -1;

namespace
{
namespace vo = ::kw::port::standalone_ui;
namespace wl = ::kw::port::wl_input;
using kw::render::RenderHost;

std::atomic<bool> g_show_ui_request{false};
std::atomic<bool> g_show_ui_pending{false};




void* upload_drawing_image(const void* data, size_t size, int* out_w, int* out_h)
{
    if (out_w)
        *out_w = 0;
    if (out_h)
        *out_h = 0;
    if (!data || size == 0 || size > static_cast<size_t>(INT_MAX))
        return nullptr;
    int w = 0, h = 0, comp = 0;
    stbi_uc* px = stbi_load_from_memory(static_cast<const stbi_uc*>(data), static_cast<int>(size), &w, &h, &comp, 4);
    if (!px)
        return nullptr;
    void* tex = nullptr;
    if (w > 0 && h > 0 && w <= 16384 && h <= 16384)
        tex = vo::create_texture(px, static_cast<uint32_t>(w), static_cast<uint32_t>(h));
    stbi_image_free(px);
    if (tex)
    {
        if (out_w)
            *out_w = w;
        if (out_h)
            *out_h = h;
    }
    return tex;
}

void release_drawing_image(void* resource)
{
    vo::release_texture(resource);
}




ImGuiKey vk_to_imgui_key(uint32_t vk)
{
    if (vk >= '0' && vk <= '9')
        return static_cast<ImGuiKey>(ImGuiKey_0 + (vk - '0'));
    if (vk >= 'A' && vk <= 'Z')
        return static_cast<ImGuiKey>(ImGuiKey_A + (vk - 'A'));
    if (vk >= VK_F1 && vk <= VK_F12)
        return static_cast<ImGuiKey>(ImGuiKey_F1 + (vk - VK_F1));
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9)
        return static_cast<ImGuiKey>(ImGuiKey_Keypad0 + (vk - VK_NUMPAD0));
    switch (vk)
    {
    case VK_TAB: return ImGuiKey_Tab;
    case VK_LEFT: return ImGuiKey_LeftArrow;
    case VK_RIGHT: return ImGuiKey_RightArrow;
    case VK_UP: return ImGuiKey_UpArrow;
    case VK_DOWN: return ImGuiKey_DownArrow;
    case VK_PRIOR: return ImGuiKey_PageUp;
    case VK_NEXT: return ImGuiKey_PageDown;
    case VK_HOME: return ImGuiKey_Home;
    case VK_END: return ImGuiKey_End;
    case VK_INSERT: return ImGuiKey_Insert;
    case VK_DELETE: return ImGuiKey_Delete;
    case VK_BACK: return ImGuiKey_Backspace;
    case VK_SPACE: return ImGuiKey_Space;
    case VK_RETURN: return ImGuiKey_Enter;
    case VK_ESCAPE: return ImGuiKey_Escape;
    case VK_OEM_7: return ImGuiKey_Apostrophe;
    case VK_OEM_COMMA: return ImGuiKey_Comma;
    case VK_OEM_MINUS: return ImGuiKey_Minus;
    case VK_OEM_PERIOD: return ImGuiKey_Period;
    case VK_OEM_2: return ImGuiKey_Slash;
    case VK_OEM_1: return ImGuiKey_Semicolon;
    case VK_OEM_PLUS: return ImGuiKey_Equal;
    case VK_OEM_4: return ImGuiKey_LeftBracket;
    case VK_OEM_5: return ImGuiKey_Backslash;
    case VK_OEM_6: return ImGuiKey_RightBracket;
    case VK_OEM_3: return ImGuiKey_GraveAccent;
    case VK_CAPITAL: return ImGuiKey_CapsLock;
    case VK_SCROLL: return ImGuiKey_ScrollLock;
    case VK_NUMLOCK: return ImGuiKey_NumLock;
    case VK_SNAPSHOT: return ImGuiKey_PrintScreen;
    case VK_PAUSE: return ImGuiKey_Pause;
    case VK_DECIMAL: return ImGuiKey_KeypadDecimal;
    case VK_DIVIDE: return ImGuiKey_KeypadDivide;
    case VK_MULTIPLY: return ImGuiKey_KeypadMultiply;
    case VK_SUBTRACT: return ImGuiKey_KeypadSubtract;
    case VK_ADD: return ImGuiKey_KeypadAdd;
    case VK_LSHIFT: return ImGuiKey_LeftShift;
    case VK_LCONTROL: return ImGuiKey_LeftCtrl;
    case VK_LMENU: return ImGuiKey_LeftAlt;
    case VK_LWIN: return ImGuiKey_LeftSuper;
    case VK_RSHIFT: return ImGuiKey_RightShift;
    case VK_RCONTROL: return ImGuiKey_RightCtrl;
    case VK_RMENU: return ImGuiKey_RightAlt;
    case VK_RWIN: return ImGuiKey_RightSuper;
    case VK_APPS: return ImGuiKey_Menu;
    default: return ImGuiKey_None;
    }
}


void feed_input(ImGuiIO& io)
{
    static bool ctrl[2], shift[2], alt[2], super[2];
    vo::UiEvent ev{};
    while (vo::poll_ui_event(ev))
    {
        switch (ev.type)
        {
        case vo::UiEvent::MouseMove:
            io.AddMousePosEvent(ev.x, ev.y);
            break;
        case vo::UiEvent::PointerLeave:
            io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
            break;
        case vo::UiEvent::MouseButton:
            if (ev.button < 5)
                io.AddMouseButtonEvent(ev.button, ev.down);
            break;
        case vo::UiEvent::Wheel:
            io.AddMouseWheelEvent(ev.x, ev.y);
            break;
        case vo::UiEvent::Focus:
            io.AddFocusEvent(ev.down);
            if (!ev.down)
            {
                ctrl[0] = ctrl[1] = false;
                shift[0] = shift[1] = false;
                alt[0] = alt[1] = false;
                super[0] = super[1] = false;
                io.AddKeyEvent(ImGuiKey_ModCtrl, false);
                io.AddKeyEvent(ImGuiKey_ModShift, false);
                io.AddKeyEvent(ImGuiKey_ModAlt, false);
                io.AddKeyEvent(ImGuiKey_ModSuper, false);
            }
            break;
        case vo::UiEvent::Text:
            io.AddInputCharactersUTF8(ev.text);
            break;
        case vo::UiEvent::Key:
        {
            switch (ev.vk)
            {
            case VK_LCONTROL: ctrl[0] = ev.down; break;
            case VK_RCONTROL: ctrl[1] = ev.down; break;
            case VK_LSHIFT: shift[0] = ev.down; break;
            case VK_RSHIFT: shift[1] = ev.down; break;
            case VK_LMENU: alt[0] = ev.down; break;
            case VK_RMENU: alt[1] = ev.down; break;
            case VK_LWIN: super[0] = ev.down; break;
            case VK_RWIN: super[1] = ev.down; break;
            default: break;
            }
            io.AddKeyEvent(ImGuiKey_ModCtrl, ctrl[0] || ctrl[1]);
            io.AddKeyEvent(ImGuiKey_ModShift, shift[0] || shift[1]);
            io.AddKeyEvent(ImGuiKey_ModAlt, alt[0] || alt[1]);
            io.AddKeyEvent(ImGuiKey_ModSuper, super[0] || super[1]);
            const ImGuiKey key = vk_to_imgui_key(ev.vk);
            if (key != ImGuiKey_None)
                io.AddKeyEvent(key, ev.down);
            break;
        }
        }
    }
}




const char* first_existing(std::initializer_list<const char*> paths)
{
    for (const char* p : paths)
        if (::access(p, R_OK) == 0)
            return p;
    return nullptr;
}




bool overlay_frame(const vo::FrameInfo& info)
{
    auto* g = kw::render::graphics.get();
    
    std::shared_lock<std::shared_mutex> fontLock(Drawing::g_fontMutex);
    if (!g->is_imgui_initialized)
    {
        static bool attempted = false;
        if (attempted)
            return false;
        attempted = true;
        g->is_imgui_initialized = g->initialize_imgui(info.width, info.height);
        if (!g->is_imgui_initialized)
            return false;
    }

    ImGuiIO& io = ImGui::GetIO();
    static auto last = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    float dt = std::chrono::duration<float>(now - last).count();
    last = now;
    io.DeltaTime = dt > 0.0f && dt < 1.0f ? dt : 1.0f / 60.0f;
    
    io.DisplaySize = ImVec2(static_cast<float>(info.width), static_cast<float>(info.height));
    io.DisplayFramebufferScale = ImVec2(1.0f, 1.0f);

    if (vo::consume_show_request())
    {
        g_show_ui_request.store(true, std::memory_order_release);
        g_show_ui_pending.store(true, std::memory_order_release);
    }
    if (vo::consume_hide_request())
    {
        g_show_ui_request.store(false, std::memory_order_release);
        g_show_ui_pending.store(false, std::memory_order_release);
        RenderHost::show_ui = false;
    }

    if (g_show_ui_pending.exchange(false, std::memory_order_acq_rel))
        RenderHost::show_ui = g_show_ui_request.load(std::memory_order_acquire);

    feed_input(io);
    vo::new_frame();
    ImGui::NewFrame();
    {
        const ImVec2 mouse = io.MousePos;
        Luaui::note_frame(mouse.x, mouse.y);
        kw::render::ui::snapshot_lua_frame_state();
    }

    kw::render::ui::GuiHost::flush_toasts();

    ImDrawList* bg_list = ImGui::GetBackgroundDrawList();
    ImDrawList* fg_list = ImGui::GetForegroundDrawList();
    Drawing::RenderAll(bg_list);
    DrawingImmediate::RenderOverlay();

    if (!FeatureSwitches::InternalUI())
        RenderHost::show_ui = false;

    kw::render::ui::GuiHost::draw();
    if (FeatureSwitches::InternalUI())
        kw::render::ui::GuiHost::draw_lua_ui();

    // Standalone window visibility follows the UI fade state.  Keep the
    // window mapped while fading out, then hide it once the animation ends.
    const bool show_window = RenderHost::show_ui || kw::render::ui::GuiHost::ui_alpha > 0.001f;
    if (vo::window_visible() != show_window)
        vo::set_window_visible(show_window);

    io.MouseDrawCursor = false;

    ImGui::RenderNotifications();
    ImGui::Render();

    kw::render::ui::GuiHost::apply_draw_fx();

    const float ui_alpha = kw::render::ui::GuiHost::ui_alpha;
    if (ui_alpha > 0.001f && ui_alpha < 0.999f && ImGui::GetDrawData())
    {
        ImDrawData* draw_data = ImGui::GetDrawData();
        const float clamped = ui_alpha < 0.0f ? 0.0f : ui_alpha;
        for (int list_index = 0; list_index < draw_data->CmdListsCount; ++list_index)
        {
            ImDrawList* list = draw_data->CmdLists[list_index];
            if (list == bg_list || list == fg_list || ImGui::IsNotificationDrawList(list))
                continue;
            for (int v = 0; v < list->VtxBuffer.Size; ++v)
            {
                ImDrawVert& vertex = list->VtxBuffer[v];
                const ImU32 alpha = (vertex.col >> IM_COL32_A_SHIFT) & 0xFF;
                const ImU32 scaled = static_cast<ImU32>(alpha * clamped + 0.5f);
                vertex.col = (vertex.col & ~IM_COL32_A_MASK) | (scaled << IM_COL32_A_SHIFT);
            }
        }
    }

    if (RenderHost::vsync_override >= 0)
    {
        static bool noted = false;
        if (!noted)
        {
            noted = true;
            LOGF("Graphics", "setvsync: the standalone UI runs on its own fixed 60 Hz scheduler; override ignored");
        }
    }
    return true;
}
} 

void kw::render::RenderHost::request_window_minimize()
{
    ::kw::port::standalone_ui::request_window_command(::kw::port::ui_ipc::WindowMinimize);
}

void kw::render::RenderHost::request_window_maximize()
{
    ::kw::port::standalone_ui::request_window_command(::kw::port::ui_ipc::WindowMaximizeToggle);
}

void kw::render::RenderHost::request_window_close()
{
    ::kw::port::standalone_ui::request_window_command(::kw::port::ui_ipc::WindowClose);
}

ImFont* kw::render::RenderHost::get_font(int id)
{
    if (!ImGui::GetCurrentContext())
        return nullptr;
    ImFontAtlas* atlas = ImGui::GetIO().Fonts;
    return id >= 0 && id < atlas->Fonts.Size ? atlas->Fonts[id] : nullptr;
}

void kw::render::RenderHost::initialize()
{
    if (is_initialized)
        return;
    std::string err;
    if (!wl::init(&err))
        LOGF("Graphics", "wayland input hub not ready: %s (UI input unavailable)", err.c_str());
    vo::set_frame_callback(&overlay_frame);
    std::string ui_error;
    if (!vo::start(&ui_error))
    {
        LOGF("Graphics", "standalone UI bridge failed to start: %s", ui_error.c_str());
    }
    else
    {
        const auto st = vo::stats();
        LOGF("Graphics", "standalone UI bridge ready (waiting for kittenware UI app; %ux%u)", st.width, st.height);
    }
    is_initialized = true;
}

bool kw::render::RenderHost::initialize_imgui(uint32_t width, uint32_t height)
{
    ImGui::CreateContext();

    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    io.ConfigDockingWithShift = false;
    io.ConfigDockingTransparentPayload = true;
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.BackendPlatformName = "kittenware_wayland";
    io.GetClipboardTextFn = [](void*) -> const char*
    {
        static std::string clip;
        clip = ::kw::port::clipboard_get();
        return clip.c_str();
    };
    io.SetClipboardTextFn = [](void*, const char* text)
    {
        std::string value = text ? text : "";
        ::kw::port::clipboard_set(value);
        vo::set_clipboard_text(value);
    };
    io.DisplaySize = ImVec2(static_cast<float>(width), static_cast<float>(height));

    
    dpi_scale = 1.0f;

    static const ImWchar ui_ranges[] = {
        0x0020, 0x00FF, 
        0x0100, 0x024F, 
        0x0370, 0x03FF, 
        0x0400, 0x04FF, 
        0x2000, 0x206F, 
        0x20A0, 0x20CF, 
        0x2190, 0x21FF, 
        0x2200, 0x22FF, 
        0x2500, 0x257F, 
        0,
    };

    const float font_size = 18.0f * dpi_scale;
    ImFontConfig main_cfg;
    main_cfg.OversampleH = 1;
    main_cfg.OversampleV = 1;
    main_cfg.PixelSnapH = false;
    main_cfg.RasterizerMultiply = 1.0f;

    
    const char* sans = first_existing({"/usr/share/fonts/Adwaita/AdwaitaSans-Regular.ttf",
                                       "/usr/share/fonts/cantarell/Cantarell-VF.otf",
                                       "/usr/share/fonts/dejavu/DejaVuSans.ttf",
                                       "/run/host/fonts/TTF/DejaVuSans.ttf"});
    const char* mono = first_existing({"/usr/share/fonts/Adwaita/AdwaitaMono-Regular.ttf",
                                       "/usr/share/fonts/dejavu/DejaVuSansMono.ttf",
                                       "/run/host/fonts/TTF/DejaVuSansMono.ttf"});

    ImFont* ui_font = sans ? io.Fonts->AddFontFromFileTTF(sans, font_size, &main_cfg, ui_ranges) : nullptr;
    if (!ui_font)
        ui_font = io.Fonts->AddFontDefault();

    ImFont* mono_font = nullptr;
    if (mono)
    {
        ImFontConfig mono_cfg;
        mono_cfg.OversampleH = 1;
        mono_cfg.OversampleV = 1;
        mono_cfg.PixelSnapH = false;
        mono_font = io.Fonts->AddFontFromFileTTF(mono, 17.0f * dpi_scale, &mono_cfg, ui_ranges);
    }

    
    ImFont* system_font = sans ? io.Fonts->AddFontFromFileTTF(sans, font_size, &main_cfg, ui_ranges) : nullptr;

    io.Fonts->TexGlyphPadding = 4; 
    io.Fonts->Build();
    LOGF("Graphics", "fonts: ui=%s mono=%s", sans ? sans : "(builtin)", mono ? mono : "-");

    Drawing::g_dpiScale = 1.0f;
    Drawing::g_UploadImageFn = &upload_drawing_image;
    Drawing::g_ReleaseImageFn = &release_drawing_image;
    ImFont* fallback_font = ui_font ? ui_font : (io.Fonts->Fonts.Size > 0 ? io.Fonts->Fonts[0] : nullptr);
    Drawing::g_Fonts[0] = fallback_font;
    Drawing::g_Fonts[1] = system_font ? system_font : fallback_font;
    Drawing::g_Fonts[2] = system_font ? system_font : fallback_font;
    Drawing::g_Fonts[3] = mono_font ? mono_font : fallback_font;

    ImGuiStyle& style = ImGui::GetStyle();

    
    
    style.WindowPadding = ImVec2(16.0f, 12.0f);
    style.FramePadding = ImVec2(10.0f, 5.0f);
    style.CellPadding = ImVec2(8.0f, 4.0f);
    style.ItemSpacing = ImVec2(10.0f, 8.0f);
    style.ItemInnerSpacing = ImVec2(8.0f, 6.0f);
    style.IndentSpacing = 16.0f;
    style.ScrollbarSize = 9.0f;
    style.GrabMinSize = 9.0f;

    style.WindowRounding = 8.0f;
    style.ChildRounding = 6.0f;
    style.FrameRounding = 6.0f;
    style.PopupRounding = 8.0f;
    style.ScrollbarRounding = 12.0f;
    style.GrabRounding = 5.0f;
    style.TabRounding = 6.0f;

    style.WindowBorderSize = 1.0f;
    style.ChildBorderSize = 1.0f;
    style.PopupBorderSize = 1.0f;
    style.FrameBorderSize = 0.0f;

    style.Alpha = 1.0f;
    style.AntiAliasedLines = true;
    style.AntiAliasedLinesUseTex = true; 
    style.AntiAliasedFill = true;
    
    
    style.CircleTessellationMaxError = 0.18f;
    style.CurveTessellationTol = 0.6f;

    style.WindowTitleAlign = ImVec2(0.0f, 0.5f);

    ImVec4* colors = style.Colors;
    colors[ImGuiCol_Text] = ImVec4(0.945f, 0.961f, 0.976f, 1.00f);
    colors[ImGuiCol_TextDisabled] = ImVec4(0.424f, 0.486f, 0.580f, 1.00f);
    colors[ImGuiCol_WindowBg] = ImVec4(0.039f, 0.059f, 0.102f, 1.00f);
    colors[ImGuiCol_ChildBg] = ImVec4(0.039f, 0.059f, 0.102f, 1.00f);
    colors[ImGuiCol_PopupBg] = ImVec4(0.051f, 0.078f, 0.129f, 1.00f);
    colors[ImGuiCol_Border] = ImVec4(0.118f, 0.169f, 0.239f, 1.00f);
    colors[ImGuiCol_BorderShadow] = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);
    colors[ImGuiCol_FrameBg] = ImVec4(0.051f, 0.078f, 0.129f, 1.00f);
    colors[ImGuiCol_FrameBgHovered] = ImVec4(0.071f, 0.110f, 0.169f, 1.00f);
    colors[ImGuiCol_FrameBgActive] = ImVec4(0.094f, 0.141f, 0.212f, 1.00f);
    colors[ImGuiCol_TitleBg] = ImVec4(0.039f, 0.059f, 0.102f, 1.00f);
    colors[ImGuiCol_TitleBgActive] = ImVec4(0.051f, 0.078f, 0.129f, 1.00f);
    colors[ImGuiCol_TitleBgCollapsed] = ImVec4(0.039f, 0.059f, 0.102f, 1.00f);
    colors[ImGuiCol_MenuBarBg] = ImVec4(0.039f, 0.059f, 0.102f, 1.00f);
    colors[ImGuiCol_ScrollbarBg] = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);
    colors[ImGuiCol_ScrollbarGrab] = ImVec4(0.137f, 0.196f, 0.278f, 1.00f);
    colors[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.188f, 0.263f, 0.369f, 1.00f);
    colors[ImGuiCol_ScrollbarGrabActive] = ImVec4(0.247f, 0.337f, 0.463f, 1.00f);
    colors[ImGuiCol_CheckMark] = ImVec4(0.494f, 0.667f, 0.878f, 1.00f);
    colors[ImGuiCol_SliderGrab] = ImVec4(0.494f, 0.667f, 0.878f, 1.00f);
    colors[ImGuiCol_SliderGrabActive] = ImVec4(0.627f, 0.769f, 0.941f, 1.00f);
    colors[ImGuiCol_Button] = ImVec4(0.071f, 0.106f, 0.165f, 1.00f);
    colors[ImGuiCol_ButtonHovered] = ImVec4(0.098f, 0.149f, 0.220f, 1.00f);
    colors[ImGuiCol_ButtonActive] = ImVec4(0.122f, 0.180f, 0.259f, 1.00f);
    colors[ImGuiCol_Header] = ImVec4(0.098f, 0.149f, 0.220f, 1.00f);
    colors[ImGuiCol_HeaderHovered] = ImVec4(0.122f, 0.180f, 0.259f, 1.00f);
    colors[ImGuiCol_HeaderActive] = ImVec4(0.149f, 0.220f, 0.314f, 1.00f);
    colors[ImGuiCol_Separator] = ImVec4(0.118f, 0.169f, 0.239f, 1.00f);
    colors[ImGuiCol_SeparatorHovered] = ImVec4(1.00f, 1.00f, 1.00f, 0.16f);
    colors[ImGuiCol_SeparatorActive] = ImVec4(1.00f, 1.00f, 1.00f, 0.24f);
    colors[ImGuiCol_ResizeGrip] = ImVec4(1.00f, 1.00f, 1.00f, 0.00f);
    colors[ImGuiCol_ResizeGripHovered] = ImVec4(1.00f, 1.00f, 1.00f, 0.12f);
    colors[ImGuiCol_ResizeGripActive] = ImVec4(1.00f, 1.00f, 1.00f, 0.20f);
    colors[ImGuiCol_Tab] = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);
    colors[ImGuiCol_TabHovered] = ImVec4(1.00f, 1.00f, 1.00f, 0.08f);
    colors[ImGuiCol_TabActive] = ImVec4(1.00f, 1.00f, 1.00f, 0.10f);
    colors[ImGuiCol_TabUnfocused] = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);
    colors[ImGuiCol_TabUnfocusedActive] = ImVec4(1.00f, 1.00f, 1.00f, 0.06f);
    colors[ImGuiCol_PlotLines] = ImVec4(0.85f, 0.85f, 0.86f, 1.00f);
    colors[ImGuiCol_PlotLinesHovered] = ImVec4(1.00f, 1.00f, 1.00f, 1.00f);
    colors[ImGuiCol_PlotHistogram] = ImVec4(0.75f, 0.75f, 0.77f, 1.00f);
    colors[ImGuiCol_PlotHistogramHovered] = ImVec4(0.92f, 0.92f, 0.93f, 1.00f);
    colors[ImGuiCol_TableHeaderBg] = ImVec4(1.00f, 1.00f, 1.00f, 0.04f);
    colors[ImGuiCol_TableBorderStrong] = ImVec4(1.00f, 1.00f, 1.00f, 0.12f);
    colors[ImGuiCol_TableBorderLight] = ImVec4(1.00f, 1.00f, 1.00f, 0.06f);
    colors[ImGuiCol_TableRowBg] = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);
    colors[ImGuiCol_TableRowBgAlt] = ImVec4(1.00f, 1.00f, 1.00f, 0.03f);
    colors[ImGuiCol_TextSelectedBg] = ImVec4(1.00f, 1.00f, 1.00f, 0.16f);
    colors[ImGuiCol_DragDropTarget] = ImVec4(0.95f, 0.95f, 0.96f, 0.90f);
    colors[ImGuiCol_NavHighlight] = ImVec4(1.00f, 1.00f, 1.00f, 0.24f);
    colors[ImGuiCol_NavWindowingHighlight] = ImVec4(1.00f, 1.00f, 1.00f, 0.70f);
    colors[ImGuiCol_NavWindowingDimBg] = ImVec4(0.05f, 0.05f, 0.05f, 0.40f);
    colors[ImGuiCol_ModalWindowDimBg] = ImVec4(0.05f, 0.05f, 0.05f, 0.55f);

    style.ScaleAllSizes(dpi_scale);

    ui::GuiHost::logo_long_texture = vo::create_texture(
        reinterpret_cast<const unsigned char*>(ui::logo_long_pixels), static_cast<uint32_t>(ui::logo_long_width),
        static_cast<uint32_t>(ui::logo_long_height));

    ui::GuiHost::initialize();
    return true;
}
