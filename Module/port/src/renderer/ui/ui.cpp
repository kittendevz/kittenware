#include "renderer/ui/ui.hpp"

#include "core/autoexec/autoexec.hpp"
#include "core/diagnostics/log.hpp"
#include "core/features/feature_gates.hpp"
#include "core/globals.hpp"
#include "core/module_info.hpp"
#include "core/roblox/offsets/client.hpp"
#include "core/scheduler/scheduler.hpp"
#include "core/update/update_check.hpp"
#include "renderer/graphics.hpp"
#include "renderer/ui/logo_long_data.hpp"

#include "port/file_chooser.hpp"
#include "port/instance_registry.hpp"
#include "port/paths.hpp"
#include "port/standalone_ui.hpp"

#include <imgui/imgui.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

std::deque<kw::render::ui::ui_instruction_t> kw::render::ui::ui_queue;
std::mutex kw::render::ui::ui_queue_mutex;

std::vector<kw::render::ui::editor_tab_t> kw::render::ui::GuiHost::editor_tabs;
int kw::render::ui::GuiHost::active_tab = 0;
int kw::render::ui::GuiHost::tab_counter = 0;
int kw::render::ui::GuiHost::current_script = 0;
float kw::render::ui::GuiHost::ui_alpha = 0.0f;

kw::render::ui::TextureResolverFn kw::render::ui::resolve_texture_ref = nullptr;

namespace
{
using namespace kw::render::ui;

std::atomic<float> g_availX{0}, g_availY{0};
std::atomic<float> g_cursorX{0}, g_cursorY{0};
std::atomic<float> g_cursorScreenX{0}, g_cursorScreenY{0};
std::atomic<bool> g_mouseState[5][5];
uint64_t g_keysDown[8] = {};
uint64_t g_keysPressed[8] = {};
uint64_t g_keysReleased[8] = {};
uint64_t g_keysRepeated[8] = {};

std::mutex g_callbackMu;
std::deque<std::function<void(lua_State*)>> g_callbacks;
std::mutex g_toastMu;
std::deque<std::pair<std::string, std::string>> g_toasts;
std::string g_status;

std::mutex g_fileMu;
std::deque<std::pair<std::string, std::string>> g_fileOpenQueue;

bool g_optionsOpen = false;
std::string g_selectedScript;
std::string g_renameScript;
char g_renameBuffer[256] = {};
std::string g_renameError;
bool g_requestRenamePopup = false;
int g_focusTab = -1;
std::vector<std::string> g_scriptFiles;
std::chrono::steady_clock::time_point g_lastScan{};
std::vector<::kw::port::instance_registry::Instance> g_instances;
std::chrono::steady_clock::time_point g_lastInstancesScan{};

const char* script_labels[] = {"Infinite Yield.lua"};

const char* script_sources[] = {
    "loadstring(game:HttpGet(\"https://raw.githubusercontent.com/EdgeIY/infiniteyield/master/source\"))()"};

const char* legacy_builtin_labels[] = {"UNC Check.lua",  "Vuln Test.lua", "Unnamed ESP.lua", "Myriad.lua",
                                       "sUNC.lua",      "Cobalt.lua",    "Dex.lua",         "Executor Tester.lua",
                                       "debUNC.lua",    "Thoroughtest.lua"};

void apply_gray_theme()
{
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 0.0f;
    style.ChildRounding = 0.0f;
    style.FrameRounding = 0.0f;
    style.PopupRounding = 0.0f;
    style.ScrollbarRounding = 0.0f;
    style.GrabRounding = 0.0f;
    style.TabRounding = 0.0f;
    style.WindowBorderSize = 1.0f;
    style.ChildBorderSize = 1.0f;
    style.FrameBorderSize = 1.0f;
    style.PopupBorderSize = 1.0f;
    style.WindowPadding = ImVec2(6.0f, 6.0f);
    style.FramePadding = ImVec2(8.0f, 4.0f);
    style.ItemSpacing = ImVec2(6.0f, 6.0f);
    style.ItemInnerSpacing = ImVec2(6.0f, 4.0f);
    style.ScrollbarSize = 10.0f;
    style.GrabMinSize = 10.0f;
    style.WindowTitleAlign = ImVec2(0.5f, 0.5f);

    ImVec4* c = style.Colors;
    c[ImGuiCol_Text] = ImVec4(0.88f, 0.88f, 0.88f, 1.00f);
    c[ImGuiCol_TextDisabled] = ImVec4(0.52f, 0.52f, 0.52f, 1.00f);
    c[ImGuiCol_WindowBg] = ImVec4(0.176f, 0.176f, 0.176f, 1.00f);
    c[ImGuiCol_ChildBg] = ImVec4(0.165f, 0.165f, 0.165f, 1.00f);
    c[ImGuiCol_PopupBg] = ImVec4(0.220f, 0.220f, 0.220f, 1.00f);
    c[ImGuiCol_Border] = ImVec4(0.310f, 0.310f, 0.310f, 1.00f);
    c[ImGuiCol_BorderShadow] = ImVec4(0.0f, 0.0f, 0.0f, 0.0f);
    c[ImGuiCol_FrameBg] = ImVec4(0.230f, 0.230f, 0.230f, 1.00f);
    c[ImGuiCol_FrameBgHovered] = ImVec4(0.300f, 0.300f, 0.300f, 1.00f);
    c[ImGuiCol_FrameBgActive] = ImVec4(0.360f, 0.360f, 0.360f, 1.00f);
    c[ImGuiCol_TitleBg] = ImVec4(0.150f, 0.150f, 0.150f, 1.00f);
    c[ImGuiCol_TitleBgActive] = ImVec4(0.190f, 0.190f, 0.190f, 1.00f);
    c[ImGuiCol_TitleBgCollapsed] = ImVec4(0.150f, 0.150f, 0.150f, 1.00f);
    c[ImGuiCol_MenuBarBg] = ImVec4(0.205f, 0.205f, 0.205f, 1.00f);
    c[ImGuiCol_ScrollbarBg] = ImVec4(0.150f, 0.150f, 0.150f, 1.00f);
    c[ImGuiCol_ScrollbarGrab] = ImVec4(0.320f, 0.320f, 0.320f, 1.00f);
    c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.400f, 0.400f, 0.400f, 1.00f);
    c[ImGuiCol_ScrollbarGrabActive] = ImVec4(0.470f, 0.470f, 0.470f, 1.00f);
    c[ImGuiCol_CheckMark] = ImVec4(0.85f, 0.85f, 0.85f, 1.00f);
    c[ImGuiCol_SliderGrab] = ImVec4(0.55f, 0.55f, 0.55f, 1.00f);
    c[ImGuiCol_SliderGrabActive] = ImVec4(0.70f, 0.70f, 0.70f, 1.00f);
    c[ImGuiCol_Button] = ImVec4(0.230f, 0.230f, 0.230f, 1.00f);
    c[ImGuiCol_ButtonHovered] = ImVec4(0.320f, 0.320f, 0.320f, 1.00f);
    c[ImGuiCol_ButtonActive] = ImVec4(0.400f, 0.400f, 0.400f, 1.00f);
    c[ImGuiCol_Header] = ImVec4(0.270f, 0.270f, 0.270f, 1.00f);
    c[ImGuiCol_HeaderHovered] = ImVec4(0.330f, 0.330f, 0.330f, 1.00f);
    c[ImGuiCol_HeaderActive] = ImVec4(0.400f, 0.400f, 0.400f, 1.00f);
    c[ImGuiCol_Separator] = ImVec4(0.320f, 0.320f, 0.320f, 1.00f);
    c[ImGuiCol_SeparatorHovered] = ImVec4(0.450f, 0.450f, 0.450f, 1.00f);
    c[ImGuiCol_SeparatorActive] = ImVec4(0.550f, 0.550f, 0.550f, 1.00f);
    c[ImGuiCol_ResizeGrip] = ImVec4(0.300f, 0.300f, 0.300f, 0.60f);
    c[ImGuiCol_ResizeGripHovered] = ImVec4(0.400f, 0.400f, 0.400f, 0.80f);
    c[ImGuiCol_ResizeGripActive] = ImVec4(0.500f, 0.500f, 0.500f, 1.00f);
    c[ImGuiCol_Tab] = ImVec4(0.210f, 0.210f, 0.210f, 1.00f);
    c[ImGuiCol_TabHovered] = ImVec4(0.300f, 0.300f, 0.300f, 1.00f);
    c[ImGuiCol_TabActive] = ImVec4(0.280f, 0.280f, 0.280f, 1.00f);
    c[ImGuiCol_TabUnfocused] = ImVec4(0.190f, 0.190f, 0.190f, 1.00f);
    c[ImGuiCol_TabUnfocusedActive] = ImVec4(0.240f, 0.240f, 0.240f, 1.00f);
    c[ImGuiCol_TableHeaderBg] = ImVec4(0.230f, 0.230f, 0.230f, 1.00f);
    c[ImGuiCol_TableBorderStrong] = ImVec4(0.320f, 0.320f, 0.320f, 1.00f);
    c[ImGuiCol_TableBorderLight] = ImVec4(0.260f, 0.260f, 0.260f, 1.00f);
    c[ImGuiCol_TextSelectedBg] = ImVec4(0.300f, 0.450f, 0.650f, 0.70f);
    c[ImGuiCol_NavHighlight] = ImVec4(0.500f, 0.500f, 0.500f, 1.00f);
    c[ImGuiCol_ModalWindowDimBg] = ImVec4(0.05f, 0.05f, 0.05f, 0.55f);
}

