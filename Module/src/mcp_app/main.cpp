#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#include <sstream>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace
{
#ifndef KITTENWARE_VERSION
#define KITTENWARE_VERSION "dev"
#endif

constexpr const char* kServerName = "kittenware-mcp";
constexpr const char* kServerVersion = KITTENWARE_VERSION;
constexpr const char* kProtocolVersion = "2024-11-05";
constexpr size_t kTokenLength = 32;
constexpr uint32_t kRequestMagic = 0x50445831u;
constexpr uint32_t kResponseMagic = 0x50445832u;
constexpr uint32_t kCommandExecute = 1u;
constexpr size_t kMaxPayloadBytes = 8 * 1024 * 1024;
constexpr uint32_t kMaxMessageBytes = 64 * 1024;

std::string DataDir()
{
    if (const char* override_dir = std::getenv("KITTENWARE_DATA_DIR"); override_dir && *override_dir)
        return override_dir;
    const char* home = std::getenv("HOME");
    std::string home_str = home ? home : ".";
    std::string kw_app_data = home_str + "/.var/app/org.vinegarhq.Sober/data";
    struct stat st{};
    if (::stat(kw_app_data.c_str(), &st) == 0 && S_ISDIR(st.st_mode))
        return kw_app_data + "/kittenware";
    if (const char* xdg = std::getenv("XDG_DATA_HOME"); xdg && *xdg)
        return std::string(xdg) + "/kittenware";
    return home_str + "/.local/share/kittenware";
}

fs::path ScriptsDir()
{
    return fs::path(DataDir()) / "Scripts";
}

fs::path SettingsDir()
{
    return fs::path(DataDir()) / "settings";
}

fs::path ControlFile()
{
    return fs::path(DataDir()) / "control.json";
}

bool ValidScriptName(const std::string& name)
{
    if (name.empty() || name == "." || name == ".." || name.size() > 240)
        return false;
    if (name.find('/') != std::string::npos || name.find('\\') != std::string::npos)
        return false;
    if (name.find('\0') != std::string::npos)
        return false;
    return fs::path(name).filename().string() == name;
}

bool ReadWholeFile(const fs::path& path, std::string& out)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    out = ss.str();
    return true;
}

bool WriteWholeFile(const fs::path& path, const std::string& data)
{
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    if (ec)
        return false;
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out)
        return false;
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    return static_cast<bool>(out);
}

std::string NextScriptName()
{
    std::error_code ec;
    for (int n = 1; n < 100000; ++n)
    {
        const std::string name = "Script" + std::to_string(n) + ".lua";
        if (!fs::exists(ScriptsDir() / name, ec) || ec)
            return name;
    }
    return "Script.lua";
}

void AppendBE32(std::string& out, uint32_t v)
{
    out.push_back(static_cast<char>((v >> 24) & 0xFF));
    out.push_back(static_cast<char>((v >> 16) & 0xFF));
    out.push_back(static_cast<char>((v >> 8) & 0xFF));
    out.push_back(static_cast<char>(v & 0xFF));
}

void AppendBE64(std::string& out, uint64_t v)
{
    for (int i = 7; i >= 0; --i)
        out.push_back(static_cast<char>((v >> (i * 8)) & 0xFF));
}

