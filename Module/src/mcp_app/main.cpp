#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdlib>
#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <random>
#include <sstream>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include <dbus/dbus.h>
#include <zlib.h>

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


struct WindowInfo
{
    std::string uuid;
    std::string caption;
    std::string resourceClass;
    std::string resourceName;
    std::string desktopFile;
    int pid = 0;
    int width = 0;
    int height = 0;
    bool minimized = false;
    bool active = false;
};

std::string LowerCopy(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

bool ReadProcessIdentity(int pid, std::string& out)
{
    if (pid <= 0)
        return false;
    const std::string pidText = std::to_string(pid);
    std::error_code ec;
    const fs::path exe = fs::read_symlink(fs::path("/proc") / pidText / "exe", ec);
    std::string exeText;
    if (!ec)
        exeText = exe.string();
    std::string cmdline, comm, cgroup;
    ReadWholeFile(fs::path("/proc") / pidText / "cmdline", cmdline);
    ReadWholeFile(fs::path("/proc") / pidText / "comm", comm);
    ReadWholeFile(fs::path("/proc") / pidText / "cgroup", cgroup);
    for (char& c : cmdline)
        if (c == '\0')
            c = ' ';
    out = LowerCopy(exeText + " " + cmdline + " " + comm + " " + cgroup);
    return !out.empty();
}

bool WindowLooksLikeSober(const WindowInfo& window)
{
    const std::string meta =
        LowerCopy(window.resourceClass + " " + window.resourceName + " " + window.desktopFile);
    if (meta.find("sober") != std::string::npos || meta.find("vinegarhq") != std::string::npos)
        return true;
    std::string process;
    if (!ReadProcessIdentity(window.pid, process))
        return false;
    return process.find("sober") != std::string::npos || process.find("vinegarhq") != std::string::npos;
}

bool ValidWindowUuid(const std::string& uuid)
{
    if (uuid.size() != 38 || uuid.front() != '{' || uuid.back() != '}')
        return false;
    for (size_t i = 1; i + 1 < uuid.size(); ++i)
    {
        const unsigned char c = static_cast<unsigned char>(uuid[i]);
        if (!std::isxdigit(c) && c != '-')
            return false;
    }
    return true;
}

struct WindowReportState
{
    std::mutex mutex;
    std::condition_variable cv;
    bool got = false;
    bool stop = false;
    std::string payload;
};

DBusHandlerResult WindowReportHandler(DBusConnection* conn, DBusMessage* message, void* userData)
{
    if (!dbus_message_is_method_call(message, "org.kde.kittenware.Screenshot", "Windows"))
        return DBUS_HANDLER_RESULT_NOT_YET_HANDLED;
    auto* state = static_cast<WindowReportState*>(userData);
    DBusMessageIter iter;
    if (dbus_message_iter_init(message, &iter) && dbus_message_iter_get_arg_type(&iter) == DBUS_TYPE_STRING)
    {
        const char* text = nullptr;
        dbus_message_iter_get_basic(&iter, &text);
        if (text)
        {
            {
                std::lock_guard<std::mutex> lock(state->mutex);
                state->payload = text;
                state->got = true;
            }
            state->cv.notify_all();
        }
    }
    DBusMessage* reply = dbus_message_new_method_return(message);
    if (reply)
    {
        dbus_connection_send(conn, reply, nullptr);
        dbus_connection_flush(conn);
        dbus_message_unref(reply);
    }
    return DBUS_HANDLER_RESULT_HANDLED;
}

bool DbusCall(DBusConnection* conn, DBusMessage* message, DBusMessage** outReply, std::string& error,
              int timeoutMs = 5000)
{
    DBusError err;
    dbus_error_init(&err);
    DBusMessage* reply = dbus_connection_send_with_reply_and_block(conn, message, timeoutMs, &err);
    if (!reply)
    {
        error = (dbus_error_is_set(&err) && err.message) ? err.message : "D-Bus call failed";
        if (dbus_error_is_set(&err))
            dbus_error_free(&err);
        return false;
    }
    if (outReply)
        *outReply = reply;
    else
        dbus_message_unref(reply);
    return true;
}

bool WriteTempKwinScript(const std::string& content, std::string& pathOut, std::string& error)
{
    std::error_code ec;
    fs::path dir = fs::temp_directory_path(ec);
    if (ec || dir.empty())
        dir = "/tmp";
    std::random_device random;
    std::string path;
    int fd = -1;
    for (int attempt = 0; attempt < 100; ++attempt)
    {
        std::ostringstream suffix;
        suffix << std::hex << random() << random();
        path = (dir / ("kittenware-screenshot-" + suffix.str() + ".js")).string();
        fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (fd >= 0)
            break;
        if (errno != EEXIST)
            break;
    }
    if (fd < 0)
    {
        error = std::string("Could not create temporary KWin script: ") + std::strerror(errno);
        return false;
    }
    const char* data = content.data();
    size_t remaining = content.size();
    while (remaining > 0)
    {
        const ssize_t written = ::write(fd, data, remaining);
        if (written > 0)
        {
            data += written;
            remaining -= static_cast<size_t>(written);
            continue;
        }
        if (written < 0 && errno == EINTR)
            continue;
        error = std::string("Could not write temporary KWin script: ") + std::strerror(errno);
        ::close(fd);
        ::unlink(path.c_str());
        return false;
    }
    ::close(fd);
    pathOut = std::move(path);
    return true;
}

bool QueryKwinWindows(DBusConnection* mainConn, std::vector<WindowInfo>& windows, std::string& error)
{
    DBusError dbusErr;
    dbus_error_init(&dbusErr);
    DBusConnection* serverConn = dbus_bus_get_private(DBUS_BUS_SESSION, &dbusErr);
    if (!serverConn)
    {
        error = (dbus_error_is_set(&dbusErr) && dbusErr.message) ? dbusErr.message
                                                                  : "Could not connect to the session bus";
        if (dbus_error_is_set(&dbusErr))
            dbus_error_free(&dbusErr);
        return false;
    }
    dbus_connection_set_exit_on_disconnect(serverConn, FALSE);
    const char* uniqueNameRaw = dbus_bus_get_unique_name(serverConn);
    const std::string uniqueName = uniqueNameRaw ? uniqueNameRaw : "";

    WindowReportState state;
    DBusObjectPathVTable vtable = {};
    vtable.message_function = WindowReportHandler;
    const bool registered =
        uniqueName.size() > 1 &&
        dbus_connection_register_object_path(serverConn, "/Screenshot", &vtable, &state);

    std::thread serverThread;
    if (registered)
    {
        serverThread = std::thread(
            [serverConn, &state]
            {
                while (true)
                {
                    {
                        std::lock_guard<std::mutex> lock(state.mutex);
                        if (state.stop)
                            break;
                    }
                    if (!dbus_connection_read_write_dispatch(serverConn, 50))
                        break;
                }
            });
    }

    auto cleanup = [&]
    {
        if (serverThread.joinable())
        {
            {
                std::lock_guard<std::mutex> lock(state.mutex);
                state.stop = true;
            }
            serverThread.join();
        }
        if (registered)
            dbus_connection_unregister_object_path(serverConn, "/Screenshot");
        dbus_connection_close(serverConn);
        dbus_connection_unref(serverConn);
    };

    if (!registered)
    {
        error = "Could not register temporary D-Bus window report service";
        cleanup();
        return false;
    }

    static std::atomic<uint64_t> scriptSeq{1};
    const std::string pluginName = "kittenware-screenshot-" + std::to_string(::getpid()) + "-" +
                                   std::to_string(scriptSeq.fetch_add(1, std::memory_order_relaxed));
    const std::string script =
        "var wins = workspace.windowList ? workspace.windowList() : workspace.clientList();\n"
        "var out = [];\n"
        "for (var i = 0; i < wins.length; i++) {\n"
        "    var w = wins[i];\n"
        "    out.push({\n"
        "        uuid: \"\" + w.internalId,\n"
        "        caption: \"\" + w.caption,\n"
        "        resourceClass: \"\" + w.resourceClass,\n"
        "        resourceName: \"\" + w.resourceName,\n"
        "        desktopFile: \"\" + w.desktopFileName,\n"
        "        pid: w.pid || 0,\n"
        "        minimized: !!w.minimized,\n"
        "        active: !!w.active,\n"
        "        width: w.width || 0,\n"
        "        height: w.height || 0\n"
        "    });\n"
        "}\n"
        "callDBus(\"" + uniqueName +
        "\", \"/Screenshot\", \"org.kde.kittenware.Screenshot\", \"Windows\", JSON.stringify(out));\n";

    std::string scriptPath;
    if (!WriteTempKwinScript(script, scriptPath, error))
    {
        cleanup();
        return false;
    }

    bool scriptLoaded = false;
    std::string scriptError;
    DBusMessage* msg = dbus_message_new_method_call("org.kde.KWin", "/Scripting",
                                                    "org.kde.kwin.Scripting", "loadScript");
    if (!msg)
    {
        scriptError = "Could not allocate D-Bus message";
    }
    else
    {
        DBusMessageIter iter;
        dbus_message_iter_init_append(msg, &iter);
        const char* pathArg = scriptPath.c_str();
        const char* nameArg = pluginName.c_str();
        dbus_message_iter_append_basic(&iter, DBUS_TYPE_STRING, &pathArg);
        dbus_message_iter_append_basic(&iter, DBUS_TYPE_STRING, &nameArg);
        scriptLoaded = DbusCall(mainConn, msg, nullptr, scriptError, 5000);
        dbus_message_unref(msg);
    }

    if (scriptLoaded && scriptError.empty())
    {
        msg = dbus_message_new_method_call("org.kde.KWin", "/Scripting", "org.kde.kwin.Scripting", "start");
        if (!msg)
            scriptError = "Could not allocate D-Bus message";
        else
        {
            if (!DbusCall(mainConn, msg, nullptr, scriptError, 5000))
                scriptLoaded = false;
            dbus_message_unref(msg);
        }
    }

    bool got = false;
    if (scriptLoaded && scriptError.empty())
    {
        std::unique_lock<std::mutex> lock(state.mutex);
        got = state.cv.wait_for(lock, std::chrono::seconds(3), [&state] { return state.got; });
        if (!got)
            scriptError = "Timed out waiting for KWin window list";
    }

    std::string payload;
    if (got)
    {
        std::lock_guard<std::mutex> lock(state.mutex);
        payload = state.payload;
    }

    if (scriptLoaded)
    {
        DBusMessage* unload = dbus_message_new_method_call(
            "org.kde.KWin", "/Scripting", "org.kde.kwin.Scripting", "unloadScript");
        if (unload)
        {
            DBusMessageIter iter;
            dbus_message_iter_init_append(unload, &iter);
            const char* nameArg = pluginName.c_str();
            dbus_message_iter_append_basic(&iter, DBUS_TYPE_STRING, &nameArg);
            std::string ignored;
            DbusCall(mainConn, unload, nullptr, ignored, 2000);
            dbus_message_unref(unload);
        }
    }

    ::unlink(scriptPath.c_str());
    cleanup();

    if (!scriptError.empty())
    {
        error = scriptError;
        return false;
    }
    try
    {
        const json report = json::parse(payload);
        if (!report.is_array())
        {
            error = "KWin returned an invalid window list";
            return false;
        }
        for (const auto& item : report)
        {
            if (!item.is_object())
                continue;
            WindowInfo info;
            info.uuid = item.value("uuid", std::string{});
            info.caption = item.value("caption", std::string{});
            info.resourceClass = item.value("resourceClass", std::string{});
            info.resourceName = item.value("resourceName", std::string{});
            info.desktopFile = item.value("desktopFile", std::string{});
            info.pid = item.value("pid", 0);
            info.width = item.value("width", 0);
            info.height = item.value("height", 0);
            info.minimized = item.value("minimized", false);
            info.active = item.value("active", false);
            if (ValidWindowUuid(info.uuid))
                windows.push_back(std::move(info));
        }
    }
    catch (const std::exception& e)
    {
        error = std::string("Could not parse KWin window list: ") + e.what();
        return false;
    }
    return true;
}

bool GetDbusUint32(DBusMessageIter& iter, uint32_t& value)
{
    const int type = dbus_message_iter_get_arg_type(&iter);
    if (type == DBUS_TYPE_UINT32)
    {
        dbus_message_iter_get_basic(&iter, &value);
        return true;
    }
    if (type == DBUS_TYPE_INT32)
    {
        dbus_int32_t signedValue = 0;
        dbus_message_iter_get_basic(&iter, &signedValue);
        value = static_cast<uint32_t>(signedValue);
        return true;
    }
    return false;
}

bool CaptureWindowByUuid(DBusConnection* conn, const std::string& uuid, std::vector<unsigned char>& raw,
                         uint32_t& width, uint32_t& height, uint32_t& stride, uint32_t& format,
                         std::string& error)
{
    int fds[2];
    if (::pipe2(fds, O_CLOEXEC) != 0)
    {
        error = std::string("pipe2 failed: ") + std::strerror(errno);
        return false;
    }

    std::thread reader(
        [&]
        {
            unsigned char buffer[65536];
            while (true)
            {
                const ssize_t n = ::read(fds[0], buffer, sizeof(buffer));
                if (n > 0)
                    raw.insert(raw.end(), buffer, buffer + n);
                else if (n < 0 && errno == EINTR)
                    continue;
                else
                    break;
            }
        });

    DBusMessage* msg = dbus_message_new_method_call("org.kde.KWin", "/org/kde/KWin/ScreenShot2",
                                                    "org.kde.KWin.ScreenShot2", "CaptureWindow");
    if (!msg)
    {
        ::close(fds[1]);
        reader.join();
        ::close(fds[0]);
        error = "Could not allocate D-Bus message";
        return false;
    }
    DBusMessageIter iter, options;
    dbus_message_iter_init_append(msg, &iter);
    const char* handle = uuid.c_str();
    dbus_message_iter_append_basic(&iter, DBUS_TYPE_STRING, &handle);
    dbus_message_iter_open_container(&iter, DBUS_TYPE_ARRAY, "{sv}", &options);
    dbus_message_iter_close_container(&iter, &options);
    int writeFd = fds[1];
    if (!dbus_message_iter_append_basic(&iter, DBUS_TYPE_UNIX_FD, &writeFd))
    {
        dbus_message_unref(msg);
        ::close(fds[1]);
        reader.join();
        ::close(fds[0]);
        error = "Could not attach screenshot pipe to D-Bus message";
        return false;
    }

    DBusMessage* reply = nullptr;
    const bool called = DbusCall(conn, msg, &reply, error, 5000);
    dbus_message_unref(msg);
    ::close(fds[1]);
    reader.join();
    ::close(fds[0]);
    if (!called)
        return false;

    width = height = stride = format = 0;
    DBusMessageIter root, array;
    if (dbus_message_iter_init(reply, &root) && dbus_message_iter_get_arg_type(&root) == DBUS_TYPE_ARRAY)
    {
        dbus_message_iter_recurse(&root, &array);
        while (dbus_message_iter_get_arg_type(&array) == DBUS_TYPE_DICT_ENTRY)
        {
            DBusMessageIter entry, value;
            dbus_message_iter_recurse(&array, &entry);
            if (dbus_message_iter_get_arg_type(&entry) == DBUS_TYPE_STRING)
            {
                const char* key = nullptr;
                dbus_message_iter_get_basic(&entry, &key);
                if (dbus_message_iter_next(&entry) && dbus_message_iter_get_arg_type(&entry) == DBUS_TYPE_VARIANT)
                {
                    dbus_message_iter_recurse(&entry, &value);
                    uint32_t number = 0;
                    if (key && GetDbusUint32(value, number))
                    {
                        if (!std::strcmp(key, "width"))
                            width = number;
                        else if (!std::strcmp(key, "height"))
                            height = number;
                        else if (!std::strcmp(key, "stride"))
                            stride = number;
                        else if (!std::strcmp(key, "format"))
                            format = number;
                    }
                }
            }
            dbus_message_iter_next(&array);
        }
    }
    dbus_message_unref(reply);

    if (width == 0 || height == 0 || width > 32768 || height > 32768 || stride < width * 4 ||
        raw.size() < static_cast<size_t>(stride) * height)
    {
        error = "KWin returned an invalid screenshot buffer";
        return false;
    }
    return true;
}

void AppendPngU32(std::string& out, uint32_t value)
{
    out.push_back(static_cast<char>((value >> 24) & 0xFF));
    out.push_back(static_cast<char>((value >> 16) & 0xFF));
    out.push_back(static_cast<char>((value >> 8) & 0xFF));
    out.push_back(static_cast<char>(value & 0xFF));
}

void AppendPngChunk(std::string& out, const char* type, const std::string& data)
{
    AppendPngU32(out, static_cast<uint32_t>(data.size()));
    out.append(type, 4);
    out.append(data);
    uLong crc = crc32(0L, Z_NULL, 0);
    crc = crc32(crc, reinterpret_cast<const Bytef*>(type), 4);
    if (!data.empty())
        crc = crc32(crc, reinterpret_cast<const Bytef*>(data.data()), static_cast<uInt>(data.size()));
    AppendPngU32(out, static_cast<uint32_t>(crc));
}

bool EncodeRgbaAsPng(const std::vector<unsigned char>& raw, uint32_t width, uint32_t height, uint32_t stride,
                     uint32_t format, std::string& pngOut, std::string& error)
{
    if (format != 16 && format != 17 && format != 18)
    {
        error = "Unsupported KWin screenshot pixel format: " + std::to_string(format);
        return false;
    }
    const size_t rowBytes = static_cast<size_t>(width) * 4;
    std::string scan;
    scan.reserve((rowBytes + 1) * height);
    for (uint32_t y = 0; y < height; ++y)
    {
        scan.push_back('\0');
        const unsigned char* row = raw.data() + static_cast<size_t>(y) * stride;
        for (uint32_t x = 0; x < width; ++x)
        {
            unsigned int r = row[x * 4 + 0];
            unsigned int g = row[x * 4 + 1];
            unsigned int b = row[x * 4 + 2];
            unsigned int a = row[x * 4 + 3];
            if (format == 18 && a != 0 && a != 255)
            {
                r = std::min<unsigned int>(255, (r * 255 + a / 2) / a);
                g = std::min<unsigned int>(255, (g * 255 + a / 2) / a);
                b = std::min<unsigned int>(255, (b * 255 + a / 2) / a);
            }
            else if (format == 16)
            {
                a = 255;
            }
            scan.push_back(static_cast<char>(r));
            scan.push_back(static_cast<char>(g));
            scan.push_back(static_cast<char>(b));
            scan.push_back(static_cast<char>(a));
        }
    }

    uLongf compressedSize = compressBound(static_cast<uLong>(scan.size()));
    std::string compressed(compressedSize, '\0');
    const int rc = compress2(reinterpret_cast<Bytef*>(compressed.data()), &compressedSize,
                             reinterpret_cast<const Bytef*>(scan.data()), static_cast<uLong>(scan.size()),
                             Z_DEFAULT_COMPRESSION);
    if (rc != Z_OK)
    {
        error = "zlib compression failed: " + std::to_string(rc);
        return false;
    }
    compressed.resize(compressedSize);

    pngOut.clear();
    pngOut.append("\x89PNG\r\n\x1a\n", 8);
    std::string ihdr;
    AppendPngU32(ihdr, width);
    AppendPngU32(ihdr, height);
    ihdr.push_back(8); // bit depth
    ihdr.push_back(6); // RGBA
    ihdr.push_back(0);
    ihdr.push_back(0);
    ihdr.push_back(0);
    AppendPngChunk(pngOut, "IHDR", ihdr);
    AppendPngChunk(pngOut, "IDAT", compressed);
    AppendPngChunk(pngOut, "IEND", std::string{});
    return true;
}

bool CaptureSoberWindow(std::string& pngOut, json& infoOut, std::string& error)
{
    DBusError dbusErr;
    dbus_error_init(&dbusErr);
    DBusConnection* conn = dbus_bus_get_private(DBUS_BUS_SESSION, &dbusErr);
    if (!conn)
    {
        error = (dbus_error_is_set(&dbusErr) && dbusErr.message)
                    ? dbusErr.message
                    : "Could not connect to the session bus";
        if (dbus_error_is_set(&dbusErr))
            dbus_error_free(&dbusErr);
        return false;
    }
    dbus_connection_set_exit_on_disconnect(conn, FALSE);
    struct ConnectionGuard
    {
        DBusConnection* conn;
        ~ConnectionGuard()
        {
            dbus_connection_close(conn);
            dbus_connection_unref(conn);
        }
    } guard{conn};

    std::vector<WindowInfo> windows;
    if (!QueryKwinWindows(conn, windows, error))
        return false;

    const WindowInfo* best = nullptr;
    for (const auto& window : windows)
    {
        if (!WindowLooksLikeSober(window))
            continue;
        if (!best)
        {
            best = &window;
            continue;
        }
        if (window.minimized != best->minimized)
        {
            if (!window.minimized)
                best = &window;
            continue;
        }
        const long long area = static_cast<long long>(window.width) * window.height;
        const long long bestArea = static_cast<long long>(best->width) * best->height;
        if (area != bestArea)
        {
            if (area > bestArea)
                best = &window;
            continue;
        }
        if (window.active && !best->active)
            best = &window;
    }
    if (!best)
    {
        error = "Sober window not found (KWin reported " + std::to_string(windows.size()) + " windows)";
        return false;
    }

    uint32_t width = 0, height = 0, stride = 0, format = 0;
    std::vector<unsigned char> raw;
    if (!CaptureWindowByUuid(conn, best->uuid, raw, width, height, stride, format, error))
        return false;
    if (!EncodeRgbaAsPng(raw, width, height, stride, format, pngOut, error))
        return false;

    infoOut = json{
        {"window_id", best->uuid},
        {"window_pid", best->pid},
        {"window_title", best->caption},
        {"width", width},
        {"height", height},
    };
    return true;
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
        props["scope"] = prop("string", "Capture scope: sober (default), active, screen, or full");
        schema["properties"] = props;
        addTool("screenshot",
                "Take a screenshot and save it under Workspace/screenshots. Defaults to the Sober window via KWin even when it is not focused. Other scopes use KDE Spectacle.",
                schema);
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
            const std::string scope = args.value("scope", std::string{"sober"});
            std::string flag;
            if (scope == "active")
                flag = "-a";
            else if (scope == "screen")
                flag = "-m";
            else if (scope == "full")
                flag = "-f";
            else if (scope != "sober")
                return MakeErrorResult("Invalid scope (use sober, active, screen, or full)");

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
            const std::string fileName = std::string("screenshot-") + stamp + "-" + std::to_string(ms) + ".png";
            const fs::path outPath = dir / fileName;

            json out = json::object();
            if (scope == "sober")
            {
                std::string png;
                json info;
                std::string error;
                if (!CaptureSoberWindow(png, info, error))
                    return MakeErrorResult("screenshot failed: " + error);
                if (!WriteWholeFile(outPath, png))
                    return MakeErrorResult("Could not write screenshot to " + outPath.string());
                out = info;
                out["ok"] = true;
                out["path"] = outPath.string();
                out["scope"] = scope;
                out["bytes"] = png.size();
                return MakeTextResult(out.dump(2));
            }

            std::string error;
            if (!RunCommand({"spectacle", "-b", "-n", flag, "-o", outPath.string()}, error))
                return MakeErrorResult("screenshot failed: " + error);
            if (!fs::exists(outPath, ec) || ec)
                return MakeErrorResult("screenshot command finished but no file was created");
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