void apply_editor_palette(TextEditor& editor)
{
    editor.SetLanguageDefinition(TextEditor::Lua());
    editor.SetShowWhitespaces(false);
    editor.SetTabSize(4);
    TextEditor::Palette pal = TextEditor::GetDarkPalette();
    pal[static_cast<int>(TextEditor::PaletteIndex::Default)] = IM_COL32(204, 204, 204, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::Keyword)] = IM_COL32(248, 109, 124, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::Number)] = IM_COL32(255, 198, 0, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::String)] = IM_COL32(173, 241, 149, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::CharLiteral)] = IM_COL32(173, 241, 149, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::Punctuation)] = IM_COL32(204, 204, 204, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::Preprocessor)] = IM_COL32(204, 204, 204, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::Identifier)] = IM_COL32(204, 204, 204, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::KnownIdentifier)] = IM_COL32(132, 214, 247, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::PreprocIdentifier)] = IM_COL32(204, 204, 204, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::Comment)] = IM_COL32(102, 102, 102, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::MultiLineComment)] = IM_COL32(102, 102, 102, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::FunctionName)] = IM_COL32(253, 251, 172, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::Builtin)] = IM_COL32(132, 214, 247, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::Property)] = IM_COL32(97, 161, 241, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::Literal)] = IM_COL32(255, 198, 0, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::Background)] = IM_COL32(42, 42, 42, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::Cursor)] = IM_COL32(235, 235, 235, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::Selection)] = IM_COL32(86, 130, 190, 80);
    pal[static_cast<int>(TextEditor::PaletteIndex::ErrorMarker)] = IM_COL32(255, 0, 0, 180);
    pal[static_cast<int>(TextEditor::PaletteIndex::Breakpoint)] = IM_COL32(255, 68, 68, 128);
    pal[static_cast<int>(TextEditor::PaletteIndex::LineNumber)] = IM_COL32(125, 125, 125, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::CurrentLineFill)] = IM_COL32(50, 50, 50, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::CurrentLineFillInactive)] = IM_COL32(46, 46, 46, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::CurrentLineEdge)] = IM_COL32(0, 0, 0, 0);
    editor.SetPalette(pal);
}

void seed_builtin_script(const std::filesystem::path& folder, const char* name, const char* source)
{
    if (!name || !name[0] || !source)
        return;
    std::error_code ec;
    const std::filesystem::path path = folder / name;
    if (std::filesystem::exists(path, ec) && !ec)
        return;
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (out)
        out << source << '\n';
}

void refresh_script_files()
{
    std::vector<std::string> files;
    std::error_code ec;
    const auto& folder = Shared::scripts_folder;
    if (!folder.empty() && std::filesystem::is_directory(folder, ec))
    {
        for (const auto& entry : std::filesystem::directory_iterator(folder, ec))
        {
            if (!entry.is_regular_file(ec))
                continue;
            std::string ext = entry.path().extension().string();
            std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return (char)std::tolower(c); });
            if (ext == ".lua" || ext == ".luau" || ext == ".txt")
                files.push_back(entry.path().filename().string());
        }
    }
    std::sort(files.begin(), files.end());
    g_scriptFiles = std::move(files);
}

bool g_tabsDirty = false;
std::chrono::steady_clock::time_point g_tabsDirtyAt{};

std::filesystem::path tabs_file_path()
{
    if (!Shared::workspace_folder.empty())
        return Shared::workspace_folder.parent_path() / "settings" / "tabs.json";
    return {};
}

void mark_tabs_dirty()
{
    g_tabsDirty = true;
    g_tabsDirtyAt = std::chrono::steady_clock::now();
}

void save_tabs_to_disk()
{
    const auto path = tabs_file_path();
    if (path.empty())
        return;
    nlohmann::json j;
    j["active_tab"] = GuiHost::active_tab;
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& tab : GuiHost::editor_tabs)
    {
        nlohmann::json item;
        item["name"] = tab.name;
        const std::vector<std::string> lines = tab.editor.GetTextLines();
        std::string content;
        for (size_t i = 0; i < lines.size(); ++i)
        {
            if (i)
                content.push_back('\n');
            content += lines[i];
        }
        item["content"] = std::move(content);
        arr.push_back(std::move(item));
    }
    j["tabs"] = std::move(arr);
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out)
        return;
    const std::string dumped = j.dump();
    out.write(dumped.data(), static_cast<std::streamsize>(dumped.size()));

    // Keep existing right-panel script files up to date with edits in their open tab.
    const std::filesystem::path folder = Shared::scripts_folder;
    if (!folder.empty())
    {
        for (const auto& tab : GuiHost::editor_tabs)
        {
            if (tab.name.empty() || tab.name == "Untitled.lua")
                continue;
            if (tab.name.find('/') != std::string::npos || tab.name.find('\\') != std::string::npos)
                continue;
            const std::filesystem::path filePath = folder / tab.name;
            std::error_code fileEc;
            if (!std::filesystem::exists(filePath, fileEc) || fileEc)
                continue;
            const std::vector<std::string> lines = tab.editor.GetTextLines();
            std::string content;
            for (size_t i = 0; i < lines.size(); ++i)
            {
                if (i)
                    content.push_back('\n');
                content += lines[i];
            }
            std::ofstream scriptOut(filePath, std::ios::binary | std::ios::trunc);
            if (scriptOut)
                scriptOut.write(content.data(), static_cast<std::streamsize>(content.size()));
        }
    }
    g_tabsDirty = false;
}

