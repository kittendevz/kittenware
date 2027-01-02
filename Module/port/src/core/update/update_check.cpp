#include "core/update/update_check.hpp"

#include "core/diagnostics/log.hpp"
#include "core/module_info.hpp"
#include "core/update/update_install.hpp"
#include "port/paths.hpp"

#include <nlohmann/json.hpp>

#include <curl/curl.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace UpdateCheck
{
namespace
{
namespace fs = std::filesystem;

constexpr const char* kApiUrl = "https://api.github.com/repos/kittendevz/kittenware/releases/latest";
constexpr const char* kDevReleaseUrl = "https://api.github.com/repos/kittendevz/kittenware/releases/tags/dev";
constexpr const char* kDefaultReleasesUrl = "https://github.com/kittendevz/kittenware/releases/latest";
constexpr const char* kAssetPrefix = "https://github.com/kittendevz/kittenware/releases/download/";
constexpr const char* kTarballSuffix = "-linux-x86_64.tar.gz";

std::mutex g_mutex;
std::atomic<bool> g_checking{false};
std::atomic<bool> g_installing{false};
bool g_available = false;
bool g_can_install = false;
bool g_restart_required = false;
bool g_install_failed = false;
std::string g_status = "not checked yet";
std::string g_latestTag;
std::string g_releaseUrl = kDefaultReleasesUrl;
std::string g_tarballName;
std::string g_tarballUrl;
std::string g_checksumUrl;

std::once_flag g_curlOnce;
void EnsureCurl()
{
    std::call_once(g_curlOnce, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
}

std::array<int, 3> ParseVersion(const std::string& text)
{
    std::array<int, 3> parts{0, 0, 0};
    size_t i = 0;
    while (i < text.size() && !std::isdigit(static_cast<unsigned char>(text[i])))
        ++i;
    for (int part = 0; part < 3 && i < text.size(); ++part)
    {
        int value = 0;
        bool found = false;
        while (i < text.size() && std::isdigit(static_cast<unsigned char>(text[i])))
        {
            found = true;
            value = value * 10 + (text[i] - '0');
            ++i;
        }
        parts[part] = found ? value : 0;
        if (i < text.size() && text[i] == '.')
            ++i;
        else
            break;
    }
    return parts;
}

bool IsNewer(const std::string& remote, const std::string& local)
{
    const auto a = ParseVersion(remote);
    const auto b = ParseVersion(local);
    return a > b;
}

void SetStatus(const std::string& status)
{
    std::lock_guard<std::mutex> lock(g_mutex);
    g_status = status;
}

std::string LowerCopy(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

struct TextWriter
{
    std::string* output = nullptr;
    size_t limit = 0;
    bool overflow = false;
};

size_t WriteText(char* ptr, size_t size, size_t nmemb, void* userdata)
{
    auto* writer = static_cast<TextWriter*>(userdata);
    const size_t bytes = size * nmemb;
    if (!writer || !writer->output || writer->output->size() + bytes > writer->limit)
    {
        if (writer)
            writer->overflow = true;
        return 0;
    }
    writer->output->append(ptr, bytes);
    return bytes;
}

bool HttpGetText(const std::string& url, std::string& out, size_t limit, long timeoutSeconds, std::string& error)
{
    EnsureCurl();
    CURL* curl = curl_easy_init();
    if (!curl)
    {
        error = "could not initialize HTTP client";
        return false;
    }
    TextWriter writer{&out, limit, false};
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeoutSeconds);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "kittenware");
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteText);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &writer);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);

    const CURLcode result = curl_easy_perform(curl);
    long code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(curl);
    if (result != CURLE_OK)
    {
        error = writer.overflow ? "response too large" : curl_easy_strerror(result);
        return false;
    }
    if (code != 200)
    {
        error = "HTTP " + std::to_string(code);
        return false;
    }
    return true;
}

struct ProgressState
{
    int lastPercent = -1;
};

int WriteFile(char* ptr, size_t size, size_t nmemb, void* userdata)
{
    FILE* file = static_cast<FILE*>(userdata);
    if (!file)
        return 0;
    return static_cast<int>(std::fwrite(ptr, 1, size * nmemb, file));
}

int ProgressCallback(void* userdata, curl_off_t dltotal, curl_off_t dlnow, curl_off_t, curl_off_t)
{
    auto* state = static_cast<ProgressState*>(userdata);
    if (!state || dltotal <= 0 || dlnow < 0)
        return 0;
    const int percent = static_cast<int>(std::min<curl_off_t>(100, (dlnow * 100) / dltotal));
    if (percent != state->lastPercent)
    {
        state->lastPercent = percent;
        SetStatus("downloading update... " + std::to_string(percent) + "%");
    }
    return 0;
}