bool ReadExact(int fd, void* buf, size_t len)
{
    char* p = static_cast<char*>(buf);
    size_t offset = 0;
    while (offset < len)
    {
        const ssize_t n = ::recv(fd, p + offset, len - offset, 0);
        if (n > 0)
        {
            offset += static_cast<size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        return false;
    }
    return true;
}

bool SendExact(int fd, const void* buf, size_t len)
{
    const char* p = static_cast<const char*>(buf);
    size_t offset = 0;
    while (offset < len)
    {
        const ssize_t n = ::send(fd, p + offset, len - offset, MSG_NOSIGNAL);
        if (n > 0)
        {
            offset += static_cast<size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        return false;
    }
    return true;
}

uint32_t ReadBE32(const unsigned char* p)
{
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

uint64_t ReadBE64(const unsigned char* p)
{
    uint64_t v = 0;
    for (int i = 0; i < 8; ++i)
        v = (v << 8) | p[i];
    return v;
}

struct InstanceInfo
{
    std::string id;
    std::string token;
    std::string jobId;
    std::string username;
    std::string version;
    uint32_t pid = 0;
    uint16_t port = 0;
    uint64_t placeId = 0;
    uint64_t createdMs = 0;
};

bool LoadInstance(InstanceInfo& out)
{
    std::string content;
    if (!ReadWholeFile(ControlFile(), content))
        return false;
    try
    {
        const json j = json::parse(content);
        if (!j.is_object())
            return false;
        InstanceInfo info;
        info.token = j.value("token", std::string{});
        info.jobId = j.value("job_id", std::string{});
        info.username = j.value("username", std::string{});
        info.version = j.value("version", std::string{});
        info.pid = j.value("pid", 0u);
        info.port = static_cast<uint16_t>(j.value("port", 0));
        info.placeId = std::strtoull(j.value("place_id", std::string{"0"}).c_str(), nullptr, 10);
        info.createdMs = std::strtoull(j.value("created_ms", std::string{"0"}).c_str(), nullptr, 10);
        if (info.port == 0 || info.token.size() != kTokenLength)
            return false;
        info.id = std::to_string(info.pid);
        out = std::move(info);
        return true;
    }
    catch (...)
    {
        return false;
    }
}

bool ExecuteOnInstance(const InstanceInfo& inst, const std::string& script, uint64_t requestId, uint32_t& outStatus,
                       std::string& outMessage)
{
    if (script.empty())
    {
        outStatus = 1;
        outMessage = "Script is empty";
        return true;
    }
    if (script.size() > kMaxPayloadBytes)
    {
        outStatus = 1;
        outMessage = "Script exceeds 8 MB limit";
        return true;
    }
    const int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
    {
        outStatus = 1;
        outMessage = "socket() failed";
        return false;
    }
    timeval timeout{15, 0};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    timeval sendTimeout{5, 0};
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &sendTimeout, sizeof(sendTimeout));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(inst.port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0)
    {
        outStatus = 1;
        outMessage = std::string("connect failed: ") + std::strerror(errno);
        ::close(fd);
        return false;
    }

    std::string header;
    header.reserve(kTokenLength + 4 + 4 + 8 + 4);
    header.append(inst.token);
    AppendBE32(header, kRequestMagic);
    AppendBE32(header, kCommandExecute);
    AppendBE64(header, requestId);
    AppendBE32(header, static_cast<uint32_t>(script.size()));

    if (!SendExact(fd, header.data(), header.size()) || !SendExact(fd, script.data(), script.size()))
    {
        outStatus = 1;
        outMessage = std::string("send failed: ") + std::strerror(errno);
        ::close(fd);
        return false;
    }

    unsigned char magicBuf[4]{};
    unsigned char idBuf[8]{};
    unsigned char statusBuf[4]{};
    unsigned char lenBuf[4]{};
    if (!ReadExact(fd, magicBuf, 4) || !ReadExact(fd, idBuf, 8) || !ReadExact(fd, statusBuf, 4) ||
        !ReadExact(fd, lenBuf, 4))
    {
        outStatus = 1;
        outMessage = "No response from instance (is the game loaded?)";
        ::close(fd);
        return false;
    }
    const uint32_t magic = ReadBE32(magicBuf);
    const uint64_t responseId = ReadBE64(idBuf);
    outStatus = ReadBE32(statusBuf);
    uint32_t msgLen = ReadBE32(lenBuf);
    if (msgLen > kMaxMessageBytes)
        msgLen = kMaxMessageBytes;
    outMessage.assign(msgLen, '\0');
    if (msgLen > 0 && !ReadExact(fd, outMessage.data(), msgLen))
        outMessage = "Truncated response from instance";
    ::close(fd);
    if (magic != kResponseMagic || responseId != requestId)
    {
        outStatus = 1;
        outMessage = "Invalid response from instance";
        return false;
    }
    return true;
}

const char* StatusName(uint32_t status)
{
    switch (status)
    {
    case 0: return "success";
    case 1: return "failed";
    case 2: return "queued";
    case 3: return "rejected";
    default: return "unknown";
    }
}

json MakeTextResult(const std::string& text, bool isError = false)
{
    json result;
    result["content"] = json::array({json{{"type", "text"}, {"text", text}}});
    result["isError"] = isError;
    return result;
}

json MakeErrorResult(const std::string& text)
{
    return MakeTextResult(text, true);
}

json ToolDefinitions()
{
    auto noArgs = []()
    {
        json schema = json::object();
        schema["type"] = "object";
        schema["properties"] = json::object();
        return schema;
    };
    auto prop = [](const char* type, const char* description)
    {
        json p = json::object();
        p["type"] = type;
        p["description"] = description;
        return p;
    };
    auto scriptNameSchema = [&]()
    {
        json schema = json::object();
        schema["type"] = "object";
        json props = json::object();
        props["name"] = prop("string", "Script filename in Scripts/");
        schema["properties"] = props;
        schema["required"] = json::array({"name"});
        return schema;
    };

    json tools = json::array();

    auto addTool = [&](const char* name, const char* description, const json& schema)
    {
        json tool = json::object();
        tool["name"] = name;
        tool["description"] = description;
        tool["inputSchema"] = schema;
        tools.push_back(std::move(tool));
    };

    addTool("list_scripts", "List all script files in kittenware's right-panel Scripts directory.", noArgs());
    addTool("read_script", "Read the contents of a script file from the Scripts directory.", scriptNameSchema());
    {
        json schema = json::object();
        schema["type"] = "object";
        json props = json::object();
        props["name"] = prop("string", "Script filename, e.g. Script1.lua");
        props["content"] = prop("string", "Full script source to write");
        schema["properties"] = props;
        schema["required"] = json::array({"name", "content"});
        addTool("write_script", "Create or overwrite a script file in the Scripts directory.", schema);
    }
    {
        json schema = json::object();
        schema["type"] = "object";
        json props = json::object();
        props["name"] = prop("string", "Optional filename; defaults to lowest free ScriptN.lua");
        schema["properties"] = props;
        addTool("create_script", "Create a new empty script file in the Scripts directory.", schema);
    }
    addTool("delete_script", "Delete a script file from the Scripts directory.", scriptNameSchema());
    {
        json schema = json::object();
        schema["type"] = "object";
        json props = json::object();
        props["script"] = prop("string", "Lua source to execute");
        props["name"] = prop("string", "Script filename from Scripts/ to execute");
        schema["properties"] = props;
        addTool("execute_script",
                "Execute Lua source (or a named script file) in the running kittenware instance. Returns execution status.",
                schema);
    }
    {
        json schema = json::object();
        schema["type"] = "object";
        json props = json::object();
        props["include_content"] = prop("boolean", "Include full tab text contents");
        schema["properties"] = props;
        addTool("list_tabs", "List saved editor tabs and the active tab from settings/tabs.json.", schema);
    }
    return tools;
}

json CallTool(const std::string& name, const json& args)
{
    try
    {
        if (name == "list_scripts")
        {
            std::vector<std::string> files;
            std::error_code ec;
            const fs::path dir = ScriptsDir();
            if (fs::is_directory(dir, ec))
            {
                for (const auto& entry : fs::directory_iterator(dir, ec))
                {
                    if (ec)
                        break;
                    if (!entry.is_regular_file(ec))
                        continue;
                    std::string ext = entry.path().extension().string();
                    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return char(std::tolower(c)); });
                    if (ext == ".lua" || ext == ".luau" || ext == ".txt")
                        files.push_back(entry.path().filename().string());
                }
            }
            std::sort(files.begin(), files.end());
            return MakeTextResult(json(files).dump(2));
        }
        if (name == "read_script")
        {
            const std::string scriptName = args.value("name", std::string{});
            if (!ValidScriptName(scriptName))
                return MakeErrorResult("Invalid script name");
            std::string content;
            if (!ReadWholeFile(ScriptsDir() / scriptName, content))
                return MakeErrorResult("Script not found: " + scriptName);
            return MakeTextResult(content);
        }
        if (name == "write_script")
        {
            const std::string scriptName = args.value("name", std::string{});
            if (!ValidScriptName(scriptName))
                return MakeErrorResult("Invalid script name");
            if (!args.contains("content") || !args["content"].is_string())
                return MakeErrorResult("Missing string argument: content");
            const std::string content = args["content"].get<std::string>();
            if (content.size() > kMaxPayloadBytes)
                return MakeErrorResult("Script exceeds 8 MB limit");
            if (!WriteWholeFile(ScriptsDir() / scriptName, content))
                return MakeErrorResult("Failed to write script: " + scriptName);
            return MakeTextResult(json{{"ok", true}, {"name", scriptName}, {"bytes", content.size()}}.dump(2));
        }
        if (name == "create_script")
        {
            std::string scriptName = args.value("name", std::string{});
            if (scriptName.empty())
                scriptName = NextScriptName();
            if (!ValidScriptName(scriptName))
                return MakeErrorResult("Invalid script name");
            std::error_code ec;
            if (fs::exists(ScriptsDir() / scriptName, ec) && !ec)
                return MakeErrorResult("Script already exists: " + scriptName);
            if (!WriteWholeFile(ScriptsDir() / scriptName, ""))
                return MakeErrorResult("Failed to create script: " + scriptName);
            return MakeTextResult(json{{"ok", true}, {"name", scriptName}}.dump(2));
        }
        if (name == "delete_script")
        {
            const std::string scriptName = args.value("name", std::string{});
            if (!ValidScriptName(scriptName))
                return MakeErrorResult("Invalid script name");
            std::error_code ec;
            if (!fs::remove(ScriptsDir() / scriptName, ec) || ec)
                return MakeErrorResult("Failed to delete script: " + scriptName);
            return MakeTextResult(json{{"ok", true}, {"name", scriptName}}.dump(2));
        }
        if (name == "execute_script")
        {
            std::string source;
            const std::string scriptArg = args.value("script", std::string{});
            const std::string fileArg = args.value("name", std::string{});
            if (!scriptArg.empty())
                source = scriptArg;
            else if (!fileArg.empty())
            {
                if (!ValidScriptName(fileArg))
                    return MakeErrorResult("Invalid script name");
                if (!ReadWholeFile(ScriptsDir() / fileArg, source))
                    return MakeErrorResult("Script not found: " + fileArg);
            }
            else
                return MakeErrorResult("Provide either 'script' or 'name'");
            if (source.empty())
                return MakeErrorResult("Script is empty");

            InstanceInfo inst;
            if (!LoadInstance(inst))
                return MakeErrorResult("No running kittenware instance found in " + ControlFile().string());

            static std::atomic<uint64_t> seq{static_cast<uint64_t>(
                std::chrono::steady_clock::now().time_since_epoch().count()) | 1ull};
            const uint64_t requestId = seq.fetch_add(2, std::memory_order_relaxed);
            uint32_t status = 0;
            std::string message;
            if (!ExecuteOnInstance(inst, source, requestId, status, message))
                return MakeErrorResult(message);
            json out = json::object();
            out["ok"] = status == 0 || status == 2;
            out["pid"] = inst.pid;
            out["place_id"] = std::to_string(inst.placeId);
            out["job_id"] = inst.jobId;
            out["status"] = StatusName(status);
            out["message"] = message;
            return MakeTextResult(out.dump(2), status != 0 && status != 2);
        }
        if (name == "list_tabs")
        {
            const fs::path path = SettingsDir() / "tabs.json";
            std::string content;
            if (!ReadWholeFile(path, content))
                return MakeTextResult(json{{"active_tab", 0}, {"tabs", json::array()}}.dump(2));
            json j = json::parse(content);
            json out;
            out["active_tab"] = j.value("active_tab", 0);
            out["tabs"] = json::array();
            const bool includeContent = args.value("include_content", false);
            if (j.contains("tabs") && j["tabs"].is_array())
            {
                for (const auto& tab : j["tabs"])
                {
                    if (!tab.is_object())
                        continue;
                    json item;
                    item["name"] = tab.value("name", std::string{});
                    const std::string text = tab.value("content", std::string{});
                    item["chars"] = text.size();
                    if (includeContent)
                        item["content"] = text;
                    out["tabs"].push_back(std::move(item));
                }
            }
            return MakeTextResult(out.dump(2));
        }
        return MakeErrorResult("Unknown tool: " + name);
    }
    catch (const std::exception& e)
    {
        return MakeErrorResult(std::string("Tool error: ") + e.what());
    }
    catch (...)
    {
        return MakeErrorResult("Tool error");
    }
}

