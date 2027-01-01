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
#include <sys/wait.h>
#include <ctime>
#include <thread>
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
constexpr uint32_t kCommandPing = 2u;
constexpr uint32_t kCommandExecuteTracked = 3u;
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

fs::path WorkspaceDir()
{
    return fs::path(DataDir()) / "Workspace";
}

fs::path LogPath()
{
    return fs::path(DataDir()) / "Logs.log";
}

bool RunCommand(const std::vector<std::string>& args, std::string& error)
{
    if (args.empty())
    {
        error = "empty command";
        return false;
    }
    const pid_t pid = ::fork();
    if (pid < 0)
    {
        error = std::string("fork failed: ") + std::strerror(errno);
        return false;
    }
    if (pid == 0)
    {
        std::vector<char*> argv;
        argv.reserve(args.size() + 1);
        for (const auto& arg : args)
            argv.push_back(const_cast<char*>(arg.c_str()));
        argv.push_back(nullptr);
        ::execvp(argv[0], argv.data());
        ::_exit(127);
    }
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0)
    {
        if (errno != EINTR)
        {
            error = std::string("waitpid failed: ") + std::strerror(errno);
            return false;
        }
    }
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
        return true;
    if (WIFEXITED(status))
        error = args[0] + " exited with code " + std::to_string(WEXITSTATUS(status));
    else if (WIFSIGNALED(status))
        error = args[0] + " was killed by signal " + std::to_string(WTERMSIG(status));
    else
        error = args[0] + " failed";
    return false;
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