bool DownloadFile(const std::string& url, const std::string& destination, long timeoutSeconds, std::string& error)
{
    EnsureCurl();
    CURL* curl = curl_easy_init();
    if (!curl)
    {
        error = "could not initialize HTTP client";
        return false;
    }
    FILE* file = std::fopen(destination.c_str(), "wb");
    if (!file)
    {
        curl_easy_cleanup(curl);
        error = "could not create download file: " + std::string(std::strerror(errno));
        return false;
    }
    ProgressState progress;
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeoutSeconds);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "kittenware");
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteFile);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, file);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, ProgressCallback);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &progress);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);

    const CURLcode result = curl_easy_perform(curl);
    long code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(curl);
    const bool closeOk = std::fclose(file) == 0;
    if (result != CURLE_OK)
    {
        error = std::string("download failed: ") + curl_easy_strerror(result);
        if (result == CURLE_HTTP_RETURNED_ERROR && code != 0)
            error += " (HTTP " + std::to_string(code) + ")";
        return false;
    }
    if (!closeOk)
    {
        error = "could not finish writing update archive";
        return false;
    }
    return true;
}

bool ValidAssetUrl(const std::string& url)
{
    return url.rfind(kAssetPrefix, 0) == 0;
}

bool ParseChecksum(const std::string& checksums, const std::string& filename, std::string& expected, std::string& error)
{
    std::istringstream stream(checksums);
    std::string line;
    while (std::getline(stream, line))
    {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        std::istringstream fields(line);
        std::string hash;
        std::string name;
        if (!(fields >> hash >> name))
            continue;
        if (!name.empty() && name.front() == '*')
            name.erase(name.begin());
        if (name == filename)
        {
            expected = LowerCopy(hash);
            if (expected.size() != 64 ||
                !std::all_of(expected.begin(), expected.end(),
                             [](unsigned char c) { return std::isxdigit(c) != 0; }))
            {
                error = "release checksum entry is invalid";
                return false;
            }
            return true;
        }
    }
    error = "release checksum does not include " + filename;
    return false;
}

struct ReleaseTarget
{
    std::string channel;
    std::string tag;
    std::string tarballName;
    std::string tarballUrl;
    std::string checksumUrl;
};

bool FetchReleaseTarget(const std::string& channel, ReleaseTarget& target, std::string& error)
{
    const bool dev = channel == "dev";
    std::string responseText;
    if (!HttpGetText(dev ? kDevReleaseUrl : kApiUrl, responseText, 1024 * 1024, 12, error))
    {
        if (dev && error == "HTTP 404")
            error = "no dev build published yet";
        return false;
    }
    try
    {
        const nlohmann::json release = nlohmann::json::parse(responseText);
        ReleaseTarget parsed;
        parsed.channel = channel;
        parsed.tag = release.value("tag_name", std::string{});
        if (parsed.tag.empty())
        {
            error = "release has no tag";
            return false;
        }
        if (release.contains("assets") && release["assets"].is_array())
        {
            for (const auto& asset : release["assets"])
            {
                if (!asset.is_object())
                    continue;
                const std::string name = asset.value("name", std::string{});
                const std::string assetUrl = asset.value("browser_download_url", std::string{});
                if (!ValidAssetUrl(assetUrl))
                    continue;
                if (name == "SHA256SUMS.txt")
                {
                    parsed.checksumUrl = assetUrl;
                    continue;
                }
                if (name.rfind("kittenware-", 0) != 0 ||
                    name.size() <= std::strlen(kTarballSuffix) ||
                    name.compare(name.size() - std::strlen(kTarballSuffix),
                                 std::strlen(kTarballSuffix), kTarballSuffix) != 0)
                    continue;
                if (dev)
                {
                    if (name.rfind("kittenware-dev-", 0) == 0)
                    {
                        parsed.tarballName = name;
                        parsed.tarballUrl = assetUrl;
                    }
                }
                else if (parsed.tarballName.empty())
                {
                    parsed.tarballName = name;
                    parsed.tarballUrl = assetUrl;
                }
            }
        }
        target = std::move(parsed);
        return true;
    }
    catch (const std::exception& e)
    {
        error = std::string("could not parse release metadata: ") + e.what();
        return false;
    }
}

