#include "port/instance_registry.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>

namespace kw::port::instance_registry
{
namespace
{
namespace fs = std::filesystem;

std::string ReadEnv(const char* name)
{
    const char* value = std::getenv(name);
    return value ? std::string(value) : std::string();
}

bool ParseU64(const nlohmann::json& j, const char* key, uint64_t& out)
{
    if (!j.contains(key))
        return false;
    const auto& value = j[key];
    if (value.is_number_unsigned())
    {
        out = value.get<uint64_t>();
        return true;
    }
    if (value.is_number_integer())
    {
        const int64_t n = value.get<int64_t>();
        out = n >= 0 ? static_cast<uint64_t>(n) : 0;
        return n >= 0;
    }
    if (value.is_string())
    {
        const std::string text = value.get<std::string>();
        char* end = nullptr;
        errno = 0;
        const unsigned long long parsed = std::strtoull(text.c_str(), &end, 10);
        if (errno == 0 && end && *end == '\0')
        {
            out = static_cast<uint64_t>(parsed);
            return true;
        }
    }
    return false;
}
std::string SharedRuntimeBase(bool create)
{
    if (const char* explicitDir = std::getenv("KITTENWARE_INSTANCE_DIR"); explicitDir && *explicitDir)
        return std::string(explicitDir);
    if (const char* dataOverride = std::getenv("KITTENWARE_DATA_DIR"); dataOverride && *dataOverride)
        return {};
    const char* runtime = std::getenv("XDG_RUNTIME_DIR");
    if (!runtime || !*runtime)
        return {};
    const fs::path base = fs::path(runtime) / "app" / "org.vinegarhq.Sober" / "kittenware";
    if (create)
    {
        std::error_code ec;
        fs::create_directories(base, ec);
        if (ec)
            return {};
        ::chmod(base.c_str(), 0700);
    }
    else
    {
        std::error_code ec;
        if (!fs::is_directory(base, ec) || ec)
            return {};
    }
    if (::access(base.c_str(), W_OK) != 0)
        return {};
    return base.string();
}

} // namespace

bool ValidId(const std::string& id)
{
    if (id.empty() || id.size() > 48)
        return false;
    for (unsigned char c : id)
    {
        if (!std::isalnum(c) && c != '-' && c != '_')
            return false;
    }
    return true;
}

std::string GenerateId()
{
    static std::atomic<uint32_t> counter{0};
    uint64_t randomPart = 0;
    const int fd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd >= 0)
    {
        uint8_t bytes[6]{};
        const ssize_t n = ::read(fd, bytes, sizeof(bytes));
        ::close(fd);
        if (n == static_cast<ssize_t>(sizeof(bytes)))
        {
            for (uint8_t b : bytes)
                randomPart = (randomPart << 8) | b;
        }
    }
    if (randomPart == 0)
    {
        const uint64_t now = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
                .count());
        randomPart = now ^ (static_cast<uint64_t>(::getpid()) << 32) ^ counter.fetch_add(1);
    }
    char buffer[32]{};
    std::snprintf(buffer, sizeof(buffer), "%012llx", static_cast<unsigned long long>(randomPart & 0xFFFFFFFFFFFFull));
    return buffer;
}

const std::string& CurrentInstanceId()
{
    static const std::string id = []()
    {
        const std::string env = ReadEnv("KITTENWARE_INSTANCE_ID");
        if (ValidId(env))
            return env;
        return GenerateId();
    }();
    return id;
}

std::string UiSocketPath(const std::string& dataDir, const std::string& id)
{
    const std::string runtimeBase = SharedRuntimeBase(true);
    if (!runtimeBase.empty())
        return runtimeBase + "/ui-" + id + ".sock";
    return dataDir + "/ui-" + id + ".sock";
}

std::filesystem::path InstancesDir(const std::string& dataDir)
{
    const std::string runtimeBase = SharedRuntimeBase(true);
    if (!runtimeBase.empty())
        return fs::path(runtimeBase) / "instances";
    return fs::path(dataDir) / "instances";
}

std::filesystem::path RecordPath(const std::string& dataDir, const std::string& id)
{
    return InstancesDir(dataDir) / (id + ".json");
}

uint64_t NowMs()
{
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch())
            .count());
}

