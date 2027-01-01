#include "screenshot.hpp"

#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <dbus/dbus.h>
#include <dlfcn.h>
#include <poll.h>
#include <zlib.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <random>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace Screenshot
{
namespace
{
bool HasEnv(const char* name)
{
    const char* value = std::getenv(name);
    return value && *value;
}

std::string LowerCopy(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

std::string TrimText(const std::string& text, size_t limit = 400)
{
    size_t begin = 0;
    while (begin < text.size() && std::isspace(static_cast<unsigned char>(text[begin])))
        ++begin;
    size_t end = text.size();
    while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1])))
        --end;
    std::string out;
    out.reserve(std::min(limit, end - begin));
    for (size_t i = begin; i < end && out.size() < limit; ++i)
    {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        out.push_back(std::isspace(c) ? ' ' : static_cast<char>(c));
    }
    return out;
}

bool CommandExists(const std::string& name)
{
    if (name.empty())
        return false;
    if (name.find('/') != std::string::npos)
        return ::access(name.c_str(), X_OK) == 0;
    const char* pathEnv = std::getenv("PATH");
    if (!pathEnv)
        pathEnv = "/usr/local/bin:/usr/bin:/bin";
    std::istringstream stream(pathEnv);
    std::string dir;
    while (std::getline(stream, dir, ':'))
    {
        if (dir.empty())
            dir = ".";
        if (::access((fs::path(dir) / name).c_str(), X_OK) == 0)
            return true;
    }
    return false;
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

bool ReadPngDimensions(const std::string& path, int& width, int& height)
{
    std::ifstream in(path, std::ios::binary);
    unsigned char header[24]{};
    if (!in.read(reinterpret_cast<char*>(header), sizeof(header)))
        return false;
    static const unsigned char signature[] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    if (std::memcmp(header, signature, sizeof(signature)) != 0)
        return false;
    width = (int(header[16]) << 24) | (int(header[17]) << 16) | (int(header[18]) << 8) | int(header[19]);
    height = (int(header[20]) << 24) | (int(header[21]) << 16) | (int(header[22]) << 8) | int(header[23]);
    return width > 0 && height > 0;
}

struct CommandOutput
{
    bool spawned = false;
    int exitCode = -1;
    std::string out;
    std::string err;
};

CommandOutput RunCommandCapture(const std::vector<std::string>& args)
{
    CommandOutput result;
    if (args.empty())
        return result;
    int outPipe[2];
    int errPipe[2];
    if (::pipe2(outPipe, O_CLOEXEC) != 0)
        return result;
    if (::pipe2(errPipe, O_CLOEXEC) != 0)
    {
        ::close(outPipe[0]);
        ::close(outPipe[1]);
        return result;
    }
    const pid_t pid = ::fork();
    if (pid < 0)
    {
        ::close(outPipe[0]);
        ::close(outPipe[1]);
        ::close(errPipe[0]);
        ::close(errPipe[1]);
        return result;
    }
    if (pid == 0)
    {
        ::dup2(outPipe[1], STDOUT_FILENO);
        ::dup2(errPipe[1], STDERR_FILENO);
        ::close(outPipe[0]);
        ::close(outPipe[1]);
        ::close(errPipe[0]);
        ::close(errPipe[1]);
        std::vector<char*> argv;
        argv.reserve(args.size() + 1);
        for (const auto& arg : args)
            argv.push_back(const_cast<char*>(arg.c_str()));
        argv.push_back(nullptr);
        ::execvp(argv[0], argv.data());
        ::_exit(127);
    }
    result.spawned = true;
    ::close(outPipe[1]);
    ::close(errPipe[1]);
    for (int fd : {outPipe[0], errPipe[0]})
    {
        const int flags = ::fcntl(fd, F_GETFL, 0);
        if (flags >= 0)
            ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }

    bool openOut = true;
    bool openErr = true;
    auto drain = [](int fd, std::string& destination, bool& open)
    {
        char buffer[8192];
        while (true)
        {
            const ssize_t n = ::read(fd, buffer, sizeof(buffer));
            if (n > 0)
            {
                destination.append(buffer, static_cast<size_t>(n));
                continue;
            }
            if (n == 0)
            {
                open = false;
                break;
            }
            if (errno == EINTR)
                continue;
            break;
        }
        if (!open)
            ::close(fd);
    };

    while (openOut || openErr)
    {
        struct pollfd fds[2];
        fds[0].fd = openOut ? outPipe[0] : -1;
        fds[0].events = POLLIN;
        fds[0].revents = 0;
        fds[1].fd = openErr ? errPipe[0] : -1;
        fds[1].events = POLLIN;
        fds[1].revents = 0;
        const int ready = ::poll(fds, 2, -1);
        if (ready < 0)
        {
            if (errno == EINTR)
                continue;
            break;
        }
        if (openOut && (fds[0].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)))
            drain(outPipe[0], result.out, openOut);
        if (openErr && (fds[1].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)))
            drain(errPipe[0], result.err, openErr);
    }
    if (openOut)
        ::close(outPipe[0]);
    if (openErr)
        ::close(errPipe[0]);

    int status = 0;
    while (::waitpid(pid, &status, 0) < 0)
    {
        if (errno != EINTR)
            break;
    }
    if (WIFEXITED(status))
        result.exitCode = WEXITSTATUS(status);
    else if (WIFSIGNALED(status))
        result.exitCode = 128 + WTERMSIG(status);
    return result;
}

bool RunToFile(const std::vector<std::string>& args, const std::string& outPath, std::string& error)
{
    const CommandOutput result = RunCommandCapture(args);
    if (!result.spawned)
    {
        error = args[0] + " could not be started";
        return false;
    }
    if (result.exitCode != 0)
    {
        const std::string details = TrimText(result.err);
        error = args[0] + " exited with code " + std::to_string(result.exitCode);
        if (!details.empty())
            error += ": " + details;
        return false;
    }
    std::error_code ec;
    const auto size = fs::file_size(outPath, ec);
    if (ec || size == 0)
    {
        error = args[0] + " did not create " + outPath;
        return false;
    }
    return true;
}