std::string FindInstallDir(std::string& error)
{
    if (const char* overrideDir = std::getenv("KITTENWARE_INSTALL_DIR"); overrideDir && *overrideDir)
        return overrideDir;
    std::ifstream maps("/proc/self/maps");
    std::string line;
    while (std::getline(maps, line))
    {
        const size_t pos = line.find(" /");
        if (pos == std::string::npos)
            continue;
        const std::string path = line.substr(pos + 1);
        if (path.size() < std::strlen("/libroblox_module.so") ||
            path.compare(path.size() - std::strlen("/libroblox_module.so"),
                         std::strlen("/libroblox_module.so"), "/libroblox_module.so") != 0)
            continue;
        const std::string dir = fs::path(path).parent_path().string();
        if (!dir.empty() && ::access(dir.c_str(), W_OK) == 0)
            return dir;
    }
    std::vector<std::string> candidates = {"/var/data/sober"};
    if (const char* home = std::getenv("HOME"); home && *home)
        candidates.push_back(std::string(home) + "/.var/app/org.vinegarhq.Sober/data/sober");
    for (const auto& dir : candidates)
    {
        std::error_code ec;
        if (fs::is_directory(dir, ec) && !ec && ::access(dir.c_str(), W_OK) == 0)
            return dir;
    }
    error = "could not locate a writable kittenware install directory";
    return {};
}

void InstallWorker(ReleaseTarget target)
{
    std::string workDir;
    bool success = false;
    std::string failure;

    auto cleanup = [&]()
    {
        if (!workDir.empty())
        {
            std::error_code ec;
            fs::remove_all(workDir, ec);
        }
    };

    try
    {
        if (target.tarballUrl.empty())
        {
            SetStatus(target.channel == "dev" ? "finding dev build..." : "finding main build...");
            std::string error;
            if (!FetchReleaseTarget(target.channel.empty() ? "main" : target.channel, target, error))
                throw std::runtime_error(error);
        }
        if (target.tag.empty())
            target.tag = target.channel == "dev" ? "dev build" : "main build";
        if (target.tarballUrl.empty() || target.checksumUrl.empty())
            throw std::runtime_error(target.channel == "dev" ? "dev release has no downloadable build"
                                                             : "release has no downloadable build");

        const fs::path updatesRoot = fs::path(kw::port::data_dir()) / "updates";
        std::error_code ec;
        fs::create_directories(updatesRoot, ec);
        if (ec)
            throw std::runtime_error("could not create updates directory: " + ec.message());
        ::chmod(updatesRoot.c_str(), 0700);

        std::string checksums;
        SetStatus("checking update checksums...");
        std::string error;
        if (!HttpGetText(target.checksumUrl, checksums, 1024 * 1024, 30, error))
            throw std::runtime_error("could not fetch checksums: " + error);
        std::string expectedHash;
        if (!ParseChecksum(checksums, target.tarballName, expectedHash, error))
            throw std::runtime_error(error);

        std::string workTemplate = (updatesRoot / "update-XXXXXX").string();
        std::vector<char> workPath(workTemplate.begin(), workTemplate.end());
        workPath.push_back('\0');
        if (!::mkdtemp(workPath.data()))
            throw std::runtime_error("could not create update working directory: " + std::string(std::strerror(errno)));
        ::chmod(workPath.data(), 0700);
        workDir = workPath.data();
        const std::string archivePath = (fs::path(workDir) / "update.tar.gz").string();

        SetStatus("downloading update...");
        if (!DownloadFile(target.tarballUrl, archivePath, 300, error))
            throw std::runtime_error(error);

        SetStatus("verifying update...");
        std::string actualHash;
        if (!UpdateInstall::Sha256File(archivePath, actualHash, error))
            throw std::runtime_error(error);
        if (LowerCopy(actualHash) != expectedHash)
            throw std::runtime_error("downloaded update failed SHA-256 verification");

        std::string stageTemplate = (fs::path(workDir) / "stage-XXXXXX").string();
        std::vector<char> stagePath(stageTemplate.begin(), stageTemplate.end());
        stagePath.push_back('\0');
        if (!::mkdtemp(stagePath.data()))
            throw std::runtime_error("could not create extraction directory: " + std::string(std::strerror(errno)));
        ::chmod(stagePath.data(), 0700);

        SetStatus("installing update...");
        std::vector<std::string> extracted;
        if (!UpdateInstall::ExtractArchive(archivePath, stagePath.data(), extracted, error))
            throw std::runtime_error(error);
        const auto hasFile = [&](const std::string& name)
        {
            return std::find(extracted.begin(), extracted.end(), name) != extracted.end();
        };
        if (!hasFile("libroblox_module.so") || !hasFile("kittenware-ui"))
            throw std::runtime_error("update archive is missing required runtime files");

        const std::string installDir = FindInstallDir(error);
        if (installDir.empty())
            throw std::runtime_error(error);
        if (!UpdateInstall::InstallFiles(stagePath.data(), installDir, extracted, error))
            throw std::runtime_error(error);

        success = true;
    }
    catch (const std::exception& e)
    {
        failure = e.what();
    }

    cleanup();

    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (success)
        {
            g_available = false;
            g_can_install = false;
            g_restart_required = true;
            g_install_failed = false;
            if (target.channel == "dev")
                g_status = "installed dev build; restart Sober to use it";
            else if (target.channel == "main")
                g_status = "installed main build " + target.tag + "; restart Sober to use it";
            else
                g_status = "updated to " + target.tag + "; restart Sober to use it";
            LOGF("Update", "installed update %s", target.tag.c_str());
        }
        else
        {
            g_install_failed = true;
            g_status = "update failed: " + (failure.empty() ? std::string("unknown error") : failure);
            LOG_ERROR("Update", "update failed: %s", failure.c_str());
        }
    }
    g_installing.store(false, std::memory_order_release);
}
} // namespace

