#include "core/control/control_server.hpp"

#include "core/diagnostics/log.hpp"
#include "core/module_info.hpp"
#include "core/scheduler/scheduler.hpp"
#include "port/paths.hpp"
#include "port/instance_registry.hpp"

#include <nlohmann/json.hpp>

#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <mutex>
#include <netinet/in.h>
#include <random>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <cstdlib>

namespace ControlServer
{
namespace
{
constexpr size_t kTokenLength = 32;
constexpr uint32_t kRequestMagic = 0x50445831u;
constexpr uint32_t kResponseMagic = 0x50445832u;
constexpr uint32_t kCommandExecute = 1u;
constexpr uint32_t kCommandPing = 2u;
constexpr uint32_t kCommandExecuteTracked = 3u;
constexpr uint32_t kMaxScriptBytes = 8u * 1024u * 1024u;
constexpr uint32_t kMaxMessageBytes = 64u * 1024u;

struct State
{
    std::mutex mutex;
    std::string token;
    uint32_t port = 0;
    uint64_t createdMs = 0;
    std::string username;
    uint64_t placeId = 0;
    std::string jobId;
};

State g_state;

std::string GenerateToken()
{
    static constexpr char kHex[] = "0123456789abcdef";
    std::random_device device;
    std::string token;
    token.reserve(kTokenLength);
    for (size_t i = 0; i < kTokenLength; ++i)
        token.push_back(kHex[device() & 0xF]);
    return token;
}

bool WriteControlFileLocked()
{
    const std::string dir = ::kw::port::data_dir();
    if (!::kw::port::make_dirs(dir))
        return false;

    const std::string instanceId = ::kw::port::instance_registry::CurrentInstanceId();
    const std::string uiSocket = ::kw::port::instance_registry::UiSocketPath(dir, instanceId);
    const uint64_t now = ::kw::port::instance_registry::NowMs();

    ::kw::port::instance_registry::Instance instance;
    instance.id = instanceId;
    instance.uiSocket = uiSocket;
    instance.token = g_state.token;
    instance.version = ProductInfo::Version;
    instance.username = g_state.username;
    instance.jobId = g_state.jobId;
    if (const char* profileIdEnv = std::getenv("KITTENWARE_PROFILE_ID"); profileIdEnv && *profileIdEnv)
        instance.profileId = profileIdEnv;
    if (const char* profileHomeEnv = std::getenv("KITTENWARE_PROFILE_HOME"); profileHomeEnv && *profileHomeEnv)
        instance.profileHome = profileHomeEnv;
    instance.pid = static_cast<uint32_t>(::getpid());
    if (const char* hostPidEnv = std::getenv("KITTENWARE_SOBER_PID"); hostPidEnv && *hostPidEnv)
    {
        const long parsed = std::strtol(hostPidEnv, nullptr, 10);
        if (parsed > 1 && parsed <= 0xFFFFFFFFl)
            instance.hostPid = static_cast<uint32_t>(parsed);
    }
    instance.port = static_cast<uint16_t>(g_state.port);
    instance.placeId = g_state.placeId;
    instance.createdMs = g_state.createdMs;
    instance.lastSeenMs = now;
    const bool registryOk = ::kw::port::instance_registry::Write(dir, instance);

    nlohmann::json j;
    j["id"] = instanceId;
    j["ui_socket"] = uiSocket;
    j["last_seen_ms"] = std::to_string(now);
    j["token"] = g_state.token;
    j["port"] = g_state.port;
    j["pid"] = static_cast<uint32_t>(::getpid());
    j["host_pid"] = instance.hostPid;
    j["version"] = ProductInfo::Version;
    j["created_ms"] = std::to_string(g_state.createdMs);
    j["username"] = g_state.username;
    j["place_id"] = std::to_string(g_state.placeId);
    j["job_id"] = g_state.jobId;
    j["profile_id"] = instance.profileId;
    j["profile_home"] = instance.profileHome;

    const std::string path = ::kw::port::data_path("control.json");
    const std::string tempPath = path + ".tmp." + instanceId + "." + std::to_string(::getpid());
    const std::string dumped = j.dump(2);
    const int fd = ::open(tempPath.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
    bool legacyOk = false;
    if (fd >= 0)
    {
        size_t offset = 0;
        bool wroteAll = true;
        while (offset < dumped.size())
        {
            const ssize_t wrote = ::write(fd, dumped.data() + offset, dumped.size() - offset);
            if (wrote <= 0)
            {
                wroteAll = false;
                break;
            }
            offset += static_cast<size_t>(wrote);
        }
        ::fchmod(fd, 0600);
        ::close(fd);
        if (wroteAll)
            legacyOk = ::rename(tempPath.c_str(), path.c_str()) == 0;
        else
            ::unlink(tempPath.c_str());
    }
    return registryOk && legacyOk;
}

bool ReadExact(int fd, void* buffer, size_t size)
{
    char* out = static_cast<char*>(buffer);
    size_t offset = 0;
    while (offset < size)
    {
        const ssize_t n = ::recv(fd, out + offset, size - offset, 0);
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

bool SendExact(int fd, const void* buffer, size_t size)
{
    const char* data = static_cast<const char*>(buffer);
    size_t offset = 0;
    while (offset < size)
    {
        const ssize_t n = ::send(fd, data + offset, size - offset, MSG_NOSIGNAL);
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
    uint64_t value = 0;
    for (int i = 0; i < 8; ++i)
        value = (value << 8) | p[i];
    return value;
}

void AppendBE32(std::string& out, uint32_t value)
{
    out.push_back(static_cast<char>((value >> 24) & 0xFF));
    out.push_back(static_cast<char>((value >> 16) & 0xFF));
    out.push_back(static_cast<char>((value >> 8) & 0xFF));
    out.push_back(static_cast<char>(value & 0xFF));
}

void AppendBE64(std::string& out, uint64_t value)
{
    for (int i = 7; i >= 0; --i)
        out.push_back(static_cast<char>((value >> (i * 8)) & 0xFF));
}

bool TokenMatches(const char* received, const std::string& expected)
{
    if (expected.size() != kTokenLength)
        return false;
    unsigned char diff = 0;
    for (size_t i = 0; i < kTokenLength; ++i)
        diff |= static_cast<unsigned char>(received[i]) ^ static_cast<unsigned char>(expected[i]);
    return diff == 0;
}

void HandleClient(int fd, const std::string& expectedToken)
{
    timeval timeout{5, 0};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));

    unsigned char header[kTokenLength + 4 + 4 + 8 + 4]{};
    if (!ReadExact(fd, header, sizeof(header)))
        return;
    if (!TokenMatches(reinterpret_cast<const char*>(header), expectedToken))
    {
        LOGF("Control", "Rejected control connection with a bad token");
        return;
    }

    const unsigned char* p = header + kTokenLength;
    const uint32_t magic = ReadBE32(p);
    p += 4;
    const uint32_t command = ReadBE32(p);
    p += 4;
    const uint64_t requestId = ReadBE64(p);
    p += 8;
    const uint32_t scriptLength = ReadBE32(p);

    uint32_t status = 1;
    std::string message;
    if (magic != kRequestMagic)
    {
        message = "Invalid request magic";
    }
    else if (command == kCommandExecute)
    {
        if (scriptLength == 0 || scriptLength > kMaxScriptBytes)
        {
            message = "Invalid script size";
        }
        else
        {
            std::string script(scriptLength, '\0');
            if (!ReadExact(fd, script.data(), script.size()))
                return;
            // no key system, no linkvertise timer. just a local socket and an execute button.
            task_scheduler::RequestExecution(std::move(script));
            status = 0;
            message = "Scheduled";
        }
    }
    else if (command == kCommandPing)
    {
        status = 0;
        message = "pong";
    }
    else if (command == kCommandExecuteTracked)
    {
        if (scriptLength == 0 || scriptLength > kMaxScriptBytes)
        {
            message = "Invalid script size";
        }
        else
        {
            std::string script(scriptLength, '\0');
            if (!ReadExact(fd, script.data(), script.size()))
                return;
            struct TrackedState
            {
                std::mutex mutex;
                std::condition_variable cv;
                bool done = false;
                Execution::Result result;
            };
            auto state = std::make_shared<TrackedState>();
            task_scheduler::RequestExecutionTracked(
                std::move(script),
                [state](const Execution::Result& result)
                {
                    std::lock_guard<std::mutex> lock(state->mutex);
                    state->result = result;
                    state->done = true;
                    state->cv.notify_all();
                });
            std::unique_lock<std::mutex> lock(state->mutex);
            if (!state->cv.wait_for(lock, std::chrono::seconds(8), [&state] { return state->done; }))
            {
                status = 1;
                message = "Timed out waiting for execution result";
            }
            else if (state->result.ok())
            {
                status = 0;
                message = "Executed";
            }
            else
            {
                status = 1;
                message = state->result.error.empty() ? "Execution failed" : state->result.error;
            }
        }
    }
    else
    {
        message = "Unsupported command";
    }

    if (message.size() > kMaxMessageBytes)
        message.resize(kMaxMessageBytes);

    std::string response;
    response.reserve(4 + 8 + 4 + 4 + message.size());
    AppendBE32(response, kResponseMagic);
    AppendBE64(response, requestId);
    AppendBE32(response, status);
    AppendBE32(response, static_cast<uint32_t>(message.size()));
    response.append(message);
    SendExact(fd, response.data(), response.size());
}

void ServerThread(int listenFd, std::string token)
{
    for (;;)
    {
        const int client = ::accept(listenFd, nullptr, nullptr);
        if (client < 0)
        {
            if (errno == EINTR)
                continue;
            break;
        }
        ::fcntl(client, F_SETFD, FD_CLOEXEC);
        HandleClient(client, token);
        ::close(client);
    }
    ::close(listenFd);
}
} // namespace

void Initialize()
{
    std::lock_guard<std::mutex> lock(g_state.mutex);
    if (g_state.port != 0)
        return;

    const int listenFd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (listenFd < 0)
    {
        LOGF("Control", "socket() failed: %d", errno);
        return;
    }

    int yes = 1;
    ::setsockopt(listenFd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(0);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::bind(listenFd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
        ::listen(listenFd, 8) != 0)
    {
        LOGF("Control", "listen setup failed: %d", errno);
        ::close(listenFd);
        return;
    }

    socklen_t len = sizeof(addr);
    if (::getsockname(listenFd, reinterpret_cast<sockaddr*>(&addr), &len) != 0)
    {
        ::close(listenFd);
        return;
    }

    g_state.token = GenerateToken();
    g_state.port = ntohs(addr.sin_port);
    g_state.createdMs = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
            .count());
    WriteControlFileLocked();
    static bool cleanupRegistered = false;
    if (!cleanupRegistered)
    {
        cleanupRegistered = true;
        std::atexit([]()
        {
            const std::string& dir = ::kw::port::data_dir();
            const std::string& id = ::kw::port::instance_registry::CurrentInstanceId();
            ::kw::port::instance_registry::Remove(dir, id);
            ::unlink(::kw::port::instance_registry::UiSocketPath(dir, id).c_str());
        });
    }
    std::thread(ServerThread, listenFd, g_state.token).detach();
    std::thread(
        []()
        {
            for (;;)
            {
                std::this_thread::sleep_for(std::chrono::seconds(2));
                std::lock_guard<std::mutex> lock(g_state.mutex);
                if (g_state.port != 0)
                    WriteControlFileLocked();
            }
        })
        .detach();
    LOGF("Control", "Listening on 127.0.0.1:%u", g_state.port);
}

void UpdateSession(const std::string& username, uint64_t placeId, const std::string& jobId)
{
    std::lock_guard<std::mutex> lock(g_state.mutex);
    if (g_state.username == username && g_state.placeId == placeId && g_state.jobId == jobId)
        return;
    g_state.username = username;
    g_state.placeId = placeId;
    g_state.jobId = jobId;
    if (g_state.port != 0)
        WriteControlFileLocked();
}
} // namespace ControlServer
