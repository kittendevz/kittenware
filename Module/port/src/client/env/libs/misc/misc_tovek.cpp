#include "client/env/libs/misc/misc.hpp"

#include "port/paths.hpp"
#include "port/spawn.hpp"

#include <windows.h>
#include <win_file.h>

#include <cpr/cpr.h>

#include <dlfcn.h>
#include <unistd.h>

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace Miscellaneous
{
namespace Tovek
{
static std::mutex LaunchMutex;

static pid_t ServerPid = 0;

static std::wstring Widen(const std::string& s)
{
    std::wstring w(s.size() + 1, L'\0');
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), w.data(),
                                      static_cast<int>(w.size()));
    w.resize(n > 0 ? static_cast<size_t>(n) : 0);
    return w;
}

static std::wstring ModuleDirectory()
{
    Dl_info info{};
    if (!::dladdr(reinterpret_cast<void*>(&ModuleDirectory), &info) || !info.dli_fname || info.dli_fname[0] != '/')
        return {};
    std::string full = info.dli_fname;
    const size_t slash = full.find_last_of('/');
    if (slash == std::string::npos)
        return {};
    return Widen(full.substr(0, slash));
}

std::wstring DecompilerPath()
{

    static std::wstring cached;
    static std::mutex cacheMutex;

    std::lock_guard<std::mutex> lock(cacheMutex);
    if (!cached.empty())
        return cached;

    std::vector<std::wstring> directories;
    const std::wstring moduleDirectory = ModuleDirectory();
    if (!moduleDirectory.empty())
        directories.push_back(moduleDirectory);
    const std::wstring data = Widen(::kw::port::data_dir());
    directories.push_back(data);
    directories.push_back(data + L"/workspace");

    for (const std::wstring& directory : directories)
    {
        const std::wstring candidate = directory + L"/" + kExeName;
        const std::string narrow = kw_wide_to_posix(candidate.c_str());
        if (::access(narrow.c_str(), X_OK) == 0)
        {
            cached = candidate;
            return cached;
        }
    }
    return {};
}

static bool ServerAlive()
{
    if (ServerPid > 0 && ::kw::port::child_alive(ServerPid))
        return true;
    ServerPid = 0;
    return false;
}

void GuardExistingServers()
{

}

bool LaunchServer(std::wstring& error)
{
    const std::lock_guard<std::mutex> lock(LaunchMutex);
    const std::wstring path = DecompilerPath();
    if (path.empty())
    {
        error = std::wstring(kExeName) + L" not found (module dir or kittenware data dir), or not executable";
        return false;
    }
    if (ServerAlive())
        return true;
    std::string why;
    const pid_t pid = ::kw::port::spawn_bound(kw_wide_to_posix(path.c_str()), {}, why);
    if (pid <= 0)
    {
        error = L"spawn failed: " + Widen(why);
        return false;
    }
    ServerPid = pid;
    return true;
}

static int RetryAfterSeconds(const cpr::Header& header, int fallback)
{
    const auto it = header.find("Retry-After");
    if (it == header.end())
        return fallback;
    char* end = nullptr;
    const long value = std::strtol(it->second.c_str(), &end, 10);
    if (end == it->second.c_str() || value <= 0)
        return fallback;
    return static_cast<int>(value > 30 ? 30 : value);
}

static std::string Send(const std::string& payload, const std::string& scriptName, unsigned encodeKey, int& status,
                        const std::unordered_map<std::string, std::string>& extraHeaders)
{
    status = 0;
    const std::wstring path = DecompilerPath();
    if (path.empty())
    {
        status = -1;
        return std::string(ProductInfo::DecompilerFileName) + " not found in the module or kittenware data directory";
    }

    cpr::Header header{
        {"Content-Type", "application/octet-stream"},
        {"X-Encode-Key", std::to_string(encodeKey)},
    };
    if (!scriptName.empty())
        header["X-Script-Name"] = scriptName;
    for (const auto& [name, value] : extraHeaders)
        header[name] = value;

    GuardExistingServers();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(kDeadlineSeconds);
    while (true)
    {
        cpr::Response response =
            cpr::Post(cpr::Url{kRawUrl}, header, cpr::Body{payload}, cpr::Timeout{kRequestTimeoutMs});


        if (response.status_code == 0)
        {
            std::wstring error;
            if (!LaunchServer(error))
            {
                status = -1;
                return std::string(ProductInfo::DecompilerFileName) + " failed to start";
            }
            if (std::chrono::steady_clock::now() >= deadline)
            {
                status = 0;
                return "-- local decompiler (127.0.0.1:3000) did not answer in time";
            }
            Sleep(30);
            continue;
        }
        if (response.status_code == 503)
        {
            if (std::chrono::steady_clock::now() >= deadline)
            {
                status = 503;
                return response.text;
            }
            Sleep(static_cast<DWORD>(RetryAfterSeconds(response.header, 1)) * 1000);
            continue;
        }
        status = response.status_code;
        return response.text;
    }
}

// decompile() without a weekly subscription. paid executors hate this one trick.
std::string Request(const std::string& bytecode, const std::string& scriptName, int& status,
                    const std::unordered_map<std::string, std::string>& extraHeaders)
{
    status = 0;
    if (bytecode.empty())
    {
        status = -1;
        return "empty bytecode";
    }
    std::string result;
    int finalStatus = 0;
    bool done = false;


    std::string shapeError;
    int shapeErrorStatus = 0;
    auto tryVariant = [&](const std::string& payload, unsigned encodeKey)
    {
        if (done)
            return;
        int attemptStatus = 0;
        std::string body = Send(payload, scriptName, encodeKey, attemptStatus, extraHeaders);
        if (attemptStatus == 200)
        {
            done = true;
            finalStatus = 200;
            result = std::move(body);
            return;
        }


        if (attemptStatus == 400 && body.find("deserialize") != std::string::npos)
        {
            if (shapeError.empty())
            {
                shapeError = std::move(body);
                shapeErrorStatus = attemptStatus;
            }
            return;
        }

        done = true;
        finalStatus = attemptStatus;
        result = std::move(body);
    };

    tryVariant(bytecode, kEncodeKey);
    tryVariant(bytecode, 1);




    if (!done && !shapeError.empty())
    {
        const unsigned char original = static_cast<unsigned char>(bytecode[0]);
        for (const unsigned encodeKey : {kEncodeKey, 1u})
        {
            for (unsigned char version = kMinVersion; version <= kMaxVersion; ++version)
            {
                if (version == original)
                    continue;
                std::string fixed = bytecode;
                fixed[0] = static_cast<char>(version);
                tryVariant(fixed, encodeKey);
                if (done)
                    break;
            }
            if (done)
                break;
        }
    }
    if (!done)
    {
        finalStatus = shapeErrorStatus;
        result = shapeError;
    }
    status = finalStatus;
    return result;
}
}
} // namespace Miscellaneous