bool RunScopeCommand(const std::string& scope, const std::string& outPath, json& info, std::string& error)
{
    std::string flag;
    if (scope == "active")
        flag = "-a";
    else if (scope == "screen")
        flag = "-m";
    else
        flag = "-f";
    const CommandOutput result = RunCommandCapture({"spectacle", "-b", "-n", flag, "-o", outPath});
    if (!result.spawned)
    {
        error = "spectacle could not be started";
        return false;
    }
    if (result.exitCode != 0)
    {
        error = "spectacle exited with code " + std::to_string(result.exitCode);
        const std::string details = TrimText(result.err);
        if (!details.empty())
            error += ": " + details;
        return false;
    }
    int width = 0;
    int height = 0;
    std::error_code ec;
    if (fs::file_size(outPath, ec) == 0 || ec)
    {
        error = "spectacle did not create " + outPath;
        return false;
    }
    if (!ReadPngDimensions(outPath, width, height))
    {
        error = "spectacle produced an invalid PNG";
        return false;
    }
    info = json{{"backend", "spectacle"}, {"width", width}, {"height", height}};
    return true;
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
    int x = 0;
    int y = 0;
    bool minimized = false;
    bool active = false;
    bool visible = true;
};

std::string BaseNameLower(const std::string& path)
{
    const size_t slash = path.find_last_of('/');
    return LowerCopy(slash == std::string::npos ? path : path.substr(slash + 1));
}

struct ProcessIdentity
{
    std::string exeBase;
    std::string comm;
    std::string argv0Base;
    std::string cgroup;
};

bool ReadProcessIdentity(int pid, ProcessIdentity& out)
{
    if (pid <= 0)
        return false;
    const std::string pidText = std::to_string(pid);
    std::error_code ec;
    const fs::path exe = fs::read_symlink(fs::path("/proc") / pidText / "exe", ec);
    if (!ec)
        out.exeBase = BaseNameLower(exe.string());
    std::string cmdline, comm, cgroup;
    ReadWholeFile(fs::path("/proc") / pidText / "cmdline", cmdline);
    ReadWholeFile(fs::path("/proc") / pidText / "comm", comm);
    ReadWholeFile(fs::path("/proc") / pidText / "cgroup", cgroup);
    if (!cmdline.empty())
    {
        const size_t end = cmdline.find('\0');
        out.argv0Base = BaseNameLower(cmdline.substr(0, end));
    }
    out.comm = TrimText(LowerCopy(comm));
    out.cgroup = LowerCopy(cgroup);
    return !out.exeBase.empty() || !out.comm.empty() || !out.argv0Base.empty();
}

bool WindowLooksLikeSober(const WindowInfo& window)
{
    const std::string meta =
        LowerCopy(window.resourceClass + " " + window.resourceName + " " + window.desktopFile);
    if (meta.find("sober") != std::string::npos || meta.find("vinegarhq") != std::string::npos)
        return true;
    ProcessIdentity process;
    if (!ReadProcessIdentity(window.pid, process))
        return false;
    auto nameMatches = [](const std::string& name)
    {
        return name.find("sober") != std::string::npos || name.find("vinegarhq") != std::string::npos;
    };
    if (nameMatches(process.exeBase) || nameMatches(process.comm) || nameMatches(process.argv0Base))
        return true;
    return process.cgroup.find("org.vinegarhq.sober") != std::string::npos ||
           process.cgroup.find("vinegarhq.sober") != std::string::npos;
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
        error = "Unsupported screenshot pixel format: " + std::to_string(format);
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
    ihdr.push_back(8);
    ihdr.push_back(6);
    ihdr.push_back(0);
    ihdr.push_back(0);
    ihdr.push_back(0);
    AppendPngChunk(pngOut, "IHDR", ihdr);
    AppendPngChunk(pngOut, "IDAT", compressed);
    AppendPngChunk(pngOut, "IEND", std::string{});
    return true;
}

bool WriteCapturedPng(const std::string& outPath, const std::string& png, json& info, std::string& error)
{
    if (!WriteWholeFile(outPath, png))
    {
        error = "Could not write screenshot to " + outPath;
        return false;
    }
    int width = 0;
    int height = 0;
    if (ReadPngDimensions(outPath, width, height))
    {
        info["width"] = width;
        info["height"] = height;
    }
    return true;
}

bool FinalizeFileInfo(const std::string& outPath, json& info, std::string& error)
{
    std::error_code ec;
    const auto size = fs::file_size(outPath, ec);
    if (ec || size == 0)
    {
        error = "Screenshot file was not created";
        return false;
    }
    int width = 0;
    int height = 0;
    if (!ReadPngDimensions(outPath, width, height))
    {
        error = "Screenshot command produced an invalid PNG";
        return false;
    }
    info["width"] = width;
    info["height"] = height;
    return true;
}

struct DbusConnectionGuard
{
    DBusConnection* conn = nullptr;

    ~DbusConnectionGuard()
    {
        if (conn)
        {
            dbus_connection_close(conn);
            dbus_connection_unref(conn);
        }
    }
};

DBusConnection* ConnectSessionBus(std::string& error)
{
    DBusError err;
    dbus_error_init(&err);
    DBusConnection* conn = dbus_bus_get_private(DBUS_BUS_SESSION, &err);
    if (!conn)
    {
        error = (dbus_error_is_set(&err) && err.message) ? err.message
                                                          : "Could not connect to the session bus";
        if (dbus_error_is_set(&err))
            dbus_error_free(&err);
        return nullptr;
    }
    dbus_connection_set_exit_on_disconnect(conn, FALSE);
    return conn;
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

// KWin / KDE backend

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
    DBusConnection* serverConn = ConnectSessionBus(error);
    if (!serverConn)
        return false;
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

bool CaptureKwinRaw(DBusConnection* conn, const char* method, const char* handle,
                    std::vector<unsigned char>& raw, uint32_t& width, uint32_t& height, uint32_t& stride,
                    uint32_t& format, std::string& error)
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
                                                    "org.kde.KWin.ScreenShot2", method);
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
    if (handle)
    {
        const char* handleArg = handle;
        dbus_message_iter_append_basic(&iter, DBUS_TYPE_STRING, &handleArg);
    }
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

bool CaptureKwinScope(const std::string& scope, const std::string& outPath, json& info, std::string& error)
{
    DBusConnection* conn = ConnectSessionBus(error);
    if (!conn)
        return false;
    DbusConnectionGuard guard{conn};

    const char* method = scope == "active" ? "CaptureActiveWindow"
                                          : scope == "screen" ? "CaptureActiveScreen" : "CaptureWorkspace";
    uint32_t width = 0, height = 0, stride = 0, format = 0;
    std::vector<unsigned char> raw;
    if (!CaptureKwinRaw(conn, method, nullptr, raw, width, height, stride, format, error))
        return false;
    std::string png;
    if (!EncodeRgbaAsPng(raw, width, height, stride, format, png, error))
        return false;
    info = json{{"backend", "kwin"}};
    return WriteCapturedPng(outPath, png, info, error);
}