void SendJson(const json& msg)
{
    const std::string out = msg.dump();
    std::cout << out << '\n';
    std::cout.flush();
}

void SendResult(const json& id, const json& result)
{
    SendJson(json{{"jsonrpc", "2.0"}, {"id", id}, {"result", result}});
}

void SendError(const json& id, int code, const std::string& message)
{
    SendJson(json{{"jsonrpc", "2.0"}, {"id", id}, {"error", {{"code", code}, {"message", message}}}});
}
} // namespace

int main(int argc, char** argv)
{
    for (int i = 1; i < argc; ++i)
    {
        if (!std::strcmp(argv[i], "--version") || !std::strcmp(argv[i], "-v"))
        {
            std::printf("kittenware-mcp %s\n", kServerVersion);
            return 0;
        }
        if (!std::strcmp(argv[i], "--help") || !std::strcmp(argv[i], "-h"))
        {
            std::printf("Usage: kittenware-mcp\n");
            std::printf("Stdio MCP server for the kittenware executor. Normally launched by an MCP client.\n");
            return 0;
        }
    }
    std::ios::sync_with_stdio(false);
    std::cin.tie(nullptr);

    std::string line;
    while (std::getline(std::cin, line))
    {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.empty())
            continue;

        json req;
        try
        {
            req = json::parse(line);
        }
        catch (const std::exception& e)
        {
            SendError(nullptr, -32700, std::string("Parse error: ") + e.what());
            continue;
        }
        if (!req.is_object() || !req.contains("method") || !req["method"].is_string())
        {
            if (req.is_object() && req.contains("id"))
                SendError(req["id"], -32600, "Invalid Request");
            continue;
        }

        const bool hasId = req.contains("id") && !req["id"].is_null();
        const json id = hasId ? req["id"] : json(nullptr);
        const std::string method = req["method"].get<std::string>();
        const json params = req.contains("params") && req["params"].is_object() ? req["params"] : json::object();

        try
        {
            if (method == "initialize")
            {
                json result{{"protocolVersion", kProtocolVersion},
                            {"capabilities", {{"tools", json::object()}}},
                            {"serverInfo", {{"name", kServerName}, {"version", kServerVersion}}}};
                if (hasId)
                    SendResult(id, result);
            }
            else if (method == "notifications/initialized" || method.rfind("notifications/", 0) == 0)
            {
                // Notification: no response.
            }
            else if (method == "ping")
            {
                if (hasId)
                    SendResult(id, json::object());
            }
            else if (method == "tools/list")
            {
                if (hasId)
                    SendResult(id, json{{"tools", ToolDefinitions()}});
            }
            else if (method == "tools/call")
            {
                if (!hasId)
                    continue;
                const std::string toolName = params.value("name", std::string{});
                const json args = params.contains("arguments") && params["arguments"].is_object() ? params["arguments"]
                                                                                                : json::object();
                if (toolName.empty())
                    SendResult(id, MakeErrorResult("Missing tool name"));
                else
                    SendResult(id, CallTool(toolName, args));
            }
            else if (hasId)
            {
                SendError(id, -32601, "Method not found: " + method);
            }
        }
        catch (const std::exception& e)
        {
            if (hasId)
                SendError(id, -32603, std::string("Internal error: ") + e.what());
        }
    }
    return 0;
}