void CheckAsync()
{
    if (g_checking.exchange(true, std::memory_order_acq_rel))
        return;
    EnsureCurl();
    SetStatus("checking for updates...");
    std::thread(
        []()
        {
            bool available = false;
            bool canInstall = false;
            std::string status = "update check failed";
            std::string latest;
            std::string url = kDefaultReleasesUrl;
            ReleaseTarget target;
            bool targetValid = false;
            try
            {
                std::string error;
                if (FetchReleaseTarget("main", target, error))
                {
                    latest = target.tag;
                    url = "https://github.com/kittendevz/kittenware/releases/tag/" + latest;
                    if (latest.empty())
                    {
                        status = "no releases published yet";
                    }
                    else if (IsNewer(latest, ProductInfo::Version))
                    {
                        available = true;
                        canInstall = !target.tarballUrl.empty() && !target.checksumUrl.empty();
                        targetValid = canInstall;
                        status = "update available: " + latest;
                    }
                    else
                    {
                        status = "up to date";
                    }
                }
                else if (error.rfind("HTTP 404", 0) == 0)
                {
                    status = "no releases published yet";
                }
                else
                {
                    status = "update check failed (" + error + ")";
                }
            }
            catch (...)
            {
                status = "update check failed";
            }

            std::lock_guard<std::mutex> lock(g_mutex);
            g_available = available;
            g_can_install = canInstall;
            g_install_failed = false;
            if (targetValid)
            {
                g_tarballName = target.tarballName;
                g_tarballUrl = target.tarballUrl;
                g_checksumUrl = target.checksumUrl;
            }
            else
            {
                g_tarballName.clear();
                g_tarballUrl.clear();
                g_checksumUrl.clear();
            }
            g_status = status;
            g_latestTag = latest;
            g_releaseUrl = url;
            g_checking.store(false, std::memory_order_release);
        })
        .detach();
}

bool IsChecking()
{
    return g_checking.load(std::memory_order_acquire);
}

bool UpdateAvailable()
{
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_available;
}

bool InstallAvailable()
{
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_available && g_can_install;
}

bool IsInstalling()
{
    return g_installing.load(std::memory_order_acquire);
}

bool RestartRequired()
{
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_restart_required;
}

bool InstallFailed()
{
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_install_failed;
}

void InstallAsync()
{
    if (g_installing.exchange(true, std::memory_order_acq_rel))
        return;
    EnsureCurl();
    ReleaseTarget target;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        if (!g_available || !g_can_install)
        {
            g_status = "update install is not available";
            g_installing.store(false, std::memory_order_release);
            return;
        }
        target.channel = "main";
        target.tag = g_latestTag;
        target.tarballName = g_tarballName;
        target.tarballUrl = g_tarballUrl;
        target.checksumUrl = g_checksumUrl;
        g_install_failed = false;
    }
    SetStatus("starting update...");
    std::thread(InstallWorker, std::move(target)).detach();
}

void SwitchChannelAsync(const std::string& channel)
{
    if (channel != "main" && channel != "dev")
        return;
    if (g_installing.exchange(true, std::memory_order_acq_rel))
        return;
    EnsureCurl();
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_install_failed = false;
    }
    SetStatus(channel == "dev" ? "switching to dev build..." : "switching to main build...");
    ReleaseTarget target;
    target.channel = channel;
    std::thread(InstallWorker, std::move(target)).detach();
}

std::string CurrentChannel()
{
    const std::string version = ProductInfo::Version;
    if (version.find("[dev]") != std::string::npos)
        return "dev";
    if (version.find("[main]") != std::string::npos)
        return "main";
    return "unknown";
}

std::string StatusText()
{
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_status;
}

std::string LatestTag()
{
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_latestTag;
}

std::string ReleasesUrl()
{
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_releaseUrl;
}
} // namespace UpdateCheck