bool CaptureKwinSober(const std::string& outPath, json& info, std::string& error)
{
    DBusConnection* conn = ConnectSessionBus(error);
    if (!conn)
        return false;
    DbusConnectionGuard guard{conn};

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
    if (!CaptureKwinRaw(conn, "CaptureWindow", best->uuid.c_str(), raw, width, height, stride, format, error))
        return false;
    std::string png;
    if (!EncodeRgbaAsPng(raw, width, height, stride, format, png, error))
        return false;

    info = json{
        {"backend", "kwin"},
        {"window_id", best->uuid},
        {"window_pid", best->pid},
        {"window_title", best->caption},
    };
    return WriteCapturedPng(outPath, png, info, error);
}

// Hyprland backend

int JsonIntOr(const json& object, const char* key, int fallback = 0)
{
    if (!object.is_object() || !object.contains(key))
        return fallback;
    const auto& value = object[key];
    if (value.is_number_integer())
        return value.get<int>();
    if (value.is_number_unsigned())
        return static_cast<int>(value.get<unsigned int>());
    return fallback;
}

std::string JsonStringOr(const json& object, const char* key, const std::string& fallback = {})
{
    if (!object.is_object() || !object.contains(key))
        return fallback;
    const auto& value = object[key];
    return value.is_string() ? value.get<std::string>() : fallback;
}

bool JsonBoolOr(const json& object, const char* key, bool fallback = false)
{
    if (!object.is_object() || !object.contains(key))
        return fallback;
    const auto& value = object[key];
    return value.is_boolean() ? value.get<bool>() : fallback;
}

bool JsonPoint(const json& item, const char* key, int& x, int& y)
{
    if (!item.contains(key))
        return false;
    const auto& value = item[key];
    if (!value.is_array() || value.size() < 2 || !value[0].is_number() || !value[1].is_number())
        return false;
    x = value[0].get<int>();
    y = value[1].get<int>();
    return true;
}

bool RunHyprctl(const std::vector<std::string>& args, json& parsed, std::string& error)
{
    std::vector<std::string> command{"hyprctl"};
    command.insert(command.end(), args.begin(), args.end());
    const CommandOutput result = RunCommandCapture(command);
    if (!result.spawned)
    {
        error = "hyprctl could not be started";
        return false;
    }
    if (result.exitCode != 0)
    {
        error = "hyprctl exited with code " + std::to_string(result.exitCode);
        const std::string details = TrimText(result.err);
        if (!details.empty())
            error += ": " + details;
        return false;
    }
    try
    {
        parsed = json::parse(result.out);
    }
    catch (const std::exception& e)
    {
        error = std::string("Could not parse hyprctl output: ") + e.what();
        return false;
    }
    return true;
}

int HyprlandActiveWorkspace()
{
    json workspace;
    std::string ignored;
    if (!RunHyprctl({"-j", "activeworkspace"}, workspace, ignored) || !workspace.is_object())
        return -1;
    return JsonIntOr(workspace, "id", -1);
}