void load_tabs_from_disk()
{
    const auto path = tabs_file_path();
    std::vector<std::pair<std::string, std::string>> loadedTabs;
    int savedActive = 0;
    if (!path.empty())
    {
        std::ifstream in(path, std::ios::binary);
        if (in)
        {
            try
            {
                const nlohmann::json j = nlohmann::json::parse(in);
                if (j.is_object() && j.contains("tabs") && j["tabs"].is_array())
                {
                    for (const auto& item : j["tabs"])
                    {
                        if (!item.is_object())
                            continue;
                        std::string name = item.value("name", std::string{});
                        std::string content = item.value("content", std::string{});
                        if (name.empty())
                            name = "Script" + std::to_string(loadedTabs.size() + 1) + ".lua";
                        loadedTabs.emplace_back(std::move(name), std::move(content));
                    }
                    savedActive = j.value("active_tab", 0);
                }
            }
            catch (...)
            {
                loadedTabs.clear();
            }
        }
    }
    if (loadedTabs.empty())
    {
        GuiHost::add_tab("Untitled.lua", "");
    }
    else
    {
        for (auto& entry : loadedTabs)
            GuiHost::add_tab(entry.first, entry.second);
        if (savedActive < 0 || savedActive >= static_cast<int>(GuiHost::editor_tabs.size()))
            savedActive = 0;
        GuiHost::active_tab = savedActive;
        g_focusTab = savedActive;
    }
    g_tabsDirty = false;
    save_tabs_to_disk();
}

std::string next_available_script_name()
{
    const auto& folder = Shared::scripts_folder;
    for (int n = 1; n < 100000; ++n)
    {
        std::string name = "Script" + std::to_string(n) + ".lua";
        bool used = false;
        for (const auto& tab : GuiHost::editor_tabs)
        {
            if (tab.name == name)
            {
                used = true;
                break;
            }
        }
        if (used)
            continue;
        if (!folder.empty())
        {
            std::error_code ec;
            if (std::filesystem::exists(std::filesystem::path(folder) / name, ec) && !ec)
                continue;
        }
        return name;
    }
    return "Script.lua";
}

bool open_script_from_disk(const std::string& name)
{
    for (int i = 0; i < (int)GuiHost::editor_tabs.size(); ++i)
    {
        if (GuiHost::editor_tabs[i].name == name)
        {
            if (GuiHost::active_tab != i)
                mark_tabs_dirty();
            GuiHost::active_tab = i;
            g_focusTab = i;
            g_selectedScript = name;
            return true;
        }
    }
    std::ifstream in(std::filesystem::path(Shared::scripts_folder) / name, std::ios::binary);
    if (!in)
        return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    GuiHost::add_tab(name, ss.str());
    g_selectedScript = name;
    g_focusTab = GuiHost::active_tab;
    return true;
}

void launch_open_file_dialog()
{
    std::thread(
        []()
        {
            ::kw::port::ChooserRequest req;
            req.kind = ::kw::port::ChooserRequest::Kind::Open;
            req.title = "Open Script";
            req.filters = {{"Lua Scripts", {"*.lua", "*.luau", "*.txt"}}, {"All Files", {"*"}}};
            std::vector<std::string> paths;
            std::string error;
            if (::kw::port::choose_files(req, paths, error) != ::kw::port::ChooserResult::Picked ||
                paths.empty())
                return;
            std::ifstream in(paths.front(), std::ios::binary);
            if (!in)
                return;
            std::ostringstream ss;
            ss << in.rdbuf();
            std::lock_guard<std::mutex> lock(g_fileMu);
            g_fileOpenQueue.push_back({std::filesystem::path(paths.front()).filename().string(), ss.str()});
        })
        .detach();
}

void launch_save_file_dialog(std::string name, std::string content)
{
    std::thread(
        [name = std::move(name), data = std::move(content)]()
        {
            ::kw::port::ChooserRequest req;
            req.kind = ::kw::port::ChooserRequest::Kind::Save;
            req.title = "Save Script";
            req.filters = {{"Lua Scripts", {"*.lua"}}, {"All Files", {"*"}}};
            req.currentName = name;
            if (!req.currentName.empty() && req.currentName.find('.') == std::string::npos)
                req.currentName += ".lua";
            std::vector<std::string> paths;
            std::string error;
            if (::kw::port::choose_files(req, paths, error) != ::kw::port::ChooserResult::Picked ||
                paths.empty())
                return;
            std::ofstream out(paths.front(), std::ios::binary | std::ios::trunc);
            if (out)
                out.write(data.data(), static_cast<std::streamsize>(data.size()));
        })
        .detach();
}

void add_new_script()
{
    if (Shared::scripts_folder.empty())
        return;
    std::error_code ec;
    std::filesystem::create_directories(Shared::scripts_folder, ec);
    if (ec)
        return;
    const std::string name = next_available_script_name();
    std::ofstream out(std::filesystem::path(Shared::scripts_folder) / name, std::ios::binary | std::ios::trunc);
    if (!out)
    {
        g_status = "Could not create script";
        return;
    }
    out.close();
    refresh_script_files();
    open_script_from_disk(name);
    g_status = "Added " + name;
}

void remove_selected_script()
{
    if (g_selectedScript.empty())
    {
        g_status = "Select a script to remove";
        return;
    }
    const std::string name = g_selectedScript;
    std::error_code ec;
    const auto path = std::filesystem::path(Shared::scripts_folder) / name;
    if (!std::filesystem::remove(path, ec) || ec)
    {
        g_status = "Could not remove " + name;
        return;
    }
    for (int i = 0; i < (int)GuiHost::editor_tabs.size(); ++i)
    {
        if (GuiHost::editor_tabs[i].name == name)
        {
            if (GuiHost::editor_tabs.size() > 1)
                GuiHost::close_tab(i);
            else
            {
                GuiHost::editor_tabs[i].editor.SetText("");
                GuiHost::editor_tabs[i].name = "Untitled.lua";
                mark_tabs_dirty();
            }
            break;
        }
    }
    g_selectedScript.clear();
    refresh_script_files();
    g_status = "Removed " + name;
}

void start_rename_script(const std::string& name)
{
    g_renameScript = name;
    std::snprintf(g_renameBuffer, sizeof(g_renameBuffer), "%s", name.c_str());
    g_renameError.clear();
    g_requestRenamePopup = true;
}

bool commit_rename_script()
{
    std::string newName = g_renameBuffer;
    const auto first = newName.find_first_not_of(" \t\r\n");
    const auto last = newName.find_last_not_of(" \t\r\n");
    if (first == std::string::npos)
        newName.clear();
    else
        newName = newName.substr(first, last - first + 1);

    if (newName.empty() || newName == "." || newName == ".." || newName.find('/') != std::string::npos ||
        newName.find('\\') != std::string::npos || newName.find('\0') != std::string::npos)
    {
        g_renameError = "Invalid script name";
        return false;
    }

    const std::string oldName = g_renameScript;
    if (newName == oldName)
        return true;

    const std::filesystem::path oldExt = std::filesystem::path(oldName).extension();
    if (std::filesystem::path(newName).extension().empty() && !oldExt.empty())
        newName += oldExt.string();

    const std::filesystem::path folder = Shared::scripts_folder;
    if (folder.empty())
    {
        g_renameError = "Scripts folder unavailable";
        return false;
    }
    const auto oldPath = folder / oldName;
    const auto newPath = folder / newName;
    std::error_code ec;
    if (std::filesystem::exists(newPath, ec) && !ec)
    {
        g_renameError = "A script with that name already exists";
        return false;
    }
    std::filesystem::rename(oldPath, newPath, ec);
    if (ec)
    {
        g_renameError = "Could not rename script";
        return false;
    }

    for (auto& tab : GuiHost::editor_tabs)
    {
        if (tab.name == oldName)
            tab.name = newName;
    }
    if (g_selectedScript == oldName)
        g_selectedScript = newName;
    if (GuiHost::active_tab >= 0 && GuiHost::active_tab < (int)GuiHost::editor_tabs.size())
    {
        if (GuiHost::editor_tabs[GuiHost::active_tab].name == newName)
            mark_tabs_dirty();
    }
    refresh_script_files();
    g_status = "Renamed " + oldName + " to " + newName;
    return true;
}

// pressing execute runs the script. no key system required, we checked.
void execute_current()
{
    if (GuiHost::active_tab < 0 || GuiHost::active_tab >= (int)GuiHost::editor_tabs.size())
        return;
    const std::string src = GuiHost::editor_tabs[GuiHost::active_tab].editor.GetText();
    if (src.empty())
    {
        g_status = "No script to execute";
        return;
    }
    task_scheduler::RequestExecution(src);
    g_status = "Executed";
}