bool Write(const std::string& dataDir, const Instance& instance)
{
    if (!ValidId(instance.id))
        return false;
    const fs::path dir = InstancesDir(dataDir);
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec)
        return false;
    ::chmod(dir.c_str(), 0700);

    nlohmann::json j;
    j["id"] = instance.id;
    j["ui_socket"] = instance.uiSocket;
    j["token"] = instance.token;
    j["version"] = instance.version;
    j["username"] = instance.username;
    j["job_id"] = instance.jobId;
    j["profile_id"] = instance.profileId;
    j["profile_home"] = instance.profileHome;
    j["pid"] = instance.pid;
    j["host_pid"] = instance.hostPid;
    j["port"] = instance.port;
    j["place_id"] = std::to_string(instance.placeId);
    j["created_ms"] = std::to_string(instance.createdMs);
    j["last_seen_ms"] = std::to_string(instance.lastSeenMs);
    const std::string dumped = j.dump(2);

    static std::atomic<uint64_t> sequence{0};
    const fs::path tempPath = dir / (instance.id + ".json.tmp." + std::to_string(::getpid()) + "." +
                                     std::to_string(sequence.fetch_add(1, std::memory_order_relaxed)));
    const int fd = ::open(tempPath.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0)
        return false;
    size_t offset = 0;
    while (offset < dumped.size())
    {
        const ssize_t wrote = ::write(fd, dumped.data() + offset, dumped.size() - offset);
        if (wrote <= 0)
        {
            ::close(fd);
            ::unlink(tempPath.c_str());
            return false;
        }
        offset += static_cast<size_t>(wrote);
    }
    ::fchmod(fd, 0600);
    ::close(fd);
    const fs::path target = RecordPath(dataDir, instance.id);
    if (::rename(tempPath.c_str(), target.c_str()) != 0)
    {
        ::unlink(tempPath.c_str());
        return false;
    }
    return true;
}

bool ReadFile(const std::filesystem::path& path, Instance& out)
{
    struct stat st{};
    if (::lstat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode))
        return false;
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
        return false;
    std::string content;
    char buffer[4096];
    for (;;)
    {
        const ssize_t n = ::read(fd, buffer, sizeof(buffer));
        if (n > 0)
        {
            content.append(buffer, static_cast<size_t>(n));
            if (content.size() > 256 * 1024)
                break;
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        break;
    }
    ::close(fd);
    try
    {
        const nlohmann::json j = nlohmann::json::parse(content);
        if (!j.is_object())
            return false;
        Instance instance;
        instance.id = j.value("id", std::string{});
        if (!ValidId(instance.id))
            return false;
        instance.uiSocket = j.value("ui_socket", std::string{});
        instance.token = j.value("token", std::string{});
        instance.version = j.value("version", std::string{});
        instance.username = j.value("username", std::string{});
        instance.jobId = j.value("job_id", std::string{});
        instance.profileId = j.value("profile_id", std::string{});
        instance.profileHome = j.value("profile_home", std::string{});
        uint64_t pid = 0, hostPid = 0, port = 0;
        ParseU64(j, "pid", pid);
        ParseU64(j, "host_pid", hostPid);
        ParseU64(j, "port", port);
        ParseU64(j, "place_id", instance.placeId);
        ParseU64(j, "created_ms", instance.createdMs);
        ParseU64(j, "last_seen_ms", instance.lastSeenMs);
        instance.pid = static_cast<uint32_t>(std::min<uint64_t>(pid, 0xFFFFFFFFull));
        instance.hostPid = static_cast<uint32_t>(std::min<uint64_t>(hostPid, 0xFFFFFFFFull));
        instance.port = static_cast<uint16_t>(std::min<uint64_t>(port, 0xFFFFull));
        out = std::move(instance);
        return true;
    }
    catch (...)
    {
        return false;
    }
}

std::vector<Instance> List(const std::string& dataDir, uint64_t maxAgeMs)
{
    std::vector<Instance> instances;
    std::error_code ec;
    const fs::path dir = InstancesDir(dataDir);
    if (!fs::is_directory(dir, ec) || ec)
        return instances;
    const uint64_t now = NowMs();
    for (const auto& entry : fs::directory_iterator(dir, ec))
    {
        if (ec)
            break;
        const fs::path path = entry.path();
        if (path.extension() != ".json")
            continue;
        Instance instance;
        if (!ReadFile(path, instance))
            continue;
        if (path.filename().string() != instance.id + ".json")
            continue;
        if (maxAgeMs > 0 && (instance.lastSeenMs == 0 || instance.lastSeenMs + maxAgeMs < now))
            continue;
        instances.push_back(std::move(instance));
    }
    std::sort(instances.begin(), instances.end(),
              [](const Instance& a, const Instance& b)
              {
                  if (a.createdMs != b.createdMs)
                      return a.createdMs > b.createdMs;
                  return a.id < b.id;
              });
    return instances;
}

void Remove(const std::string& dataDir, const std::string& id)
{
    if (!ValidId(id))
        return;
    std::error_code ec;
    fs::remove(RecordPath(dataDir, id), ec);
}

std::string DisplayLabel(const Instance& instance)
{
    std::string label;
    if (!instance.username.empty())
        label = instance.username;
    else if (instance.placeId != 0)
        label = "Place " + std::to_string(instance.placeId);
    else
        label = "Instance " + instance.id.substr(0, std::min<size_t>(6, instance.id.size()));
    if (!instance.username.empty() && instance.placeId != 0)
        label += " - Place " + std::to_string(instance.placeId);
    const uint32_t displayPid = instance.hostPid != 0 ? instance.hostPid : instance.pid;
    if (displayPid != 0)
        label += " - PID " + std::to_string(displayPid);
    return label;
}
} // namespace kw::port::instance_registry