bool CaptureHyprlandSober(const std::string& outPath, json& info, std::string& error)
{
    if (!CommandExists("hyprctl"))
    {
        error = "hyprctl is required on Hyprland";
        return false;
    }
    if (!CommandExists("grim"))
    {
        error = "grim is required to capture the Sober window on Hyprland";
        return false;
    }
    json clients;
    if (!RunHyprctl({"-j", "clients"}, clients, error))
        return false;
    if (!clients.is_array())
    {
        error = "hyprctl returned an invalid client list";
        return false;
    }
    const int activeWorkspace = HyprlandActiveWorkspace();

    struct Candidate
    {
        WindowInfo window;
    };
    std::vector<Candidate> candidates;
    bool matchedOtherWorkspace = false;
    for (const auto& item : clients)
    {
        if (!item.is_object())
            continue;
        WindowInfo window;
        window.resourceClass = JsonStringOr(item, "class");
        window.resourceName = JsonStringOr(item, "initialClass");
        window.desktopFile = window.resourceClass;
        window.caption = JsonStringOr(item, "title");
        window.pid = JsonIntOr(item, "pid");
        window.minimized = JsonBoolOr(item, "hidden", false);
        window.visible = JsonBoolOr(item, "mapped", true) && !window.minimized;
        window.active = JsonIntOr(item, "focusHistoryID", -1) == 0;
        if (!JsonPoint(item, "at", window.x, window.y) || !JsonPoint(item, "size", window.width, window.height))
            continue;
        if (window.width <= 0 || window.height <= 0)
            continue;
        if (!WindowLooksLikeSober(window))
            continue;
        int workspaceId = 0;
        if (item.contains("workspace") && item["workspace"].is_object())
            workspaceId = JsonIntOr(item["workspace"], "id");
        if (!window.visible || (activeWorkspace >= 0 && workspaceId != activeWorkspace))
        {
            matchedOtherWorkspace = true;
            continue;
        }
        candidates.push_back({std::move(window)});
    }
    if (candidates.empty())
    {
        error = matchedOtherWorkspace ? "Sober window is on another workspace" : "Sober window not found on Hyprland";
        return false;
    }
    const WindowInfo* best = &candidates.front().window;
    for (const auto& candidate : candidates)
    {
        const auto& window = candidate.window;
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

    const std::string geometry = std::to_string(best->x) + "," + std::to_string(best->y) + " " +
                                 std::to_string(best->width) + "x" + std::to_string(best->height);
    if (!RunToFile({"grim", "-g", geometry, outPath}, outPath, error))
        return false;
    info = json{
        {"backend", "hyprland"},
        {"window_pid", best->pid},
        {"window_title", best->caption},
    };
    return FinalizeFileInfo(outPath, info, error);
}

bool CaptureHyprlandScope(const std::string& scope, const std::string& outPath, json& info, std::string& error)
{
    if (!CommandExists("hyprctl"))
    {
        error = "hyprctl is required on Hyprland";
        return false;
    }
    if (!CommandExists("grim"))
    {
        error = "grim is required for screenshots on Hyprland";
        return false;
    }
    if (scope == "active")
    {
        json active;
        if (!RunHyprctl({"-j", "activewindow"}, active, error))
            return false;
        if (!active.is_object() || JsonStringOr(active, "address").empty())
        {
            error = "No active window";
            return false;
        }
        int x = 0, y = 0, width = 0, height = 0;
        if (!JsonPoint(active, "at", x, y) || !JsonPoint(active, "size", width, height) || width <= 0 ||
            height <= 0)
        {
            error = "Could not determine active window geometry";
            return false;
        }
        const std::string geometry =
            std::to_string(x) + "," + std::to_string(y) + " " + std::to_string(width) + "x" + std::to_string(height);
        if (!RunToFile({"grim", "-g", geometry, outPath}, outPath, error))
            return false;
    }
    else if (scope == "screen")
    {
        json monitors;
        std::string ignored;
        bool focusedFound = false;
        if (RunHyprctl({"-j", "monitors"}, monitors, ignored) && monitors.is_array())
        {
            for (const auto& monitor : monitors)
            {
                if (monitor.is_object() && JsonBoolOr(monitor, "focused", false))
                {
                    const std::string name = JsonStringOr(monitor, "name");
                    if (!name.empty() && RunToFile({"grim", "-o", name, outPath}, outPath, error))
                        focusedFound = true;
                    break;
                }
            }
        }
        if (!focusedFound)
        {
            if (!RunToFile({"grim", outPath}, outPath, error))
                return false;
        }
    }
    else
    {
        if (!RunToFile({"grim", outPath}, outPath, error))
            return false;
    }
    info = json{{"backend", "hyprland"}};
    return FinalizeFileInfo(outPath, info, error);
}

// Sway / wlroots backend

bool GetSwayRect(const json& node, int& x, int& y, int& width, int& height)
{
    if (!node.contains("rect") || !node["rect"].is_object())
        return false;
    const auto& rect = node["rect"];
    x = JsonIntOr(rect, "x");
    y = JsonIntOr(rect, "y");
    width = JsonIntOr(rect, "width");
    height = JsonIntOr(rect, "height");
    return width > 0 && height > 0;
}

void CollectSwayNodes(const json& node, std::vector<const json*>& out)
{
    if (!node.is_object())
        return;
    out.push_back(&node);
    for (const char* key : {"nodes", "floating_nodes"})
    {
        if (node.contains(key) && node[key].is_array())
        {
            for (const auto& child : node[key])
                CollectSwayNodes(child, out);
        }
    }
}

bool SwayNodeToWindow(const json& node, WindowInfo& window)
{
    const std::string appId = JsonStringOr(node, "app_id");
    std::string windowClass;
    std::string instance;
    std::string title;
    if (node.contains("window_properties") && node["window_properties"].is_object())
    {
        const auto& props = node["window_properties"];
        windowClass = JsonStringOr(props, "class");
        instance = JsonStringOr(props, "instance");
        title = JsonStringOr(props, "title");
    }
    window.resourceClass = !appId.empty() ? appId : windowClass;
    window.resourceName = instance;
    window.desktopFile = appId;
    window.caption = JsonStringOr(node, "name");
    if (window.caption.empty())
        window.caption = title;
    window.pid = JsonIntOr(node, "pid");
    window.visible = JsonBoolOr(node, "visible", true);
    window.minimized = !window.visible;
    window.active = JsonBoolOr(node, "focused", false);
    if (!GetSwayRect(node, window.x, window.y, window.width, window.height))
        return false;
    const bool hasWindow = JsonIntOr(node, "window") != 0 || window.pid > 0 || !appId.empty() ||
                           !windowClass.empty();
    return hasWindow;
}

bool RunSwaymsg(const std::vector<std::string>& args, json& parsed, std::string& error)
{
    std::vector<std::string> command{"swaymsg"};
    command.insert(command.end(), args.begin(), args.end());
    const CommandOutput result = RunCommandCapture(command);
    if (!result.spawned)
    {
        error = "swaymsg could not be started";
        return false;
    }
    if (result.exitCode != 0)
    {
        error = "swaymsg exited with code " + std::to_string(result.exitCode);
        const std::string details = TrimText(result.err);
        if (!details.empty())
            error += ": " + details;
        return false;
    }
    try
    {
        parsed = json::parse(result.out);
    }
    catch (const std::exception& e)
    {
        error = std::string("Could not parse swaymsg output: ") + e.what();
        return false;
    }
    return true;
}

bool CaptureSwaySober(const std::string& outPath, json& info, std::string& error)
{
    if (!CommandExists("swaymsg"))
    {
        error = "swaymsg is required on Sway";
        return false;
    }
    if (!CommandExists("grim"))
    {
        error = "grim is required to capture the Sober window on Sway";
        return false;
    }
    json tree;
    if (!RunSwaymsg({"-t", "get_tree", "-r"}, tree, error))
        return false;
    std::vector<const json*> nodes;
    CollectSwayNodes(tree, nodes);

    std::vector<WindowInfo> candidates;
    bool matchedOtherWorkspace = false;
    for (const json* node : nodes)
    {
        WindowInfo window;
        if (!SwayNodeToWindow(*node, window))
            continue;
        if (!WindowLooksLikeSober(window))
            continue;
        if (!window.visible)
        {
            matchedOtherWorkspace = true;
            continue;
        }
        candidates.push_back(std::move(window));
    }
    if (candidates.empty())
    {
        error = matchedOtherWorkspace ? "Sober window is on another workspace" : "Sober window not found on Sway";
        return false;
    }
    const WindowInfo* best = &candidates.front();
    for (const auto& window : candidates)
    {
        const long long area = static_cast<long long>(window.width) * window.height;
        const long long bestArea = static_cast<long long>(best->width) * best->height;
        if (area > bestArea || (area == bestArea && window.active && !best->active))
            best = &window;
    }
    const std::string geometry = std::to_string(best->x) + "," + std::to_string(best->y) + " " +
                                 std::to_string(best->width) + "x" + std::to_string(best->height);
    if (!RunToFile({"grim", "-g", geometry, outPath}, outPath, error))
        return false;
    info = json{
        {"backend", "sway"},
        {"window_pid", best->pid},
        {"window_title", best->caption},
    };
    return FinalizeFileInfo(outPath, info, error);
}

bool CaptureSwayScope(const std::string& scope, const std::string& outPath, json& info, std::string& error)
{
    if (!CommandExists("swaymsg"))
    {
        error = "swaymsg is required on Sway";
        return false;
    }
    if (!CommandExists("grim"))
    {
        error = "grim is required for screenshots on Sway";
        return false;
    }
    if (scope == "active")
    {
        json tree;
        if (!RunSwaymsg({"-t", "get_tree", "-r"}, tree, error))
            return false;
        std::vector<const json*> nodes;
        CollectSwayNodes(tree, nodes);
        const json* focused = nullptr;
        for (const json* node : nodes)
        {
            if (JsonBoolOr(*node, "focused", false) && JsonIntOr(*node, "window") != 0)
            {
                focused = node;
                break;
            }
            if (JsonBoolOr(*node, "focused", false) &&
                (JsonIntOr(*node, "pid") > 0 || !JsonStringOr(*node, "app_id").empty()))
            {
                focused = node;
                break;
            }
        }
        int x = 0, y = 0, width = 0, height = 0;
        if (!focused || !GetSwayRect(*focused, x, y, width, height))
        {
            error = "Could not determine active window geometry";
            return false;
        }
        const std::string geometry =
            std::to_string(x) + "," + std::to_string(y) + " " + std::to_string(width) + "x" + std::to_string(height);
        if (!RunToFile({"grim", "-g", geometry, outPath}, outPath, error))
            return false;
    }
    else if (scope == "screen")
    {
        json outputs;
        std::string ignored;
        bool captured = false;
        if (RunSwaymsg({"-t", "get_outputs", "-r"}, outputs, ignored) && outputs.is_array())
        {
            for (const auto& output : outputs)
            {
                if (output.is_object() && JsonBoolOr(output, "focused", false))
                {
                    const std::string name = JsonStringOr(output, "name");
                    if (!name.empty() && RunToFile({"grim", "-o", name, outPath}, outPath, error))
                        captured = true;
                    break;
                }
            }
        }
        if (!captured)
        {
            if (!RunToFile({"grim", outPath}, outPath, error))
                return false;
        }
    }
    else
    {
        if (!RunToFile({"grim", outPath}, outPath, error))
            return false;
    }
    info = json{{"backend", "sway"}};
    return FinalizeFileInfo(outPath, info, error);
}

// Generic wlroots fallback

bool CaptureGrimScope(const std::string& scope, const std::string& outPath, json& info, std::string& error)
{
    if (scope == "active")
    {
        error = "Active window capture is not supported by the generic wlroots fallback";
        return false;
    }
    if (!RunToFile({"grim", outPath}, outPath, error))
        return false;
    info = json{{"backend", "grim"}};
    return FinalizeFileInfo(outPath, info, error);
}

// GNOME Shell backend

bool ParseBoolStringReply(DBusMessage* reply, bool& success, std::string& filename)
{
    DBusMessageIter iter;
    if (!dbus_message_iter_init(reply, &iter))
        return false;
    DBusMessageIter fields;
    if (dbus_message_iter_get_arg_type(&iter) == DBUS_TYPE_STRUCT)
        dbus_message_iter_recurse(&iter, &fields);
    else
        fields = iter;
    if (dbus_message_iter_get_arg_type(&fields) != DBUS_TYPE_BOOLEAN)
        return false;
    dbus_bool_t ok = FALSE;
    dbus_message_iter_get_basic(&fields, &ok);
    success = ok != FALSE;
    if (dbus_message_iter_next(&fields) && dbus_message_iter_get_arg_type(&fields) == DBUS_TYPE_STRING)
    {
        const char* name = nullptr;
        dbus_message_iter_get_basic(&fields, &name);
        if (name)
            filename = name;
    }
    return true;
}

bool CaptureGnomeScope(const std::string& scope, const std::string& outPath, json& info, std::string& error)
{
    DBusConnection* conn = ConnectSessionBus(error);
    if (!conn)
        return false;
    DbusConnectionGuard guard{conn};

    const bool wantWindow = scope == "active";
    const char* method = wantWindow ? "ScreenshotWindow" : "Screenshot";
    DBusMessage* msg = dbus_message_new_method_call("org.gnome.Shell.Screenshot", "/org/gnome/Shell/Screenshot",
                                                    "org.gnome.Shell.Screenshot", method);
    if (!msg)
    {
        error = "Could not allocate D-Bus message";
        return false;
    }
    DBusMessageIter iter;
    dbus_message_iter_init_append(msg, &iter);
    if (wantWindow)
    {
        dbus_bool_t includeFrame = TRUE;
        dbus_bool_t includeCursor = FALSE;
        dbus_bool_t flash = FALSE;
        dbus_message_iter_append_basic(&iter, DBUS_TYPE_BOOLEAN, &includeFrame);
        dbus_message_iter_append_basic(&iter, DBUS_TYPE_BOOLEAN, &includeCursor);
        dbus_message_iter_append_basic(&iter, DBUS_TYPE_BOOLEAN, &flash);
    }
    else
    {
        dbus_bool_t includeCursor = FALSE;
        dbus_bool_t flash = FALSE;
        dbus_message_iter_append_basic(&iter, DBUS_TYPE_BOOLEAN, &includeCursor);
        dbus_message_iter_append_basic(&iter, DBUS_TYPE_BOOLEAN, &flash);
    }
    const char* filename = outPath.c_str();
    dbus_message_iter_append_basic(&iter, DBUS_TYPE_STRING, &filename);

    DBusMessage* reply = nullptr;
    const bool called = DbusCall(conn, msg, &reply, error, 8000);
    dbus_message_unref(msg);
    if (!called)
        return false;

    bool success = false;
    std::string usedFilename;
    const bool parsed = ParseBoolStringReply(reply, success, usedFilename);
    dbus_message_unref(reply);
    if (!parsed)
    {
        error = "GNOME Shell returned an invalid screenshot reply";
        return false;
    }
    if (!success)
    {
        error = "GNOME Shell screenshot request failed";
        return false;
    }
    std::error_code ec;
    if (!usedFilename.empty() && usedFilename != outPath && fs::exists(usedFilename, ec))
    {
        fs::rename(usedFilename, outPath, ec);
        if (ec)
        {
            ec.clear();
            fs::copy_file(usedFilename, outPath, fs::copy_options::overwrite_existing, ec);
            if (!ec)
                fs::remove(usedFilename, ec);
        }
        if (ec)
        {
            error = "Could not move GNOME screenshot to " + outPath + ": " + ec.message();
            return false;
        }
    }
    info = json{{"backend", "gnome"}};
    return FinalizeFileInfo(outPath, info, error);
}

// X11 backend. libX11 is loaded at runtime so Wayland-only installs do not need it.

std::atomic<int> g_x11Error{0};

int X11ErrorHandler(Display*, XErrorEvent* event)
{
    g_x11Error.store(event ? event->error_code : 0);
    return 0;
}

struct X11Api
{
    void* lib = nullptr;
    decltype(&XOpenDisplay) OpenDisplay = nullptr;
    decltype(&XCloseDisplay) CloseDisplay = nullptr;
    decltype(&XDefaultRootWindow) GetRootWindow = nullptr;
    decltype(&XInternAtom) InternAtom = nullptr;
    decltype(&XGetWindowProperty) GetWindowProperty = nullptr;
    decltype(&XFree) Free = nullptr;
    decltype(&XQueryTree) QueryTree = nullptr;
    decltype(&XGetClassHint) GetClassHint = nullptr;
    decltype(&XGetWindowAttributes) GetWindowAttributes = nullptr;
    decltype(&XGetImage) GetImage = nullptr;
    decltype(&XGetInputFocus) GetInputFocus = nullptr;
    decltype(&XSetErrorHandler) SetErrorHandler = nullptr;

    ~X11Api()
    {
        if (lib)
            ::dlclose(lib);
    }

    bool Load(std::string& error)
    {
        lib = ::dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL);
        if (!lib)
            lib = ::dlopen("libX11.so", RTLD_LAZY | RTLD_LOCAL);
        if (!lib)
        {
            error = "libX11 is not available";
            return false;
        }
        bool ok = true;
#define KW_LOAD_X11(field, symbol)                                                                  \
    do                                                                                              \
    {                                                                                               \
        field = reinterpret_cast<decltype(field)>(::dlsym(lib, symbol));                            \
        if (!field)                                                                                 \
            ok = false;                                                                             \
    } while (0)
        KW_LOAD_X11(OpenDisplay, "XOpenDisplay");
        KW_LOAD_X11(CloseDisplay, "XCloseDisplay");
        KW_LOAD_X11(GetRootWindow, "XDefaultRootWindow");
        KW_LOAD_X11(InternAtom, "XInternAtom");
        KW_LOAD_X11(GetWindowProperty, "XGetWindowProperty");
        KW_LOAD_X11(Free, "XFree");
        KW_LOAD_X11(QueryTree, "XQueryTree");
        KW_LOAD_X11(GetClassHint, "XGetClassHint");
        KW_LOAD_X11(GetWindowAttributes, "XGetWindowAttributes");
        KW_LOAD_X11(GetImage, "XGetImage");
        KW_LOAD_X11(GetInputFocus, "XGetInputFocus");
        KW_LOAD_X11(SetErrorHandler, "XSetErrorHandler");
#undef KW_LOAD_X11
        if (!ok)
        {
            error = "Could not load libX11 symbols";
            return false;
        }
        return true;
    }
};