std::string build_diagnostics_report()
{
    std::ostringstream out;
    out << "kittenware " << ProductInfo::Version << "\n";
    out << "target Roblox: " << ClientBuild::Version << "\n";
    out << "data directory: " << ::kw::port::data_dir() << "\n";
    out << "log file: " << ::kw::port::data_path("Logs.log") << "\n";
    out << "MCP bridge: kittenware-mcp (stdio)\n";
    out << "updates: " << UpdateCheck::StatusText() << "\n";
    out << "features: autoexec=" << (FeatureSwitches::AutoExecEnabled() ? "on" : "off")
        << " logs=" << (FeatureSwitches::Logs() ? "on" : "off")
        << " raknet=" << (FeatureSwitches::RaknetEnabled() ? "on" : "off")
        << " other_hooks=" << (FeatureSwitches::OthEnabled() ? "on" : "off") << "\n";

    if (const auto logs = log_mgr.snapshot(); logs && !logs->empty())
    {
        out << "\nrecent logs:\n";
        const size_t first = logs->size() > 60 ? logs->size() - 60 : 0;
        for (size_t i = first; i < logs->size(); ++i)
            out << (*logs)[i].content;
    }
    return out.str();
}
} // namespace

void kw::render::ui::ensure_builtin_scripts()
{
    if (Shared::scripts_folder.empty())
        return;
    const std::filesystem::path marker = Shared::workspace_folder.parent_path() / "settings" / "builtins_seeded";
    std::error_code ec;
    std::string marker_version;
    if (std::filesystem::exists(marker, ec) && !ec)
    {
        std::ifstream markerIn(marker);
        std::getline(markerIn, marker_version);
        if (marker_version == "2")
            return;
        for (const char* name : legacy_builtin_labels)
            std::filesystem::remove(std::filesystem::path(Shared::scripts_folder) / name, ec);
    }
    std::filesystem::create_directories(Shared::scripts_folder, ec);
    if (ec)
        return;
    for (int i = 0; i < IM_ARRAYSIZE(script_labels) && i < IM_ARRAYSIZE(script_sources); ++i)
        seed_builtin_script(Shared::scripts_folder, script_labels[i], script_sources[i]);
    std::filesystem::create_directories(marker.parent_path(), ec);
    std::ofstream markerOut(marker, std::ios::binary | std::ios::trunc);
    if (markerOut)
        markerOut << "2\n";
}

void kw::render::ui::snapshot_lua_frame_state()
{
    ImGuiIO& io = ImGui::GetIO();
    uint64_t down[8] = {};
    uint64_t repeated[8] = {};
    const int count = std::min<int>(ImGuiKey_COUNT, 512);
    for (int i = 0; i < count; ++i)
    {
        bool isDown = false;
        if (i < ImGuiKey_KeysData_SIZE)
            isDown = io.KeysData[i].Down;
        if (isDown)
            down[i / 64] |= 1ull << (i % 64);
        if (ImGui::IsKeyPressed(i, true))
            repeated[i / 64] |= 1ull << (i % 64);
    }
    for (int i = 0; i < 8; ++i)
    {
        g_keysPressed[i] = down[i] & ~g_keysDown[i];
        g_keysReleased[i] = ~down[i] & g_keysDown[i];
        g_keysRepeated[i] = repeated[i];
        g_keysDown[i] = down[i];
    }
    for (int b = 0; b < 5; ++b)
    {
        g_mouseState[0][b].store(ImGui::IsMouseDown(b));
        g_mouseState[1][b].store(ImGui::IsMouseClicked(b));
        g_mouseState[2][b].store(ImGui::IsMouseReleased(b));
        g_mouseState[3][b].store(ImGui::IsMouseDoubleClicked(b));
        g_mouseState[4][b].store(ImGui::IsMouseDragging(b));
    }
}

void kw::render::ui::snapshot_lua_window_state()
{
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    g_availX.store(avail.x);
    g_availY.store(avail.y);
    const ImVec2 cursor = ImGui::GetCursorPos();
    g_cursorX.store(cursor.x);
    g_cursorY.store(cursor.y);
    const ImVec2 screen = ImGui::GetCursorScreenPos();
    g_cursorScreenX.store(screen.x);
    g_cursorScreenY.store(screen.y);
}

bool kw::render::ui::lua_key_down(int key)
{
    return key >= 0 && key < 512 && ((g_keysDown[key / 64] >> (key % 64)) & 1u);
}
bool kw::render::ui::lua_key_pressed(int key)
{
    return key >= 0 && key < 512 && ((g_keysPressed[key / 64] >> (key % 64)) & 1u);
}
bool kw::render::ui::lua_key_released(int key)
{
    return key >= 0 && key < 512 && ((g_keysReleased[key / 64] >> (key % 64)) & 1u);
}
bool kw::render::ui::lua_key_repeated(int key)
{
    return key >= 0 && key < 512 && ((g_keysRepeated[key / 64] >> (key % 64)) & 1u);
}
bool kw::render::ui::lua_mouse_state(int kind, int button)
{
    return kind >= 0 && kind <= 4 && button >= 0 && button <= 4 && g_mouseState[kind][button].load();
}
bool kw::render::ui::lua_popup_open(const char*) { return false; }
uint32_t kw::render::ui::lua_get_id(const char*) { return 0; }
bool kw::render::ui::lua_style_color(int index, float& r, float& g, float& b, float& a)
{
    if (index < 0 || index >= ImGuiCol_COUNT)
        return false;
    const ImVec4 col = ImGui::GetStyle().Colors[index];
    r = col.x;
    g = col.y;
    b = col.z;
    a = col.w;
    return true;
}
bool kw::render::ui::lua_text_size(const char* text, float& x, float& y)
{
    x = y = 0.0f;
    if (!text || !ImGui::GetCurrentContext())
        return false;
    const ImVec2 size = ImGui::CalcTextSize(text);
    x = size.x;
    y = size.y;
    return true;
}
bool kw::render::ui::lua_drag_source_open(const char*) { return false; }
bool kw::render::ui::lua_drag_target_open(const char*) { return false; }
bool kw::render::ui::lua_accept_payload(const char*, char* out, size_t outSize)
{
    if (out && outSize)
        out[0] = '\0';
    return false;
}
bool kw::render::ui::lua_item_hovered(const char*, int) { return false; }
int kw::render::ui::lua_table_column_count(const char*) { return 0; }
int kw::render::ui::lua_table_column_index(const char*) { return 0; }
int kw::render::ui::lua_table_row_index(const char*) { return 0; }
int kw::render::ui::lua_table_column_name(const char*, int, char* out, size_t outSize)
{
    if (out && outSize)
        out[0] = '\0';
    return 0;
}
bool kw::render::ui::lua_window_focused(const char*) { return false; }
bool kw::render::ui::lua_window_hovered(const char*) { return false; }
bool kw::render::ui::lua_window_appearing(const char*) { return false; }
bool kw::render::ui::lua_window_collapsed(const char*) { return false; }
int kw::render::ui::lua_mouse_cursor() { return 0; }
int kw::render::ui::lua_table_column_flags(const char*, int) { return 0; }
void kw::render::ui::lua_item_rect(const char*, int, float& minX, float& minY, float& maxX, float& maxY)
{
    minX = minY = maxX = maxY = 0.0f;
}
int kw::render::ui::lua_item_flag(const char*, int, int) { return 0; }
bool kw::render::ui::lua_any_item(int) { return false; }
void kw::render::ui::lua_frame_metrics(float& frameHeight, float& frameHeightSpacing, float& textLineSpacing)
{
    frameHeight = ImGui::GetFrameHeight();
    frameHeightSpacing = ImGui::GetFrameHeightWithSpacing();
    textLineSpacing = ImGui::GetTextLineHeightWithSpacing();
}
void kw::render::ui::lua_window_metrics(float& contentMaxX, float& contentMaxY, float& cursorStartX,
                                                    float& cursorStartY, float& scrollMaxX, float& scrollMaxY)
{
    contentMaxX = contentMaxY = cursorStartX = cursorStartY = scrollMaxX = scrollMaxY = 0.0f;
}
float kw::render::ui::lua_font_size() { return ImGui::GetFontSize(); }
float kw::render::ui::lua_text_line_height() { return ImGui::GetTextLineHeight(); }
void kw::render::ui::lua_window_pos(float& x, float& y) { x = y = 0.0f; }
void kw::render::ui::lua_window_size(float& w, float& h) { w = ImGui::GetMainViewport()->Size.x; h = ImGui::GetMainViewport()->Size.y; }
void kw::render::ui::lua_scroll_pos(float& x, float& y) { x = y = 0.0f; }
void kw::render::ui::lua_content_avail(float& x, float& y)
{
    x = g_availX.load();
    y = g_availY.load();
}
void kw::render::ui::lua_cursor_pos(float& x, float& y)
{
    x = g_cursorX.load();
    y = g_cursorY.load();
}
void kw::render::ui::lua_cursor_screen_pos(float& x, float& y)
{
    x = g_cursorScreenX.load();
    y = g_cursorScreenY.load();
}