bool ControlRequest(const InstanceInfo& inst, uint32_t command, const std::string& payload, uint64_t requestId,
                    uint32_t& outStatus, std::string& outMessage)
{
    if (payload.size() > kMaxPayloadBytes)
    {
        outStatus = 1;
        outMessage = "Payload exceeds 8 MB limit";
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
    AppendBE32(header, command);
    AppendBE64(header, requestId);
    AppendBE32(header, static_cast<uint32_t>(payload.size()));

    if (!SendExact(fd, header.data(), header.size()) ||
        (!payload.empty() && !SendExact(fd, payload.data(), payload.size())))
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

uint64_t NextRequestId()
{
    static std::atomic<uint64_t> seq{static_cast<uint64_t>(
        std::chrono::steady_clock::now().time_since_epoch().count()) | 1ull};
    return seq.fetch_add(2, std::memory_order_relaxed);
}

std::string ReadLogsSince(uintmax_t offset, size_t maxBytes)
{
    std::ifstream in(LogPath(), std::ios::binary);
    if (!in)
        return {};
    in.seekg(0, std::ios::end);
    const auto size = static_cast<uintmax_t>(in.tellg());
    if (size <= offset)
        return {};
    in.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
    const size_t toRead = static_cast<size_t>(std::min<uintmax_t>(size - offset, maxBytes));
    std::string out(toRead, '\0');
    in.read(out.data(), static_cast<std::streamsize>(toRead));
    out.resize(static_cast<size_t>(in.gcount()));
    return out;
}

uintmax_t CurrentLogSize()
{
    std::error_code ec;
    const auto size = fs::file_size(LogPath(), ec);
    return ec ? 0 : static_cast<uintmax_t>(size);
}

bool RenameTabInSettings(const std::string& oldName, const std::string& newName)
{
    const fs::path path = SettingsDir() / "tabs.json";
    std::string content;
    if (!ReadWholeFile(path, content))
        return true;
    try
    {
        json j = json::parse(content);
        bool changed = false;
        if (j.is_object() && j.contains("tabs") && j["tabs"].is_array())
        {
            for (auto& tab : j["tabs"])
            {
                if (tab.is_object() && tab.value("name", std::string{}) == oldName)
                {
                    tab["name"] = newName;
                    changed = true;
                }
            }
        }
        return !changed || WriteWholeFile(path, j.dump());
    }
    catch (...)
    {
        return false;
    }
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
        props["capture_result"] = prop("boolean", "Wait for the execution result and include newly written log lines");
        schema["properties"] = props;
        addTool("execute_script",
                "Execute Lua source (or a named script file) in the running kittenware instance. Set capture_result to wait for the execution result and capture new log lines.",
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
    addTool("get_status", "Get the registered instance details and whether the control server is reachable.", noArgs());
    addTool("ping", "Ping the running kittenware instance's control server.", noArgs());
    {
        json schema = json::object();
        schema["type"] = "object";
        json props = json::object();
        props["query"] = prop("string", "Text to search for in Scripts/");
        props["case_sensitive"] = prop("boolean", "Use case-sensitive matching (default false)");
        props["max_results"] = prop("integer", "Maximum number of matches to return (default 100)");
        schema["properties"] = props;
        schema["required"] = json::array({"query"});
        addTool("search_scripts", "Search for text across all files in the Scripts directory.", schema);
    }
    {
        json schema = json::object();
        schema["type"] = "object";
        json props = json::object();
        props["name"] = prop("string", "Existing script filename in Scripts/");
        props["new_name"] = prop("string", "New script filename in Scripts/");
        schema["properties"] = props;
        schema["required"] = json::array({"name", "new_name"});
        addTool("rename_script", "Rename a script file in the Scripts directory and update saved tabs.", schema);
    }
    {
        json schema = json::object();
        schema["type"] = "object";
        json props = json::object();
        props["lines"] = prop("integer", "Number of trailing lines to return (default 100, max 2000)");
        schema["properties"] = props;
        addTool("read_logs", "Read the most recent lines from kittenware's Logs.log.", schema);
    }
    {
        json schema = json::object();
        schema["type"] = "object";
        json props = json::object();
        props["scope"] = prop("string", "Capture scope: active (default), screen, or full");
        schema["properties"] = props;
        addTool("screenshot", "Take a screenshot using KDE Spectacle and save it under Workspace/screenshots.", schema);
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
            if (source.size() > kMaxPayloadBytes)
                return MakeErrorResult("Script exceeds 8 MB limit");

            InstanceInfo inst;
            if (!LoadInstance(inst))
                return MakeErrorResult("No running kittenware instance found in " + ControlFile().string());

            const bool capture = args.value("capture_result", false);
            const uintmax_t logOffset = capture ? CurrentLogSize() : 0;
            const uint64_t requestId = NextRequestId();
            uint32_t status = 0;
            std::string message;
            const uint32_t command = capture ? kCommandExecuteTracked : kCommandExecute;
            if (!ControlRequest(inst, command, source, requestId, status, message))
                return MakeErrorResult(message);
            json out = json::object();
            out["ok"] = status == 0 || status == 2;
            out["pid"] = inst.pid;
            out["place_id"] = std::to_string(inst.placeId);
            out["job_id"] = inst.jobId;
            out["status"] = StatusName(status);
            out["message"] = message;
            if (capture)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(150));
                out["captured"] = true;
                out["logs"] = ReadLogsSince(logOffset, 64 * 1024);
            }
            return MakeTextResult(out.dump(2), status != 0 && status != 2);
        }
        if (name == "get_status")
        {
            json out = json::object();
            out["control_file"] = ControlFile().string();
            InstanceInfo inst;
            if (!LoadInstance(inst))
            {
                out["running"] = false;
                out["reachable"] = false;
                return MakeTextResult(out.dump(2));
            }
            out["running"] = true;
            out["id"] = inst.id;
            out["pid"] = inst.pid;
            out["port"] = inst.port;
            out["version"] = inst.version;
            out["username"] = inst.username;
            out["place_id"] = std::to_string(inst.placeId);
            out["job_id"] = inst.jobId;
            out["created_ms"] = std::to_string(inst.createdMs);
            uint32_t status = 0;
            std::string message;
            const bool ok = ControlRequest(inst, kCommandPing, "", NextRequestId(), status, message);
            out["reachable"] = ok && status == 0;
            out["ping_status"] = ok ? StatusName(status) : "failed";
            out["ping_message"] = message;
            return MakeTextResult(out.dump(2));
        }
        if (name == "ping")
        {
            InstanceInfo inst;
            if (!LoadInstance(inst))
                return MakeErrorResult("No running kittenware instance found in " + ControlFile().string());
            uint32_t status = 0;
            std::string message;
            const bool ok = ControlRequest(inst, kCommandPing, "", NextRequestId(), status, message);
            json out = json::object();
            out["ok"] = ok && status == 0;
            out["status"] = ok ? StatusName(status) : "failed";
            out["message"] = message;
            out["pid"] = inst.pid;
            out["place_id"] = std::to_string(inst.placeId);
            out["job_id"] = inst.jobId;
            return MakeTextResult(out.dump(2), !(ok && status == 0));
        }
        if (name == "search_scripts")
        {
            const std::string query = args.value("query", std::string{});
            if (query.empty())
                return MakeErrorResult("Missing string argument: query");
            const bool caseSensitive = args.value("case_sensitive", false);
            int maxResults = args.value("max_results", 100);
            maxResults = std::max(1, std::min(maxResults, 500));
            std::string needle = query;
            if (!caseSensitive)
                std::transform(needle.begin(), needle.end(), needle.begin(), [](unsigned char c) { return char(std::tolower(c)); });

            json matches = json::array();
            bool truncated = false;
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
                    if (ext != ".lua" && ext != ".luau" && ext != ".txt")
                        continue;
                    std::string content;
                    if (!ReadWholeFile(entry.path(), content))
                        continue;
                    std::istringstream lines(content);
                    std::string line;
                    int lineNo = 0;
                    while (std::getline(lines, line))
                    {
                        ++lineNo;
                        if (!line.empty() && line.back() == '\r')
                            line.pop_back();
                        std::string haystack = line;
                        if (!caseSensitive)
                            std::transform(haystack.begin(), haystack.end(), haystack.begin(), [](unsigned char c) { return char(std::tolower(c)); });
                        if (haystack.find(needle) != std::string::npos)
                        {
                            if ((int)matches.size() >= maxResults)
                            {
                                truncated = true;
                                break;
                            }
                            matches.push_back(json{{"file", entry.path().filename().string()}, {"line", lineNo}, {"text", line}});
                        }
                    }
                    if (truncated)
                        break;
                }
            }
            json out = json::object();
            out["query"] = query;
            out["case_sensitive"] = caseSensitive;
            out["matches"] = std::move(matches);
            out["truncated"] = truncated;
            return MakeTextResult(out.dump(2));
        }
        if (name == "rename_script")
        {
            const std::string oldName = args.value("name", std::string{});
            const std::string newName = args.value("new_name", std::string{});
            if (!ValidScriptName(oldName) || !ValidScriptName(newName))
                return MakeErrorResult("Invalid script name");
            if (oldName == newName)
                return MakeTextResult(json{{"ok", true}, {"name", newName}}.dump(2));
            std::error_code ec;
            const fs::path oldPath = ScriptsDir() / oldName;
            const fs::path newPath = ScriptsDir() / newName;
            if (!fs::is_regular_file(oldPath, ec) || ec)
                return MakeErrorResult("Script not found: " + oldName);
            if (fs::exists(newPath, ec) && !ec)
                return MakeErrorResult("Script already exists: " + newName);
            fs::rename(oldPath, newPath, ec);
            if (ec)
                return MakeErrorResult("Failed to rename script: " + ec.message());
            const bool tabsUpdated = RenameTabInSettings(oldName, newName);
            return MakeTextResult(json{{"ok", true}, {"name", newName}, {"old_name", oldName}, {"tabs_updated", tabsUpdated}}.dump(2));
        }
        if (name == "read_logs")
        {
            int linesWanted = args.value("lines", 100);
            linesWanted = std::max(1, std::min(linesWanted, 2000));
            std::string content;
            const fs::path path = LogPath();
            json out = json::object();
            out["path"] = path.string();
            if (!ReadWholeFile(path, content))
            {
                out["exists"] = false;
                out["lines"] = json::array();
                out["count"] = 0;
                return MakeTextResult(out.dump(2));
            }
            std::vector<std::string> all;
            std::istringstream stream(content);
            std::string line;
            while (std::getline(stream, line))
            {
                if (!line.empty() && line.back() == '\r')
                    line.pop_back();
                all.push_back(std::move(line));
            }
            const int startLine = std::max(0, static_cast<int>(all.size()) - linesWanted);
            json tail = json::array();
            for (int i = startLine; i < static_cast<int>(all.size()); ++i)
                tail.push_back(all[static_cast<size_t>(i)]);
            out["exists"] = true;
            out["total_lines"] = all.size();
            out["count"] = tail.size();
            out["lines"] = std::move(tail);
            return MakeTextResult(out.dump(2));
        }
        if (name == "screenshot")
        {
            const std::string scope = args.value("scope", std::string{"active"});
            std::string flag;
            if (scope == "active")
                flag = "-a";
            else if (scope == "screen")
                flag = "-m";
            else if (scope == "full")
                flag = "-f";
            else
                return MakeErrorResult("Invalid scope (use active, screen, or full)");

            std::error_code ec;
            const fs::path dir = WorkspaceDir() / "screenshots";
            fs::create_directories(dir, ec);
            if (ec)
                return MakeErrorResult("Could not create screenshots directory: " + ec.message());

            const auto now = std::chrono::system_clock::now();
            const std::time_t timestamp = std::chrono::system_clock::to_time_t(now);
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count() % 1000;
            char stamp[64]{};
            std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", std::localtime(&timestamp));
            std::string fileName = std::string("screenshot-") + stamp + "-" + std::to_string(ms) + ".png";
            const fs::path outPath = dir / fileName;

            std::string error;
            if (!RunCommand({"spectacle", "-b", "-n", flag, "-o", outPath.string()}, error))
                return MakeErrorResult("screenshot failed: " + error);
            if (!fs::exists(outPath, ec) || ec)
                return MakeErrorResult("screenshot command finished but no file was created");
            json out = json::object();
            out["ok"] = true;
            out["path"] = outPath.string();
            out["scope"] = scope;
            out["bytes"] = fs::file_size(outPath, ec);
            return MakeTextResult(out.dump(2));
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