struct X11Atoms
{
    Atom clientList = 0;
    Atom activeWindow = 0;
    Atom wmPid = 0;
    Atom netWmName = 0;
    Atom wmName = 0;
};

struct X11Session
{
    X11Api api;
    Display* display = nullptr;
    Window root = 0;
    X11Atoms atoms;
    XErrorHandler previousHandler = nullptr;

    ~X11Session()
    {
        if (display && api.CloseDisplay)
            api.CloseDisplay(display);
        if (api.SetErrorHandler && previousHandler)
            api.SetErrorHandler(previousHandler);
    }

    bool Open(std::string& error)
    {
        if (!HasEnv("DISPLAY"))
        {
            error = "DISPLAY is not set";
            return false;
        }
        if (!api.Load(error))
            return false;
        display = api.OpenDisplay(nullptr);
        if (!display)
        {
            error = "Could not open the X11 display";
            return false;
        }
        previousHandler = api.SetErrorHandler(X11ErrorHandler);
        root = api.GetRootWindow(display);
        atoms.clientList = api.InternAtom(display, "_NET_CLIENT_LIST", False);
        atoms.activeWindow = api.InternAtom(display, "_NET_ACTIVE_WINDOW", False);
        atoms.wmPid = api.InternAtom(display, "_NET_WM_PID", False);
        atoms.netWmName = api.InternAtom(display, "_NET_WM_NAME", False);
        atoms.wmName = api.InternAtom(display, "WM_NAME", False);
        return true;
    }
};