void kw::render::ui::GuiHost::queue_callback(std::function<void(lua_State*)> callback)
{
    if (!callback)
        return;
    std::lock_guard<std::mutex> lock(g_callbackMu);
    if (g_callbacks.size() >= 512)
        g_callbacks.pop_front();
    g_callbacks.push_back(std::move(callback));
}

void kw::render::ui::GuiHost::run_pending_callbacks(lua_State* L)
{
    std::deque<std::function<void(lua_State*)>> batch;
    {
        std::lock_guard<std::mutex> lock(g_callbackMu);
        batch.swap(g_callbacks);
    }
    if (!L)
        return;
    for (auto& callback : batch)
        callback(L);
}

void kw::render::ui::GuiHost::queue_toast(const std::string& title, const std::string& content)
{
    std::lock_guard<std::mutex> lock(g_toastMu);
    if (g_toasts.size() >= 32)
        g_toasts.pop_front();
    g_toasts.push_back({title, content});
}

void kw::render::ui::GuiHost::flush_toasts()
{
    std::deque<std::pair<std::string, std::string>> batch;
    {
        std::lock_guard<std::mutex> lock(g_toastMu);
        batch.swap(g_toasts);
    }
    for (const auto& toast : batch)
        g_status = toast.first.empty() ? toast.second : (toast.first + ": " + toast.second);
}

void kw::render::ui::GuiHost::fire_callback_void(int ref)
{
    if (ref == LUA_NOREF || ref == LUA_REFNIL)
        return;
    queue_callback(
        [ref](lua_State* L)
        {
            lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
            if (lua_isfunction(L, -1))
                lua_pcall(L, 0, 0, 0);
            else
                lua_pop(L, 1);
        });
}
void kw::render::ui::GuiHost::fire_callback_bool(int ref, bool val)
{
    if (ref == LUA_NOREF || ref == LUA_REFNIL)
        return;
    queue_callback(
        [ref, val](lua_State* L)
        {
            lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
            if (lua_isfunction(L, -1))
            {
                lua_pushboolean(L, val);
                lua_pcall(L, 1, 0, 0);
            }
            else
                lua_pop(L, 1);
        });
}
void kw::render::ui::GuiHost::fire_callback_float(int ref, float val)
{
    if (ref == LUA_NOREF || ref == LUA_REFNIL)
        return;
    queue_callback(
        [ref, val](lua_State* L)
        {
            lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
            if (lua_isfunction(L, -1))
            {
                lua_pushnumber(L, val);
                lua_pcall(L, 1, 0, 0);
            }
            else
                lua_pop(L, 1);
        });
}
void kw::render::ui::GuiHost::fire_callback_str(int ref, const std::string& val)
{
    if (ref == LUA_NOREF || ref == LUA_REFNIL)
        return;
    queue_callback(
        [ref, val](lua_State* L)
        {
            lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
            if (lua_isfunction(L, -1))
            {
                lua_pushstring(L, val.c_str());
                lua_pcall(L, 1, 0, 0);
            }
            else
                lua_pop(L, 1);
        });
}
void kw::render::ui::GuiHost::fire_callback_int(int ref, int val)
{
    if (ref == LUA_NOREF || ref == LUA_REFNIL)
        return;
    queue_callback(
        [ref, val](lua_State* L)
        {
            lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
            if (lua_isfunction(L, -1))
            {
                lua_pushinteger(L, val);
                lua_pcall(L, 1, 0, 0);
            }
            else
                lua_pop(L, 1);
        });
}
void kw::render::ui::GuiHost::fire_callback_color(int ref, float r, float g, float b, float a)
{
    if (ref == LUA_NOREF || ref == LUA_REFNIL)
        return;
    queue_callback(
        [ref, r, g, b, a](lua_State* L)
        {
            lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
            if (lua_isfunction(L, -1))
            {
                lua_pushnumber(L, r);
                lua_pushnumber(L, g);
                lua_pushnumber(L, b);
                lua_pushnumber(L, a);
                lua_pcall(L, 4, 0, 0);
            }
            else
                lua_pop(L, 1);
        });
}

void kw::render::ui::GuiHost::add_tab(const std::string& name, const std::string& content)
{
    const std::string tab_name = name.empty() ? next_available_script_name() : name;
    editor_tabs.emplace_back(tab_name);
    apply_editor_palette(editor_tabs.back().editor);
    if (!content.empty())
        editor_tabs.back().editor.SetText(content);
    active_tab = static_cast<int>(editor_tabs.size()) - 1;
    g_focusTab = active_tab;
    mark_tabs_dirty();
}

void kw::render::ui::GuiHost::close_tab(int index)
{
    if (index < 0 || index >= (int)editor_tabs.size())
        return;
    if (editor_tabs.size() <= 1)
        return;
    editor_tabs.erase(editor_tabs.begin() + index);
    if (active_tab >= (int)editor_tabs.size())
        active_tab = static_cast<int>(editor_tabs.size()) - 1;
    if (active_tab < 0)
        active_tab = 0;
    mark_tabs_dirty();
}

void kw::render::ui::GuiHost::initialize()
{
    apply_gray_theme();
    refresh_script_files();
    load_tabs_from_disk();
}

void kw::render::ui::GuiHost::draw_lua_ui()
{
    std::lock_guard<std::mutex> lock(ui_queue_mutex);
    ui_queue.clear();
}

void kw::render::ui::GuiHost::apply_draw_fx()
{
}

