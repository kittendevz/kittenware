#include "core/update/update_check.hpp"

#include "core/module_info.hpp"

#include <nlohmann/json.hpp>

#include <cpr/cpr.h>

#include <array>
#include <atomic>
#include <cctype>
#include <mutex>
#include <string>
#include <thread>

namespace UpdateCheck
{
namespace
{
constexpr const char* kApiUrl = "https://api.github.com/repos/kittendevz/kittenware/releases/latest";
constexpr const char* kDefaultReleasesUrl = "https://github.com/kittendevz/kittenware/releases/latest";

std::mutex g_mutex;
std::atomic<bool> g_checking{false};
bool g_available = false;
std::string g_status = "not checked yet";
std::string g_latestTag;
std::string g_releaseUrl = kDefaultReleasesUrl;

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
} // namespace

void CheckAsync()
{
    if (g_checking.exchange(true, std::memory_order_acq_rel))
        return;
    SetStatus("checking for updates...");
    std::thread(
        []()
        {
            bool available = false;
            std::string status = "update check failed";
            std::string latest;
            std::string url = kDefaultReleasesUrl;
            try
            {
                const cpr::Response response =
                    cpr::Get(cpr::Url{kApiUrl}, cpr::Header{{"User-Agent", "kittenware"},
                                                            {"Accept", "application/vnd.github+json"}},
                             cpr::Timeout{8000});
                if (response.status_code == 200)
                {
                    const nlohmann::json release = nlohmann::json::parse(response.text);
                    latest = release.value("tag_name", std::string{});
                    url = release.value("html_url", url);
                    if (latest.empty())
                    {
                        status = "no releases published yet";
                    }
                    else if (IsNewer(latest, ProductInfo::Version))
                    {
                        available = true;
                        status = "update available: " + latest;
                    }
                    else
                    {
                        status = "up to date";
                    }
                }
                else if (response.status_code == 404)
                {
                    status = "no releases published yet";
                }
                else
                {
                    status = "update check failed (HTTP " + std::to_string(response.status_code) + ")";
                }
            }
            catch (...)
            {
                status = "update check failed";
            }

            std::lock_guard<std::mutex> lock(g_mutex);
            g_available = available;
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