bool X11GetProperty(X11Api& api, Display* display, Window window, Atom property, Atom& actualType, int& actualFormat,
                    unsigned long& nitems, unsigned char*& data)
{
    unsigned long bytesAfter = 0;
    data = nullptr;
    actualType = 0;
    const int status = api.GetWindowProperty(display, window, property, 0, 4096, False, 0, &actualType,
                                             &actualFormat, &nitems, &bytesAfter, &data);
    if (status != Success || actualType == 0 || !data)
    {
        if (data)
            api.Free(data);
        data = nullptr;
        return false;
    }
    return true;
}

std::string X11GetStringProperty(X11Api& api, Display* display, Window window, Atom property)
{
    Atom type = 0;
    int format = 0;
    unsigned long nitems = 0;
    unsigned char* data = nullptr;
    if (!X11GetProperty(api, display, window, property, type, format, nitems, data))
        return {};
    std::string out;
    if (format == 8 && nitems > 0)
        out.assign(reinterpret_cast<const char*>(data),
                   ::strnlen(reinterpret_cast<const char*>(data), nitems));
    api.Free(data);
    return out;
}

bool X11GetCardinal(X11Api& api, Display* display, Window window, Atom property, unsigned long& value)
{
    Atom type = 0;
    int format = 0;
    unsigned long nitems = 0;
    unsigned char* data = nullptr;
    if (!X11GetProperty(api, display, window, property, type, format, nitems, data))
        return false;
    const bool ok = format == 32 && nitems >= 1;
    if (ok)
        value = *reinterpret_cast<unsigned long*>(data);
    api.Free(data);
    return ok;
}

std::vector<Window> X11GetWindowIds(X11Api& api, Display* display, Window root, Atom clientList)
{
    std::vector<Window> windows;
    Atom type = 0;
    int format = 0;
    unsigned long nitems = 0;
    unsigned char* data = nullptr;
    if (X11GetProperty(api, display, root, clientList, type, format, nitems, data))
    {
        if (format == 32)
        {
            const unsigned long* ids = reinterpret_cast<const unsigned long*>(data);
            for (unsigned long i = 0; i < nitems; ++i)
                windows.push_back(static_cast<Window>(ids[i]));
        }
        api.Free(data);
    }
    if (!windows.empty())
        return windows;

    Window rootReturn = 0;
    Window parentReturn = 0;
    Window* children = nullptr;
    unsigned int count = 0;
    if (api.QueryTree(display, root, &rootReturn, &parentReturn, &children, &count) && children)
    {
        for (unsigned int i = 0; i < count; ++i)
        {
            windows.push_back(children[i]);
            Window childRoot = 0;
            Window childParent = 0;
            Window* grandchildren = nullptr;
            unsigned int grandCount = 0;
            if (api.QueryTree(display, children[i], &childRoot, &childParent, &grandchildren, &grandCount) &&
                grandchildren)
            {
                for (unsigned int j = 0; j < grandCount; ++j)
                    windows.push_back(grandchildren[j]);
                api.Free(grandchildren);
            }
        }
        api.Free(children);
    }
    return windows;
}