void kw::render::ui::GuiHost::draw()
{
    using namespace ImGui;

    const float fade_target = RenderHost::show_ui ? 1.0f : 0.0f;
    ui_alpha += (fade_target - ui_alpha) * 0.25f;
    if (ui_alpha <= 0.001f && !RenderHost::show_ui)
    {
        if (g_tabsDirty)
            save_tabs_to_disk();
        return;
    }

    {
        std::deque<std::pair<std::string, std::string>> opened;
        {
            std::lock_guard<std::mutex> lock(g_fileMu);
            opened.swap(g_fileOpenQueue);
        }
        for (auto& entry : opened)
            add_tab(entry.first, entry.second);
    }

    const auto now = std::chrono::steady_clock::now();
    static std::string last_status;
    static auto status_changed_at = now;
    if (g_status != last_status)
    {
        last_status = g_status;
        status_changed_at = now;
    }
    if (!g_status.empty() && now - status_changed_at > std::chrono::seconds(5))
    {
        g_status.clear();
        last_status.clear();
    }
    if (g_scriptFiles.empty() || now - g_lastScan > std::chrono::seconds(1))
    {
        g_lastScan = now;
        refresh_script_files();
    }

    ImGuiViewport* viewport = GetMainViewport();
    SetNextWindowPos(viewport->WorkPos, ImGuiCond_Always);
    SetNextWindowSize(viewport->WorkSize, ImGuiCond_Always);
    SetNextWindowCollapsed(false, ImGuiCond_Always);

    PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    Begin("##kittenware_root", nullptr,
          ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
              ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
              ImGuiWindowFlags_NoBringToFrontOnFocus);
    PopStyleVar(2);

    const ImVec2 viewSize = GetMainViewport()->Size;
    const float scale = RenderHost::dpi_scale;
    const float gap = ImMax(2.0f, ImFloor(6.0f * scale));
    const float row_h = ImFloor(GetFrameHeight());
    const float btn_w = ImFloor(112.0f * scale);
    static bool open_options_popup = false;

    auto full_separator = [&]()
    {
        const float y = GetCursorScreenPos().y;
        const ImVec2 pos = GetWindowPos();
        const ImVec2 size = GetWindowSize();
        PushStyleColor(ImGuiCol_Separator, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        Separator();
        PopStyleColor();
        ImDrawList* dl = GetWindowDrawList();
        dl->PushClipRect(ImVec2(0.0f, 0.0f), viewSize, false);
        dl->AddRectFilled(ImVec2(pos.x + 1.0f, y), ImVec2(pos.x + size.x - 1.0f, y + 1.0f),
                          GetColorU32(ImGuiCol_Separator));
        dl->PopClipRect();
    };

    auto draw_panel_frame = [&](const ImVec2& pos, const ImVec2& size, bool top_line)
    {
        ImDrawList* dl = GetWindowDrawList();
        const ImU32 borderCol = GetColorU32(ImGuiCol_Border);
        dl->PushClipRect(ImVec2(0.0f, 0.0f), viewSize, false);
        if (top_line)
            dl->AddRectFilled(ImVec2(pos.x, pos.y), ImVec2(pos.x + size.x, pos.y + 1.0f), borderCol);
        dl->AddRectFilled(ImVec2(pos.x, pos.y + size.y - 1.0f), ImVec2(pos.x + size.x, pos.y + size.y), borderCol);
        dl->AddRectFilled(ImVec2(pos.x, pos.y), ImVec2(pos.x + 1.0f, pos.y + size.y), borderCol);
        dl->AddRectFilled(ImVec2(pos.x + size.x - 1.0f, pos.y), ImVec2(pos.x + size.x, pos.y + size.y), borderCol);
        dl->PopClipRect();
    };

    auto outlined_button = [&](const char* label, const ImVec2& size) -> bool
    {
        PushStyleColor(ImGuiCol_Border, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        const bool pressed = Button(label, size);
        PopStyleColor();
        const ImVec2 bmin = GetItemRectMin();
        const ImVec2 bmax = GetItemRectMax();
        const float x0 = ImFloor(bmin.x), y0 = ImFloor(bmin.y);
        const float x1 = ImFloor(bmax.x), y1 = ImFloor(bmax.y);
        ImDrawList* dl = GetWindowDrawList();
        const ImU32 border = GetColorU32(ImGuiCol_Border);
        dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y0 + 2.0f), border);
        dl->AddRectFilled(ImVec2(x0, y1 - 2.0f), ImVec2(x1, y1), border);
        dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x0 + 2.0f, y1), border);
        dl->AddRectFilled(ImVec2(x1 - 2.0f, y0), ImVec2(x1, y1), border);
        return pressed;
    };

    // Integrated top bar: File menu and script tabs share one compact row.
    {
        const ImVec2 topPos = GetCursorScreenPos();
        const float topW = GetContentRegionAvail().x;
        const float topH = row_h + 8.0f;
        GetWindowDrawList()->AddRectFilled(topPos, ImVec2(topPos.x + topW, topPos.y + topH),
                                           GetColorU32(ImGuiCol_MenuBarBg));

        PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(6.0f, 4.0f));
        BeginChild("##topbar", ImVec2(0.0f, topH), false,
                   ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoSavedSettings |
                       ImGuiWindowFlags_AlwaysUseWindowPadding);
        if (outlined_button("File", ImVec2(ImFloor(56.0f * scale), row_h)))
            OpenPopup("##file_menu");
        PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.0f);
        if (BeginPopup("##file_menu"))
        {
            if (MenuItem("New Tab")) add_tab();
            if (MenuItem("Open File...")) launch_open_file_dialog();
            if (MenuItem("Save File..."))
            {
                if (active_tab >= 0 && active_tab < (int)editor_tabs.size())
                    launch_save_file_dialog(editor_tabs[active_tab].name, editor_tabs[active_tab].editor.GetText());
            }
            full_separator();
            if (MenuItem("Exit")) RenderHost::show_ui = false;
            draw_panel_frame(GetWindowPos(), GetWindowSize(), true);
            EndPopup();
        }
        PopStyleVar();
        SameLine(0.0f, gap);
        if (BeginTabBar("##tabs", ImGuiTabBarFlags_AutoSelectNewTabs | ImGuiTabBarFlags_FittingPolicyScroll |
                                       ImGuiTabBarFlags_Reorderable))
        {
            int close_index = -1;
            for (int i = 0; i < (int)editor_tabs.size(); ++i)
            {
                bool open = true;
                ImGuiTabItemFlags flags = (g_focusTab == i) ? ImGuiTabItemFlags_SetSelected : 0;
                PushID(i);
                if (BeginTabItem(editor_tabs[i].name.c_str(), &open, flags))
                {
                    if (active_tab != i)
                        mark_tabs_dirty();
                    active_tab = i;
                    EndTabItem();
                }
                PopID();
                if (!open && close_index < 0)
                    close_index = i;
            }
            g_focusTab = -1;
            if (TabItemButton("+", ImGuiTabItemFlags_Trailing))
                add_tab();
            EndTabBar();
            if (close_index >= 0)
                close_tab(close_index);
        }
        EndChild();
        PopStyleVar();
        PopStyleColor();
        GetWindowDrawList()->AddRectFilled(ImVec2(topPos.x, topPos.y + topH - 1.0f),
                                           ImVec2(topPos.x + topW, topPos.y + topH),
                                           GetColorU32(ImGuiCol_Border));
        SetCursorScreenPos(ImVec2(topPos.x, topPos.y + topH - 1.0f));
    }

    // Main area: editor + script list
    const float panelTopY = GetCursorScreenPos().y;
    const float panelBottomY = ImMax(panelTopY + 80.0f, viewSize.y - gap - row_h - gap);
    const float side_w = ImFloor(190.0f * scale);
    const float main_h = panelBottomY - panelTopY;

    BeginChild("##editor_panel", ImVec2(GetContentRegionAvail().x - side_w - gap, main_h), false,
               ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                   ImGuiWindowFlags_AlwaysUseWindowPadding);
    {
        const float ed_h = ImMax(40.0f, GetContentRegionAvail().y);
        if (active_tab >= 0 && active_tab < (int)editor_tabs.size())
        {
            ImFont* mono = GetIO().Fonts->Fonts.Size > 1 ? GetIO().Fonts->Fonts[1] : nullptr;
            if (mono)
                PushFont(mono);
            editor_tabs[active_tab].editor.Render("##editor", ImVec2(GetContentRegionAvail().x, ed_h), false);
            if (editor_tabs[active_tab].editor.IsTextChanged())
                mark_tabs_dirty();
            if (mono)
                PopFont();
        }
        draw_panel_frame(GetWindowPos(), GetWindowSize(), true);
    }
    EndChild();

    SameLine(0.0f, gap);

    float scriptsSepY = 0.0f;
    BeginChild("##scripts_panel", ImVec2(0.0f, main_h), false,
               ImGuiWindowFlags_AlwaysUseWindowPadding);
    {
        const float side_btn_w = ImMax(40.0f, ImFloor((GetContentRegionAvail().x - gap) * 0.5f));
        if (outlined_button("ADD", ImVec2(side_btn_w, row_h)))
            add_new_script();
        SameLine(0.0f, gap);
        if (outlined_button("REMOVE", ImVec2(side_btn_w, row_h)))
            remove_selected_script();
        scriptsSepY = GetCursorScreenPos().y;
        PushStyleColor(ImGuiCol_Separator, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        Separator();
        PopStyleColor();
        if (g_scriptFiles.empty())
        {
            TextDisabled("No scripts");
        }
        for (const auto& file : g_scriptFiles)
        {
            const std::string fileName = file;
            const bool selected = (fileName == g_selectedScript);
            PushID(fileName.c_str());
            if (selected)
                PushStyleColor(ImGuiCol_Header, IM_COL32(48, 102, 170, 255));
            const bool clicked = Selectable(fileName.c_str(), selected, 0, ImVec2(0.0f, 0.0f));
            if (selected)
                PopStyleColor();
            if (clicked)
                open_script_from_disk(fileName);
            if (IsItemHovered() && IsMouseClicked(ImGuiMouseButton_Right))
                g_selectedScript = fileName;
            bool actionOpen = false, actionRename = false, actionDelete = false;
            PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.0f);
            if (BeginPopupContextItem("##script_context"))
            {
                if (MenuItem("Open"))
                    actionOpen = true;
                if (MenuItem("Rename..."))
                    actionRename = true;
                full_separator();
                if (MenuItem("Delete"))
                    actionDelete = true;
                draw_panel_frame(GetWindowPos(), GetWindowSize(), true);
                EndPopup();
            }
            PopStyleVar();
            PopID();
            if (actionDelete)
            {
                g_selectedScript = fileName;
                remove_selected_script();
                break;
            }
            if (actionRename)
            {
                start_rename_script(fileName);
                break;
            }
            if (actionOpen)
            {
                open_script_from_disk(fileName);
                break;
            }
        }
        const ImVec2 panelPos = GetWindowPos();
        const ImVec2 panelSize = GetWindowSize();
        if (scriptsSepY > 0.0f)
        {
            ImDrawList* dl = GetWindowDrawList();
            dl->PushClipRect(ImVec2(0.0f, 0.0f), viewSize, false);
            dl->AddRectFilled(ImVec2(panelPos.x, scriptsSepY), ImVec2(panelPos.x + panelSize.x, scriptsSepY + 1.0f),
                              GetColorU32(ImGuiCol_Separator));
            dl->PopClipRect();
        }
        draw_panel_frame(panelPos, panelSize, true);
    }
    EndChild();

    // Bottom buttons
    const float btn_h = row_h;
    SetCursorScreenPos(ImVec2(gap, panelBottomY + gap));
    if (outlined_button("EXECUTE", ImVec2(btn_w, btn_h)))
        execute_current();
    SameLine(0.0f, gap);
    if (outlined_button("CLEAR", ImVec2(btn_w, btn_h)))
    {
        if (active_tab >= 0 && active_tab < (int)editor_tabs.size())
        {
            editor_tabs[active_tab].editor.SetText("");
            mark_tabs_dirty();
        }
    }
    SameLine(0.0f, gap);
    if (outlined_button("OPEN FILE", ImVec2(btn_w, btn_h)))
        launch_open_file_dialog();
    SameLine(0.0f, gap);
    if (outlined_button("SAVE FILE", ImVec2(btn_w, btn_h)))
    {
        if (active_tab >= 0 && active_tab < (int)editor_tabs.size())
            launch_save_file_dialog(editor_tabs[active_tab].name, editor_tabs[active_tab].editor.GetText());
    }
    SameLine(0.0f, gap);
    if (outlined_button("OPTIONS", ImVec2(btn_w, btn_h)))
    {
        open_options_popup = true;
        OpenPopup("##options");
    }
    SameLine(0.0f, gap);
    {
        const auto instancesNow = std::chrono::steady_clock::now();
        if (g_instances.empty() || instancesNow - g_lastInstancesScan >= std::chrono::milliseconds(500))
        {
            g_lastInstancesScan = instancesNow;
            g_instances = ::kw::port::instance_registry::List(::kw::port::data_dir(), 10000);
        }
        const std::string& currentId = ::kw::port::instance_registry::CurrentInstanceId();
        std::string currentLabel = "this instance";
        for (const auto& instance : g_instances)
        {
            if (instance.id == currentId)
            {
                currentLabel = ::kw::port::instance_registry::DisplayLabel(instance);
                break;
            }
        }
        const std::string comboLabel = "Instance: " + currentLabel;
        SetNextItemWidth(ImFloor(250.0f * scale));
        if (BeginCombo("##instance_picker", comboLabel.c_str(), ImGuiComboFlags_HeightLarge))
        {
            if (g_instances.empty())
            {
                TextDisabled("No live kittenware instances found");
            }
            else
            {
                for (const auto& instance : g_instances)
                {
                    const bool isCurrent = instance.id == currentId;
                    std::string itemLabel = ::kw::port::instance_registry::DisplayLabel(instance);
                    if (isCurrent)
                        itemLabel += "  [current]";
                    if (Selectable(itemLabel.c_str(), isCurrent) && !isCurrent)
                    {
                        ::kw::port::standalone_ui::request_switch_instance(instance.id);
                        g_status = "Switching to " + ::kw::port::instance_registry::DisplayLabel(instance);
                    }
                    if (IsItemHovered())
                    {
                        SetTooltip("Instance: %s\nVersion: %s\nPlace: %llu\nJob: %s",
                                   instance.id.c_str(), instance.version.c_str(),
                                   static_cast<unsigned long long>(instance.placeId),
                                   instance.jobId.empty() ? "-" : instance.jobId.c_str());
                    }
                }
            }
            EndCombo();
        }
        if (IsItemHovered())
        {
            SetTooltip("Select which running kittenware instance Execute targets.\nRestart Sober targets the selected instance.");
        }
    }
    if (!g_status.empty())
    {
        SameLine(0.0f, gap * 2.0f);
        AlignTextToFramePadding();
        TextDisabled("%s", g_status.c_str());
    }
    if (GuiHost::logo_long_texture)
    {
        const float logo_h = row_h;
        const float logo_w = logo_h * (static_cast<float>(logo_long_width) / static_cast<float>(logo_long_height));
        const ImVec2 logo_max(viewSize.x - gap, panelBottomY + gap + logo_h);
        const ImVec2 logo_min(logo_max.x - logo_w, logo_max.y - logo_h);
        GetWindowDrawList()->AddImage(GuiHost::logo_long_texture, logo_min, logo_max);
    }

    PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.0f);
    SetNextWindowSizeConstraints(ImVec2(340.0f * scale, 0.0f), ImVec2(520.0f * scale, viewSize.y * 0.85f));
    if (BeginPopup("##options"))
    {
        const float content_w = GetContentRegionAvail().x;
        const float inner_w = content_w - 2.0f;
        const float half_w = ImFloor((inner_w - gap) * 0.5f);

        TextUnformatted("Options");
        full_separator();

        TextDisabled("Features");
        bool autoexec = FeatureSwitches::AutoExecEnabled();
        if (Checkbox("AutoExec", &autoexec))
            FeatureSwitches::SetAutoExecEnabled(autoexec);
        SameLine(0.0f, ImFloor(18.0f * scale));
        bool logs = FeatureSwitches::Logs();
        if (Checkbox("Logs", &logs))
            FeatureSwitches::SetLogsEnabled(logs);

        bool raknet = FeatureSwitches::RaknetEnabled();
        if (Checkbox("RakNet", &raknet))
            FeatureSwitches::SetRaknetEnabled(raknet);
        SameLine(0.0f, ImFloor(18.0f * scale));
        bool oth = FeatureSwitches::OthEnabled();
        if (Checkbox("Other hooks", &oth))
            FeatureSwitches::SetOthEnabled(oth);

        full_separator();
        TextDisabled("Diagnostics");
        Text("kittenware %s", ProductInfo::Version);
        Text("Roblox %s", ClientBuild::Version);
        Text("Instance ID: %s (%zu live)", ::kw::port::instance_registry::CurrentInstanceId().c_str(),
             g_instances.size());
        TextDisabled("MCP bridge: kittenware-mcp (stdio)");

        SetCursorPosX(GetCursorPosX() + 1.0f);
        if (outlined_button("Copy diagnostics", ImVec2(half_w, row_h)))
        {
            SetClipboardText(build_diagnostics_report().c_str());
            g_status = "Diagnostics copied to clipboard";
        }
        SameLine(0.0f, gap);
        if (outlined_button("Open logs", ImVec2(inner_w - half_w - gap, row_h)))
            ::kw::port::standalone_ui::open_file(LogFile::Path());

        full_separator();
        TextDisabled("Instances");
        const auto instancesNow = std::chrono::steady_clock::now();
        if (g_instances.empty() || instancesNow - g_lastInstancesScan >= std::chrono::milliseconds(500))
        {
            g_lastInstancesScan = instancesNow;
            g_instances = ::kw::port::instance_registry::List(::kw::port::data_dir(), 10000);
        }
        Text("%zu running", g_instances.size());
        // launching new instances is too messy to add right now
        // SetCursorPosX(GetCursorPosX() + 1.0f);
        // if (outlined_button("Launch new instance", ImVec2(inner_w, row_h)))
        // {
        //     ::kw::port::standalone_ui::request_new_instance();
        //     g_status = "Launching new instance...";
        // }
        // TextDisabled("Starts another Sober window with its own profile and signs in separately.");
        // TextDisabled("The Instance picker switches to it when it is ready.");

        full_separator();
        TextDisabled("Updates");
        Text("Current version: %s", ProductInfo::Version);
        const bool update_available = UpdateCheck::UpdateAvailable();
        const bool installing = UpdateCheck::IsInstalling();
        const bool restart_required = UpdateCheck::RestartRequired();
        const bool update_failed = UpdateCheck::InstallFailed();
        if (restart_required)
        {
            PushStyleColor(ImGuiCol_Text, ImVec4(0.55f, 0.90f, 0.55f, 1.0f));
            TextUnformatted(UpdateCheck::StatusText().c_str());
            PopStyleColor();
        }
        else if (update_failed)
        {
            PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.45f, 0.45f, 1.0f));
            TextUnformatted(UpdateCheck::StatusText().c_str());
            PopStyleColor();
        }
        else if (update_available || installing)
        {
            PushStyleColor(ImGuiCol_Text, ImVec4(0.55f, 0.90f, 0.55f, 1.0f));
            TextUnformatted(UpdateCheck::StatusText().c_str());
            PopStyleColor();
        }
        else
        {
            TextDisabled("%s", UpdateCheck::StatusText().c_str());
        }
        SetCursorPosX(GetCursorPosX() + 1.0f);
        const char* check_label = UpdateCheck::IsChecking() ? "Checking..." : "Check for updates";
        if (installing)
        {
            TextDisabled("Installing update...");
        }
        else if (restart_required)
        {
            if (outlined_button(check_label, ImVec2(inner_w, row_h)))
                UpdateCheck::CheckAsync();
        }
        else if (update_available)
        {
            const bool can_install = UpdateCheck::InstallAvailable();
            if (outlined_button(check_label, ImVec2(can_install ? half_w : inner_w, row_h)))
                UpdateCheck::CheckAsync();
            if (can_install)
            {
                SameLine(0.0f, gap);
                if (outlined_button("Open releases", ImVec2(inner_w - half_w - gap, row_h)))
                    ::kw::port::standalone_ui::open_url(UpdateCheck::ReleasesUrl());
                SetCursorPosX(GetCursorPosX() + 1.0f);
                if (outlined_button("Install update", ImVec2(inner_w, row_h)))
                    UpdateCheck::InstallAsync();
            }
            else
            {
                SetCursorPosX(GetCursorPosX() + 1.0f);
                if (outlined_button("Open releases", ImVec2(inner_w, row_h)))
                    ::kw::port::standalone_ui::open_url(UpdateCheck::ReleasesUrl());
            }
        }
        else if (outlined_button(check_label, ImVec2(inner_w, row_h)))
        {
            UpdateCheck::CheckAsync();
        }

        Text("Build channel: %s", UpdateCheck::CurrentChannel().c_str());
        SetCursorPosX(GetCursorPosX() + 1.0f);
        if (installing)
        {
            TextDisabled("Switching builds is disabled while updating");
        }
        else if (restart_required)
        {
            TextDisabled("Restart Sober before switching builds");
        }
        else
        {
            if (outlined_button("Switch to main", ImVec2(half_w, row_h)))
                UpdateCheck::SwitchChannelAsync("main");
            SameLine(0.0f, gap);
            if (outlined_button("Switch to dev", ImVec2(inner_w - half_w - gap, row_h)))
                UpdateCheck::SwitchChannelAsync("dev");
        }

        full_separator();
        SetCursorPosX(GetCursorPosX() + 1.0f);
        if (installing)
        {
            TextDisabled("Restart Sober is disabled while updating");
        }
        else if (outlined_button("Restart Sober", ImVec2(inner_w, row_h)))
        {
            ::kw::port::standalone_ui::request_restart();
        }

        full_separator();
        SetCursorPosX(GetCursorPosX() + 1.0f);
        if (outlined_button("Close", ImVec2(inner_w, row_h)))
            CloseCurrentPopup();
        draw_panel_frame(GetWindowPos(), GetWindowSize(), true);
        EndPopup();
    }
    PopStyleVar();
    (void)open_options_popup;

    if (g_requestRenamePopup)
    {
        OpenPopup("Rename Script###rename_script_modal");
        g_requestRenamePopup = false;
    }
    PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.0f);
    PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    SetNextWindowSizeConstraints(ImVec2(300.0f * scale, 0.0f), ImVec2(340.0f * scale, viewSize.y * 0.85f));
    if (BeginPopupModal("Rename Script###rename_script_modal", nullptr,
                        ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar))
    {
        const float content_w = GetContentRegionAvail().x;
        const float inner_w = content_w - 2.0f;

        TextUnformatted("Rename Script");
        full_separator();
        Text("Renaming %s", g_renameScript.c_str());
        if (IsWindowAppearing())
            SetKeyboardFocusHere();
        SetNextItemWidth(inner_w);
        const bool enter = InputText("##rename_script_name", g_renameBuffer, sizeof(g_renameBuffer),
                                     ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
        if (!g_renameError.empty())
        {
            PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.42f, 0.42f, 1.0f));
            TextUnformatted(g_renameError.c_str());
            PopStyleColor();
        }
        full_separator();
        const float modal_btn_w = ImFloor((inner_w - gap) * 0.5f);
        SetCursorPosX(GetCursorPosX() + 1.0f);
        if (outlined_button("Rename", ImVec2(modal_btn_w, row_h)) || enter)
        {
            if (commit_rename_script())
                CloseCurrentPopup();
        }
        SameLine(0.0f, gap);
        if (outlined_button("Cancel", ImVec2(inner_w - modal_btn_w - gap, row_h)))
        {
            g_renameError.clear();
            CloseCurrentPopup();
        }
        draw_panel_frame(GetWindowPos(), GetWindowSize(), true);
        EndPopup();
    }
    PopStyleVar(2);

    End();

    if (g_tabsDirty && std::chrono::steady_clock::now() - g_tabsDirtyAt >= std::chrono::milliseconds(250))
        save_tabs_to_disk();
}