bool X11DescribeWindow(X11Api& api, Display* display, Window window, const X11Atoms& atoms, WindowInfo& out)
{
    XWindowAttributes attributes{};
    g_x11Error.store(0);
    if (!api.GetWindowAttributes(display, window, &attributes))
        return false;
    if (attributes.width <= 0 || attributes.height <= 0)
        return false;
    out.width = attributes.width;
    out.height = attributes.height;
    out.visible = attributes.map_state == IsViewable;
    out.minimized = !out.visible;
    out.caption = X11GetStringProperty(api, display, window, atoms.netWmName);
    if (out.caption.empty())
        out.caption = X11GetStringProperty(api, display, window, atoms.wmName);
    XClassHint hint{};
    if (api.GetClassHint(display, window, &hint))
    {
        if (hint.res_name)
        {
            out.resourceName = hint.res_name;
            api.Free(hint.res_name);
        }
        if (hint.res_class)
        {
            out.resourceClass = hint.res_class;
            api.Free(hint.res_class);
        }
    }
    unsigned long pid = 0;
    if (X11GetCardinal(api, display, window, atoms.wmPid, pid))
        out.pid = static_cast<int>(pid);
    return true;
}

unsigned int MaskTo8(uint32_t value, unsigned long mask)
{
    if (mask == 0)
        return 0;
    int shift = 0;
    while (((mask >> shift) & 1UL) == 0 && shift < 32)
        ++shift;
    const unsigned long narrowed = mask >> shift;
    if (narrowed == 0)
        return 0;
    const unsigned int channel = static_cast<unsigned int>((value & mask) >> shift);
    return static_cast<unsigned int>((static_cast<uint64_t>(channel) * 255 + narrowed / 2) / narrowed);
}

bool X11ImageToPng(XImage* image, uint32_t& outWidth, uint32_t& outHeight, std::string& pngOut,
                   std::string& error)
{
    if (!image || !image->data || image->width <= 0 || image->height <= 0)
    {
        error = "X11 returned an invalid image";
        return false;
    }
    const int bytesPerPixel = (image->bits_per_pixel + 7) / 8;
    if (bytesPerPixel < 1 || bytesPerPixel > 4)
    {
        error = "Unsupported X11 pixel size";
        return false;
    }
    outWidth = static_cast<uint32_t>(image->width);
    outHeight = static_cast<uint32_t>(image->height);
    std::vector<unsigned char> rgba(static_cast<size_t>(outWidth) * outHeight * 4);
    for (uint32_t y = 0; y < outHeight; ++y)
    {
        const unsigned char* row =
            reinterpret_cast<const unsigned char*>(image->data) + static_cast<size_t>(y) * image->bytes_per_line;
        for (uint32_t x = 0; x < outWidth; ++x)
        {
            uint32_t value = 0;
            for (int b = 0; b < bytesPerPixel; ++b)
            {
                const int shift = image->byte_order == LSBFirst ? b * 8 : (bytesPerPixel - 1 - b) * 8;
                value |= static_cast<uint32_t>(row[x * bytesPerPixel + b]) << shift;
            }
            const size_t offset = (static_cast<size_t>(y) * outWidth + x) * 4;
            rgba[offset + 0] = static_cast<unsigned char>(MaskTo8(value, image->red_mask));
            rgba[offset + 1] = static_cast<unsigned char>(MaskTo8(value, image->green_mask));
            rgba[offset + 2] = static_cast<unsigned char>(MaskTo8(value, image->blue_mask));
            rgba[offset + 3] = 255;
        }
    }
    return EncodeRgbaAsPng(rgba, outWidth, outHeight, outWidth * 4, 17, pngOut, error);
}

bool X11CaptureWindowPng(X11Api& api, Display* display, Window window, uint32_t& width, uint32_t& height,
                         std::string& pngOut, std::string& error)
{
    XWindowAttributes attributes{};
    g_x11Error.store(0);
    if (!api.GetWindowAttributes(display, window, &attributes) || attributes.width <= 0 ||
        attributes.height <= 0)
    {
        error = "X11 window is not available";
        return false;
    }
    if (attributes.map_state != IsViewable)
    {
        error = "X11 window is minimized or hidden";
        return false;
    }
    g_x11Error.store(0);
    XImage* image = api.GetImage(display, window, 0, 0, static_cast<unsigned int>(attributes.width),
                                 static_cast<unsigned int>(attributes.height), AllPlanes, ZPixmap);
    if (!image)
    {
        error = "XGetImage failed";
        return false;
    }
    const bool ok = X11ImageToPng(image, width, height, pngOut, error);
    XDestroyImage(image);
    return ok;
}

bool CaptureX11Sober(const std::string& outPath, json& info, std::string& error)
{
    X11Session session;
    if (!session.Open(error))
        return false;
    const auto ids = X11GetWindowIds(session.api, session.display, session.root, session.atoms.clientList);
    struct Candidate
    {
        Window id;
        WindowInfo info;
    };
    std::vector<Candidate> candidates;
    for (Window id : ids)
    {
        WindowInfo window;
        if (!X11DescribeWindow(session.api, session.display, id, session.atoms, window))
            continue;
        if (!WindowLooksLikeSober(window))
            continue;
        if (!window.visible)
            continue;
        candidates.push_back({id, std::move(window)});
    }
    if (candidates.empty())
    {
        error = "Sober window not found on X11";
        return false;
    }
    const Candidate* best = &candidates.front();
    for (const auto& candidate : candidates)
    {
        const long long area = static_cast<long long>(candidate.info.width) * candidate.info.height;
        const long long bestArea = static_cast<long long>(best->info.width) * best->info.height;
        if (area > bestArea)
            best = &candidate;
    }
    uint32_t width = 0;
    uint32_t height = 0;
    std::string png;
    if (!X11CaptureWindowPng(session.api, session.display, best->id, width, height, png, error))
        return false;
    char idText[32]{};
    std::snprintf(idText, sizeof(idText), "0x%lx", static_cast<unsigned long>(best->id));
    info = json{
        {"backend", "x11"},
        {"window_id", std::string(idText)},
        {"window_pid", best->info.pid},
        {"window_title", best->info.caption},
    };
    return WriteCapturedPng(outPath, png, info, error);
}

bool X11ActiveWindow(X11Api& api, Display* display, Window root, const X11Atoms& atoms)
{
    unsigned long active = 0;
    if (X11GetCardinal(api, display, root, atoms.activeWindow, active) && active != 0)
        return static_cast<Window>(active);
    Window focused = 0;
    int revert = 0;
    if (api.GetInputFocus(display, &focused, &revert) && focused != 0 && focused != PointerRoot)
        return focused;
    return 0;
}

bool CaptureX11Scope(const std::string& scope, const std::string& outPath, json& info, std::string& error)
{
    X11Session session;
    if (!session.Open(error))
        return false;
    Window target = session.root;
    if (scope == "active")
    {
        target = X11ActiveWindow(session.api, session.display, session.root, session.atoms);
        if (target == 0)
        {
            error = "No active X11 window";
            return false;
        }
    }
    uint32_t width = 0;
    uint32_t height = 0;
    std::string png;
    if (!X11CaptureWindowPng(session.api, session.display, target, width, height, png, error))
        return false;
    info = json{{"backend", "x11"}};
    if (scope == "active")
    {
        WindowInfo window;
        if (X11DescribeWindow(session.api, session.display, target, session.atoms, window))
        {
            info["window_pid"] = window.pid;
            info["window_title"] = window.caption;
        }
    }
    return WriteCapturedPng(outPath, png, info, error);
}

struct DesktopEnvironment
{
    bool kde = false;
    bool hyprland = false;
    bool sway = false;
    bool gnome = false;
    bool hasDisplay = false;
    bool wayland = false;
};

DesktopEnvironment DetectEnvironment()
{
    DesktopEnvironment env;
    const char* rawDesktop = std::getenv("XDG_CURRENT_DESKTOP");
    const std::string desktop = LowerCopy(rawDesktop ? rawDesktop : "");
    env.kde = desktop.find("kde") != std::string::npos || HasEnv("KDE_FULL_SESSION") ||
              HasEnv("KDE_SESSION_VERSION");
    env.hyprland = desktop.find("hyprland") != std::string::npos || HasEnv("HYPRLAND_INSTANCE_SIGNATURE");
    env.sway = desktop.find("sway") != std::string::npos || HasEnv("SWAYSOCK");
    env.gnome = desktop.find("gnome") != std::string::npos || desktop.find("unity") != std::string::npos ||
                HasEnv("GNOME_DESKTOP_SESSION_ID");
    env.hasDisplay = HasEnv("DISPLAY");
    env.wayland = HasEnv("WAYLAND_DISPLAY");
    return env;
}

std::string JoinErrors(const std::vector<std::string>& errors)
{
    std::string out;
    for (const auto& error : errors)
    {
        if (error.empty())
            continue;
        if (!out.empty())
            out += "; ";
        out += error;
    }
    return out;
}

} // namespace

bool Capture(const std::string& scope, const std::string& outPath, json& info, std::string& error)
{
    if (scope != "sober" && scope != "active" && scope != "screen" && scope != "full")
    {
        error = "Invalid scope (use sober, active, screen, or full)";
        return false;
    }

    const DesktopEnvironment env = DetectEnvironment();
    std::vector<std::string> errors;

    auto tryBackend = [&](const std::string& label, auto&& backend) -> bool
    {
        json backendInfo = json::object();
        std::string backendError;
        if (backend(outPath, backendInfo, backendError))
        {
            info = std::move(backendInfo);
            return true;
        }
        std::error_code ec;
        fs::remove(outPath, ec);
        errors.push_back(label + ": " + (backendError.empty() ? "failed" : backendError));
        return false;
    };

    if (scope == "sober")
    {
        if (env.kde || (!env.hyprland && !env.sway && !env.gnome))
        {
            if (tryBackend("KWin", [&](const std::string& out, json& outInfo, std::string& outError)
                           { return CaptureKwinSober(out, outInfo, outError); }))
                return true;
        }
        if (env.hyprland || (!env.kde && !env.sway && !env.gnome && CommandExists("hyprctl")))
        {
            if (tryBackend("Hyprland", [&](const std::string& out, json& outInfo, std::string& outError)
                           { return CaptureHyprlandSober(out, outInfo, outError); }))
                return true;
        }
        if (env.sway || (!env.kde && !env.hyprland && !env.gnome && CommandExists("swaymsg")))
        {
            if (tryBackend("Sway", [&](const std::string& out, json& outInfo, std::string& outError)
                           { return CaptureSwaySober(out, outInfo, outError); }))
                return true;
        }
        if (env.hasDisplay)
        {
            if (tryBackend("X11", [&](const std::string& out, json& outInfo, std::string& outError)
                           { return CaptureX11Sober(out, outInfo, outError); }))
                return true;
        }
        if (env.gnome)
            errors.push_back(
                "GNOME: GNOME Shell cannot capture an unfocused window; focus Sober and use scope \"active\", or use "
                "scope \"screen\" or \"full\"");
        if (errors.empty())
            errors.push_back("No supported screenshot backend was found");
        error = JoinErrors(errors);
        return false;
    }

    if (env.kde || (!env.hyprland && !env.sway && !env.gnome))
    {
        if (tryBackend("KWin", [&](const std::string& out, json& outInfo, std::string& outError)
                       { return CaptureKwinScope(scope, out, outInfo, outError); }))
            return true;
        if (env.kde && CommandExists("spectacle"))
        {
            if (tryBackend("spectacle", [&](const std::string& out, json& outInfo, std::string& outError)
                           { return RunScopeCommand(scope, out, outInfo, outError); }))
                return true;
        }
    }
    if (env.hyprland || (!env.kde && !env.sway && !env.gnome && CommandExists("hyprctl")))
    {
        if (tryBackend("Hyprland", [&](const std::string& out, json& outInfo, std::string& outError)
                       { return CaptureHyprlandScope(scope, out, outInfo, outError); }))
            return true;
    }
    if (env.sway || (!env.kde && !env.hyprland && !env.gnome && CommandExists("swaymsg")))
    {
        if (tryBackend("Sway", [&](const std::string& out, json& outInfo, std::string& outError)
                       { return CaptureSwayScope(scope, out, outInfo, outError); }))
            return true;
    }
    if (env.gnome)
    {
        if (tryBackend("GNOME", [&](const std::string& out, json& outInfo, std::string& outError)
                       { return CaptureGnomeScope(scope, out, outInfo, outError); }))
            return true;
    }
    if (env.wayland && !env.gnome && scope != "active" && CommandExists("grim"))
    {
        if (tryBackend("grim", [&](const std::string& out, json& outInfo, std::string& outError)
                       { return CaptureGrimScope(scope, out, outInfo, outError); }))
            return true;
    }
    if (env.hasDisplay)
    {
        if (tryBackend("X11", [&](const std::string& out, json& outInfo, std::string& outError)
                       { return CaptureX11Scope(scope, out, outInfo, outError); }))
            return true;
    }
    if (errors.empty())
        errors.push_back("No supported screenshot backend was found");
    error = JoinErrors(errors);
    return false;
}

} // namespace Screenshot
