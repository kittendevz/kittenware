#include "port/instance_registry.hpp"
#include "port/keymap.hpp"
#include "port/ui_ipc.hpp"
#include "renderer/ui/logo_data.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <poll.h>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <csignal>
#include <sys/file.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-variable"
#define STB_TRUETYPE_IMPLEMENTATION
#include "imstb_truetype.h"
#pragma GCC diagnostic pop

namespace ipc = kw::port::ui_ipc;
namespace fs = std::filesystem;

#ifndef KITTENWARE_VERSION
#define KITTENWARE_VERSION "v1.0.0 [Sober]"
#endif

namespace
{
std::string FileUrlFromPath(const std::string& path)
{
    std::string url = "file://";
    static constexpr char kHex[] = "0123456789ABCDEF";
    for (unsigned char c : path)
    {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '/' ||
            c == '-' || c == '_' || c == '.' || c == '~')
        {
            url.push_back(static_cast<char>(c));
        }
        else
        {
            url.push_back('%');
            url.push_back(kHex[c >> 4]);
            url.push_back(kHex[c & 0xF]);
        }
    }
    return url;
}

void OpenWithDesktop(const std::string& target)
{
    if (target.empty())
        return;
    if (SDL_OpenURL(target.c_str()))
        return;
    const pid_t pid = ::fork();
    if (pid == 0)
    {
        ::execlp("xdg-open", "xdg-open", target.c_str(), static_cast<char*>(nullptr));
        ::_exit(127);
    }
}

void OpenLocalFile(const std::string& path)
{
    if (path.empty())
        return;
    OpenWithDesktop(FileUrlFromPath(path));
}

void OpenUrl(const std::string& url)
{
    if (url.rfind("https://", 0) != 0 && url.rfind("http://", 0) != 0)
        return;
    OpenWithDesktop(url);
}

bool ReadProcCmdline(pid_t pid, std::string& out)
{
    std::ifstream in("/proc/" + std::to_string(pid) + "/cmdline", std::ios::binary);
    if (!in)
        return false;
    char buffer[4096]{};
    in.read(buffer, sizeof(buffer));
    const std::streamsize n = in.gcount();
    out.assign(buffer, static_cast<size_t>(n > 0 ? n : 0));
    for (char& c : out)
        if (c == '\0')
            c = ' ';
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return !out.empty();
}

bool IsSoberProcess(pid_t pid)
{
    if (pid <= 1 || pid == ::getpid())
        return false;
    std::string cmdline;
    if (!ReadProcCmdline(pid, cmdline))
        return false;
    return cmdline.find("org.vinegarhq.sober") != std::string::npos ||
           cmdline.find("-- sober") != std::string::npos;
}

bool ProcessAlive(pid_t pid)
{
    if (pid <= 1 || ::kill(pid, 0) != 0)
        return false;
    std::ifstream stat("/proc/" + std::to_string(pid) + "/stat");
    std::string line;
    if (!stat || !std::getline(stat, line))
        return false;
    const size_t close = line.rfind(')');
    if (close != std::string::npos && close + 2 < line.size())
    {
        const char state = line[close + 2];
        if (state == 'Z' || state == 'X')
            return false;
    }
    return true;
}

bool ReadProcFile(const std::string& path, std::string& out)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return false;
    char buffer[4096];
    out.clear();
    while (in)
    {
        in.read(buffer, sizeof(buffer));
        const std::streamsize n = in.gcount();
        if (n > 0)
            out.append(buffer, static_cast<size_t>(n));
        if (out.size() > 1024 * 1024)
            break;
    }
    return !out.empty();
}

std::vector<pid_t> ListProcPids()
{
    std::vector<pid_t> pids;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator("/proc", ec))
    {
        if (ec || !entry.is_directory(ec))
            continue;
        const std::string name = entry.path().filename().string();
        if (name.empty() || !std::all_of(name.begin(), name.end(),
                                         [](unsigned char c) { return std::isdigit(c) != 0; }))
            continue;
        const pid_t pid = static_cast<pid_t>(std::strtol(name.c_str(), nullptr, 10));
        if (pid > 1 && pid != ::getpid() && ProcessAlive(pid))
            pids.push_back(pid);
    }
    return pids;
}

pid_t ReadParentPid(pid_t pid)
{
    std::ifstream in("/proc/" + std::to_string(pid) + "/stat");
    std::string line;
    if (!in || !std::getline(in, line))
        return 0;
    const size_t close = line.rfind(')');
    if (close == std::string::npos)
        return 0;
    std::istringstream rest(line.substr(close + 1));
    char state = 0;
    pid_t ppid = 0;
    if (!(rest >> state >> ppid) || ppid < 0)
        return 0;
    return ppid;
}

bool IsDescendantOrSelf(pid_t pid, pid_t ancestor)
{
    for (int depth = 0; depth < 64 && pid > 1; ++depth)
    {
        if (pid == ancestor)
            return true;
        const pid_t parent = ReadParentPid(pid);
        if (parent == pid)
            break;
        pid = parent;
    }
    return false;
}

std::string ReadSoberCgroup(pid_t pid)
{
    std::string cgroup;
    if (!ReadProcFile("/proc/" + std::to_string(pid) + "/cgroup", cgroup))
        return {};
    if (cgroup.find("org.vinegarhq.Sober") == std::string::npos ||
        cgroup.find("app-flatpak-") == std::string::npos)
        return {};
    return cgroup;
}

bool ProcessHasInstanceId(pid_t pid, const std::string& instanceId)
{
    if (instanceId.empty())
        return false;
    std::string environ;
    if (!ReadProcFile("/proc/" + std::to_string(pid) + "/environ", environ))
        return false;
    const std::string needle = "KITTENWARE_INSTANCE_ID=" + instanceId;
    size_t pos = 0;
    while ((pos = environ.find(needle, pos)) != std::string::npos)
    {
        const bool starts = pos == 0 || environ[pos - 1] == '\0';
        const size_t end = pos + needle.size();
        const bool ends = end == environ.size() || environ[end] == '\0';
        if (starts && ends)
            return true;
        pos = end;
    }
    return false;
}

std::vector<pid_t> FindProcessesInCgroups(const std::set<std::string>& cgroups)
{
    std::vector<pid_t> pids;
    if (cgroups.empty())
        return pids;
    for (pid_t pid : ListProcPids())
    {
        std::string cgroup;
        if (!ReadProcFile("/proc/" + std::to_string(pid) + "/cgroup", cgroup))
            continue;
        if (cgroups.find(cgroup) != cgroups.end())
            pids.push_back(pid);
    }
    return pids;
}

std::set<std::string> AllSoberCgroups()
{
    std::set<std::string> cgroups;
    for (pid_t pid : ListProcPids())
    {
        const std::string cgroup = ReadSoberCgroup(pid);
        if (!cgroup.empty())
            cgroups.insert(cgroup);
    }
    return cgroups;
}

std::vector<pid_t> FindSoberProcesses()
{
    return FindProcessesInCgroups(AllSoberCgroups());
}

struct RestartTarget
{
    bool targeted = false;
    std::set<std::string> cgroups;
};

bool ResolveRestartTarget(const std::string& instanceId, uint32_t hostPid, RestartTarget& out,
                          std::string& error)
{
    if (hostPid > 1 && ProcessAlive(static_cast<pid_t>(hostPid)))
    {
        const std::string cgroup = ReadSoberCgroup(static_cast<pid_t>(hostPid));
        if (!cgroup.empty())
        {
            out.cgroups.insert(cgroup);
            out.targeted = true;
            return true;
        }
        for (pid_t pid : ListProcPids())
        {
            const std::string childCgroup = ReadSoberCgroup(pid);
            if (!childCgroup.empty() && IsDescendantOrSelf(pid, static_cast<pid_t>(hostPid)))
                out.cgroups.insert(childCgroup);
        }
        if (!out.cgroups.empty())
        {
            out.targeted = true;
            return true;
        }
    }
    if (!instanceId.empty())
    {
        for (pid_t pid : ListProcPids())
        {
            const std::string cgroup = ReadSoberCgroup(pid);
            if (cgroup.empty())
                continue;
            if (ProcessHasInstanceId(pid, instanceId))
                out.cgroups.insert(cgroup);
        }
        if (!out.cgroups.empty())
        {
            out.targeted = true;
            return true;
        }
    }
    const auto all = AllSoberCgroups();
    if (all.empty())
    {
        out.targeted = true;
        return true;
    }
    if (all.size() == 1)
    {
        out.targeted = true;
        out.cgroups = all;
        return true;
    }
    error = "Multiple Sober instances are running, but the selected one could not be identified. "
            "Start it with the kittenware launcher so it can be restarted safely, or restart it manually.";
    return false;
}

std::string LauncherPath()
{
    if (const char* override_launcher = std::getenv("KITTENWARE_LAUNCHER");
        override_launcher && *override_launcher && ::access(override_launcher, X_OK) == 0)
        return override_launcher;
    const char* home = std::getenv("HOME");
    if (!home || !*home)
        return {};
    const std::string path = std::string(home) + "/.local/bin/kittenware";
    if (::access(path.c_str(), X_OK) == 0)
        return path;
    return {};
}

// launching new instances is too messy to add right now
// bool StartNewInstance(SDL_Window* window, const std::string& instanceId, const std::string& profileId)
// {
//     const std::string launcher = LauncherPath();
//     if (launcher.empty())
//     {
//         SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "kittenware",
//                                  "Could not find the kittenware launcher (~/.local/bin/kittenware).", window);
//         return false;
//     }
//     const pid_t helper = ::fork();
//     if (helper < 0)
//     {
//         const std::string message = std::string("Could not launch a new instance: ") + std::strerror(errno);
//         SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "kittenware", message.c_str(), window);
//         return false;
//     }
//     if (helper == 0)
//     {
//         ::setsid();
//         ::prctl(PR_SET_NAME, "kittenware-launch", 0, 0, 0);
//         const int devnull = ::open("/dev/null", O_RDWR);
//         if (devnull >= 0)
//         {
//             ::dup2(devnull, STDIN_FILENO);
//             ::dup2(devnull, STDOUT_FILENO);
//             ::dup2(devnull, STDERR_FILENO);
//             if (devnull > STDERR_FILENO)
//                 ::close(devnull);
//         }
//         ::unsetenv("KITTENWARE_INSTANCE_ID");
//         ::unsetenv("KITTENWARE_SOBER_PID");
//         ::setenv("KITTENWARE_NEW_INSTANCE_ID", instanceId.c_str(), 1);
//         ::setenv("KITTENWARE_PROFILE_ID", profileId.c_str(), 1);
//         const char* launcher_c = launcher.c_str();
//         ::execl(launcher_c, launcher_c, "--new-instance", static_cast<char*>(nullptr));
//         ::_exit(127);
//     }
//     return true;
// }

bool StartRestart(SDL_Window* window, const std::string& instanceId, uint32_t hostPid, bool legacyKillAll,
                  const std::string& profileHome, const std::string& profileId, const std::string& relaunchId)
{
    (void)profileHome;
    (void)profileId;
    (void)relaunchId;
    static bool restarting = false;
    if (restarting)
        return false;
    const std::string launcher = LauncherPath();
    if (launcher.empty())
    {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "kittenware",
                                 "Could not find the kittenware launcher (~/.local/bin/kittenware).", window);
        return false;
    }
    RestartTarget restartTarget;
    if (!legacyKillAll)
    {
        std::string error;
        if (!ResolveRestartTarget(instanceId, hostPid, restartTarget, error))
        {
            SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "kittenware", error.c_str(), window);
            return false;
        }
    }
    pid_t legacyTarget = 0;
    if (legacyKillAll)
    {
        if (const char* pid_env = std::getenv("KITTENWARE_SOBER_PID"); pid_env && *pid_env)
            legacyTarget = static_cast<pid_t>(std::strtol(pid_env, nullptr, 10));
        if (legacyTarget <= 1)
            legacyTarget = ::getppid();
    }
    const bool legacyTargetIsSober = legacyKillAll && IsSoberProcess(legacyTarget);

    restarting = true;
    const pid_t helper = ::fork();
    if (helper < 0)
    {
        restarting = false;
        const std::string message = std::string("Could not restart Sober: ") + std::strerror(errno);
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "kittenware", message.c_str(), window);
        return false;
    }
    if (helper == 0)
    {
        ::setsid();
        ::prctl(PR_SET_NAME, "kittenware-restart", 0, 0, 0);
        const int devnull = ::open("/dev/null", O_RDWR);
        if (devnull >= 0)
        {
            ::dup2(devnull, STDIN_FILENO);
            ::dup2(devnull, STDOUT_FILENO);
            ::dup2(devnull, STDERR_FILENO);
            if (devnull > STDERR_FILENO)
                ::close(devnull);
        }
        ::usleep(300000);

        if (restartTarget.targeted)
        {
            for (int attempt = 0; attempt < 3; ++attempt)
            {
                std::vector<pid_t> pids = FindProcessesInCgroups(restartTarget.cgroups);
                std::sort(pids.begin(), pids.end());
                pids.erase(std::unique(pids.begin(), pids.end()), pids.end());
                if (pids.empty())
                    break;
                for (pid_t pid : pids)
                    ::kill(pid, attempt == 0 ? SIGTERM : SIGKILL);
                for (int i = 0; i < 40; ++i)
                {
                    const std::vector<pid_t> remaining = FindProcessesInCgroups(restartTarget.cgroups);
                    if (remaining.empty())
                        break;
                    ::usleep(50000);
                }
            }
        }
        else
        {
            const pid_t killer = ::fork();
            if (killer == 0)
            {
                ::execlp("flatpak", "flatpak", "kill", "org.vinegarhq.Sober", static_cast<char*>(nullptr));
                ::_exit(127);
            }
            if (killer > 0)
            {
                for (int i = 0; i < 100; ++i)
                {
                    int status = 0;
                    const pid_t done = ::waitpid(killer, &status, WNOHANG);
                    if (done == killer || (done < 0 && errno != EINTR))
                        break;
                    ::usleep(50000);
                }
                ::kill(killer, SIGKILL);
                int status = 0;
                while (::waitpid(killer, &status, 0) < 0 && errno == EINTR)
                {
                }
            }

            // Legacy mode has no instance id to match, so stop every Sober
            // process before relaunching.
            for (int attempt = 0; attempt < 3; ++attempt)
            {
                std::vector<pid_t> pids = FindSoberProcesses();
                if (legacyTargetIsSober && ProcessAlive(legacyTarget))
                    pids.push_back(legacyTarget);
                std::sort(pids.begin(), pids.end());
                pids.erase(std::unique(pids.begin(), pids.end()), pids.end());
                if (pids.empty())
                    break;
                for (pid_t pid : pids)
                    ::kill(pid, attempt == 0 ? SIGTERM : SIGKILL);
                for (int i = 0; i < 40; ++i)
                {
                    const std::vector<pid_t> remaining = FindSoberProcesses();
                    bool target_alive = legacyTargetIsSober && ProcessAlive(legacyTarget);
                    if (remaining.empty() && !target_alive)
                        break;
                    ::usleep(50000);
                }
            }
        }
        ::usleep(250000);

        const char* launcher_c = launcher.c_str();
        // launching new instances is too messy to add right now
        // if (!profileHome.empty())
        // {
        //     const char* envHome = std::getenv("KITTENWARE_BASE_HOME");
        //     const char* hostHome = std::getenv("HOME");
        //     const std::string baseHome = (envHome && *envHome) ? envHome : ((hostHome && *hostHome) ? hostHome : "");
        //     const std::string profileRoot = fs::path(profileHome).parent_path().string();
        //     const std::string profileName =
        //         !profileId.empty() ? profileId : fs::path(profileHome).filename().string();
        //     const std::string nextId =
        //         !relaunchId.empty() ? relaunchId : ::kw::port::instance_registry::GenerateId();
        //     ::unsetenv("KITTENWARE_INSTANCE_ID");
        //     ::unsetenv("KITTENWARE_SOBER_PID");
        //     if (!baseHome.empty())
        //         ::setenv("KITTENWARE_BASE_HOME", baseHome.c_str(), 1);
        //     if (!profileRoot.empty())
        //         ::setenv("KITTENWARE_PROFILE_ROOT", profileRoot.c_str(), 1);
        //     ::setenv("KITTENWARE_PROFILE_ID", profileName.c_str(), 1);
        //     ::setenv("KITTENWARE_NEW_INSTANCE_ID", nextId.c_str(), 1);
        //     ::execl(launcher_c, launcher_c, "--new-instance", static_cast<char*>(nullptr));
        // }
        // else
        // {
        ::execl(launcher_c, launcher_c, static_cast<char*>(nullptr));
        // }
        ::_exit(127);
    }
    return true;
}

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

void EnsureDir(const std::string& dir)
{
    std::string cur;
    for (size_t i = 0; i <= dir.size(); ++i)
    {
        if (i == dir.size() || dir[i] == '/')
        {
            if (!cur.empty())
                ::mkdir(cur.c_str(), 0755);
        }
        if (i < dir.size())
            cur.push_back(dir[i]);
    }
}

uint32_t SdlKeyToVk(const SDL_KeyboardEvent& key)
{
    const SDL_Keycode k = key.key;
    if (k >= SDLK_A && k <= SDLK_Z)
        return static_cast<uint32_t>('A' + (k - SDLK_A));
    if (k >= SDLK_0 && k <= SDLK_9)
        return static_cast<uint32_t>(k);
    if (k >= SDLK_F1 && k <= SDLK_F12)
        return static_cast<uint32_t>(0x70 + (k - SDLK_F1));
    if (k >= SDLK_F13 && k <= SDLK_F24)
        return static_cast<uint32_t>(0x7C + (k - SDLK_F13));
    switch (k)
    {
    case SDLK_KP_0: return 0x60;
    case SDLK_KP_1: return 0x61;
    case SDLK_KP_2: return 0x62;
    case SDLK_KP_3: return 0x63;
    case SDLK_KP_4: return 0x64;
    case SDLK_KP_5: return 0x65;
    case SDLK_KP_6: return 0x66;
    case SDLK_KP_7: return 0x67;
    case SDLK_KP_8: return 0x68;
    case SDLK_KP_9: return 0x69;
    case SDLK_TAB: return 0x09;
    case SDLK_RETURN:
    case SDLK_KP_ENTER: return 0x0D;
    case SDLK_ESCAPE: return 0x1B;
    case SDLK_BACKSPACE: return 0x08;
    case SDLK_SPACE: return 0x20;
    case SDLK_PAGEUP: return 0x21;
    case SDLK_PAGEDOWN: return 0x22;
    case SDLK_END: return 0x23;
    case SDLK_HOME: return 0x24;
    case SDLK_LEFT: return 0x25;
    case SDLK_UP: return 0x26;
    case SDLK_RIGHT: return 0x27;
    case SDLK_DOWN: return 0x28;
    case SDLK_PRINTSCREEN: return 0x2C;
    case SDLK_INSERT: return 0x2D;
    case SDLK_DELETE: return 0x2E;
    case SDLK_PAUSE: return 0x13;
    case SDLK_CAPSLOCK: return 0x14;
    case SDLK_SCROLLLOCK: return 0x91;
    case SDLK_NUMLOCKCLEAR: return 0x90;
    case SDLK_KP_PERIOD:
    case SDLK_KP_DECIMAL: return 0x6E;
    case SDLK_KP_DIVIDE: return 0x6F;
    case SDLK_KP_MULTIPLY: return 0x6A;
    case SDLK_KP_MINUS: return 0x6D;
    case SDLK_KP_PLUS: return 0x6B;
    case SDLK_LSHIFT: return 0xA0;
    case SDLK_RSHIFT: return 0xA1;
    case SDLK_LCTRL: return 0xA2;
    case SDLK_RCTRL: return 0xA3;
    case SDLK_LALT: return 0xA4;
    case SDLK_RALT: return 0xA5;
    case SDLK_LGUI: return 0x5B;
    case SDLK_RGUI: return 0x5C;
    case SDLK_APPLICATION: return 0x5D;
    case SDLK_COMMA: return 0xBC;
    case SDLK_MINUS: return 0xBD;
    case SDLK_PERIOD: return 0xBE;
    case SDLK_SLASH: return 0xBF;
    case SDLK_SEMICOLON: return 0xBA;
    case SDLK_EQUALS: return 0xBB;
    case SDLK_LEFTBRACKET: return 0xDB;
    case SDLK_BACKSLASH: return 0xDC;
    case SDLK_RIGHTBRACKET: return 0xDD;
    case SDLK_GRAVE: return 0xC0;
    case SDLK_APOSTROPHE: return 0xDE;
    default: break;
    }
    switch (key.scancode)
    {
    case SDL_SCANCODE_COMMA: return 0xBC;
    case SDL_SCANCODE_MINUS: return 0xBD;
    case SDL_SCANCODE_PERIOD: return 0xBE;
    case SDL_SCANCODE_SLASH: return 0xBF;
    case SDL_SCANCODE_SEMICOLON: return 0xBA;
    case SDL_SCANCODE_EQUALS: return 0xBB;
    case SDL_SCANCODE_LEFTBRACKET: return 0xDB;
    case SDL_SCANCODE_BACKSLASH: return 0xDC;
    case SDL_SCANCODE_RIGHTBRACKET: return 0xDD;
    case SDL_SCANCODE_GRAVE: return 0xC0;
    case SDL_SCANCODE_APOSTROPHE: return 0xDE;
    default: return 0;
    }
}

uint32_t SdlButtonToImGui(Uint8 button)
{
    switch (button)
    {
    case SDL_BUTTON_LEFT: return 0;
    case SDL_BUTTON_RIGHT: return 1;
    case SDL_BUTTON_MIDDLE: return 2;
    case SDL_BUTTON_X1: return 3;
    case SDL_BUTTON_X2: return 4;
    default: return 0xFF;
    }
}

void QueueMessage(std::vector<uint8_t>& out, ipc::MsgType type, const void* payload, uint32_t size)
{
    const size_t offset = out.size();
    out.resize(offset + sizeof(ipc::Header) + size);
    ipc::Header header{};
    header.magic = ipc::kMagic;
    header.version = ipc::kVersion;
    header.type = static_cast<uint16_t>(type);
    header.payloadSize = size;
    std::memcpy(out.data() + offset, &header, sizeof(header));
    if (size > 0 && payload)
        std::memcpy(out.data() + offset + sizeof(header), payload, size);
}

bool FlushOut(int fd, std::vector<uint8_t>& out, size_t& offset)
{
    while (offset < out.size())
    {
        const ssize_t n = ::send(fd, out.data() + offset, out.size() - offset, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (n > 0)
        {
            offset += static_cast<size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            return true;
        return false;
    }
    out.clear();
    offset = 0;
    return true;
}

struct TextureEntry
{
    SDL_Texture* texture = nullptr;
    uint32_t width = 0, height = 0;
};

struct WaitingTextRenderer
{
    std::vector<unsigned char> fontData;
    stbtt_fontinfo font{};
    stbtt_bakedchar baked[96]{};
    int fontOffset = -1;
    int bakedPx = 0;
    bool fontTried = false;
    SDL_Texture* texture = nullptr;

    ~WaitingTextRenderer()
    {
        Destroy();
    }

    void Destroy()
    {
        if (texture)
        {
            SDL_DestroyTexture(texture);
            texture = nullptr;
        }
    }

    bool LoadFont()
    {
        if (fontTried)
            return fontOffset >= 0;
        fontTried = true;
        const char* candidates[] = {
            "/usr/share/fonts/Adwaita/AdwaitaSans-Regular.ttf",
            "/usr/share/fonts/cantarell/Cantarell-VF.otf",
            "/usr/share/fonts/dejavu/DejaVuSans.ttf",
            "/run/host/fonts/TTF/DejaVuSans.ttf",
            "/usr/share/fonts/TTF/DejaVuSans.ttf",
        };
        for (const char* path : candidates)
        {
            std::ifstream in(path, std::ios::binary);
            if (!in)
                continue;
            fontData.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
            if (fontData.empty())
                continue;
            const int offset = stbtt_GetFontOffsetForIndex(fontData.data(), 0);
            if (offset >= 0 && stbtt_InitFont(&font, fontData.data(), offset))
            {
                fontOffset = offset;
                return true;
            }
            fontData.clear();
        }
        return false;
    }

    bool EnsureTexture(SDL_Renderer* renderer, int px)
    {
        if (bakedPx == px && texture)
            return true;
        if (!LoadFont())
            return false;
        constexpr int kTexW = 512;
        constexpr int kTexH = 512;
        std::vector<unsigned char> bitmap(static_cast<size_t>(kTexW) * kTexH, 0);
        std::memset(baked, 0, sizeof(baked));
        const int r = stbtt_BakeFontBitmap(fontData.data(), fontOffset, static_cast<float>(px), bitmap.data(), kTexW, kTexH, 32, 96, baked);
        if (r <= 0)
            return false;
        std::vector<uint32_t> pixels(static_cast<size_t>(kTexW) * kTexH);
        for (size_t i = 0; i < pixels.size(); ++i)
            pixels[i] = (static_cast<uint32_t>(bitmap[i]) << 24) | 0x00FFFFFFu;
        Destroy();
        texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, kTexW, kTexH);
        if (!texture)
            return false;
        SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
        SDL_UpdateTexture(texture, nullptr, pixels.data(), kTexW * static_cast<int>(sizeof(uint32_t)));
        bakedPx = px;
        return true;
    }

    bool Render(SDL_Renderer* renderer, int pw, int ph, float dpiScale)
    {
        const float dpi = dpiScale > 0.5f ? dpiScale : 1.0f;
        const int px = std::max(14, static_cast<int>(std::lround(20.0f * dpi)));
        if (!EnsureTexture(renderer, px))
            return false;
        const char* msg = "Waiting for kittenware / Roblox...";
        const float scale = stbtt_ScaleForPixelHeight(&font, static_cast<float>(bakedPx));
        int ascent = 0, descent = 0, lineGap = 0;
        stbtt_GetFontVMetrics(&font, &ascent, &descent, &lineGap);
        const float ascentPx = static_cast<float>(ascent) * scale;
        const float descentPx = static_cast<float>(descent) * scale;
        float width = 0.0f;
        for (const unsigned char* c = reinterpret_cast<const unsigned char*>(msg); *c; ++c)
        {
            if (*c >= 32 && *c < 128)
                width += baked[*c - 32].xadvance;
        }
        const float height = ascentPx - descentPx;
        float x = std::floor((static_cast<float>(pw) - width) * 0.5f);
        const float baseline = std::floor((static_cast<float>(ph) - height) * 0.5f) + ascentPx;
        SDL_SetTextureColorMod(texture, 190, 198, 214);
        for (const unsigned char* c = reinterpret_cast<const unsigned char*>(msg); *c; ++c)
        {
            if (*c < 32 || *c >= 128)
                continue;
            const stbtt_bakedchar& bc = baked[*c - 32];
            const float gw = static_cast<float>(bc.x1 - bc.x0);
            const float gh = static_cast<float>(bc.y1 - bc.y0);
            if (gw > 0.0f && gh > 0.0f)
            {
                SDL_FRect src{static_cast<float>(bc.x0), static_cast<float>(bc.y0), gw, gh};
                SDL_FRect dst{std::floor(x + bc.xoff), std::floor(baseline + bc.yoff), gw, gh};
                SDL_RenderTexture(renderer, texture, &src, &dst);
            }
            x += bc.xadvance;
        }
        return true;
    }
};

struct FrameData
{
    uint32_t width = 0, height = 0;
    uint32_t frameId = 0;
    std::vector<SDL_Vertex> vertices;
    std::vector<int> indices;
    std::vector<ipc::DrawCmd> cmds;
    bool valid = false;
};

struct App
{
    SDL_Window* window = nullptr;
    SDL_Renderer* renderer = nullptr;
    int sock = -1;
    std::string socketPath;
    bool explicitSocket = false;
    std::string selectedInstanceId;
    std::string connectedInstanceId;
    std::string pendingSwitchId;
    std::string pendingAutoSwitchId;
    std::chrono::steady_clock::time_point pendingAutoSwitchSince{};
    std::vector<::kw::port::instance_registry::Instance> instances;
    std::chrono::steady_clock::time_point lastRegistryScan{};
    std::chrono::steady_clock::time_point startTime{std::chrono::steady_clock::now()};
    bool waitingForInitialId = false;
    std::vector<uint8_t> inBuffer;
    std::map<uint32_t, TextureEntry> textures;
    FrameData frame;
    bool windowShown = false;
    bool wantShown = false;
    bool hiddenArg = false;
    bool explicitVisibility = false;
    bool quit = false;
    float scaleX = 1.0f, scaleY = 1.0f;
    uint64_t frameCounter = 0;
    bool needRedraw = true;
    std::chrono::steady_clock::time_point lastConnectAttempt{};
    std::vector<uint8_t> outBuffer;
    size_t outOffset = 0;
    WaitingTextRenderer waitingText;

    bool FlushPending()
    {
        if (sock < 0)
        {
            outBuffer.clear();
            outOffset = 0;
            return true;
        }
        if (!FlushOut(sock, outBuffer, outOffset))
        {
            Disconnect();
            return false;
        }
        if (outBuffer.size() > 4u * 1024u * 1024u)
        {
            Disconnect();
            return false;
        }
        return true;
    }

    bool SendMsg(ipc::MsgType type, const void* payload, uint32_t size)
    {
        if (sock < 0)
            return false;
        QueueMessage(outBuffer, type, payload, size);
        return FlushPending();
    }

    bool SendInput(const ipc::InputEvent& ev)
    {
        return SendMsg(ipc::MsgType::Input, &ev, sizeof(ev));
    }

    void Disconnect()
    {
        if (sock >= 0)
        {
            ::close(sock);
            sock = -1;
        }
        connectedInstanceId.clear();
        inBuffer.clear();
        outBuffer.clear();
        outOffset = 0;
        for (auto& [id, entry] : textures)
            if (entry.texture)
                SDL_DestroyTexture(entry.texture);
        textures.clear();
        frame = FrameData{};
        needRedraw = true;
    }

    void RefreshRegistry(bool force = false)
    {
        if (explicitSocket)
            return;
        const auto now = std::chrono::steady_clock::now();
        if (!force && now - lastRegistryScan < std::chrono::milliseconds(300))
            return;
        lastRegistryScan = now;
        instances = ::kw::port::instance_registry::List(DataDir(), 8000);
    }

    bool FindInstance(const std::string& id, ::kw::port::instance_registry::Instance& out) const
    {
        for (const auto& instance : instances)
        {
            if (instance.id == id)
            {
                out = instance;
                return true;
            }
        }
        return false;
    }

    bool EnsureSelection(bool forceRegistry = false)
    {
        if (explicitSocket)
            return !socketPath.empty();
        RefreshRegistry(forceRegistry);
        ::kw::port::instance_registry::Instance current;
        if (!selectedInstanceId.empty() && FindInstance(selectedInstanceId, current) &&
            !current.uiSocket.empty())
        {
            socketPath = current.uiSocket;
            waitingForInitialId = false;
            return true;
        }
        if (waitingForInitialId && std::chrono::steady_clock::now() - startTime < std::chrono::seconds(60))
        {
            socketPath.clear();
            return false;
        }
        waitingForInitialId = false;
        if (!instances.empty() && !instances.front().uiSocket.empty())
        {
            selectedInstanceId = instances.front().id;
            socketPath = instances.front().uiSocket;
            return true;
        }
        selectedInstanceId.clear();
        socketPath.clear();
        return false;
    }

    bool ApplyPendingSwitch()
    {
        if (pendingSwitchId.empty())
            return false;
        const std::string targetId = std::move(pendingSwitchId);
        pendingSwitchId.clear();
        if (explicitSocket || !::kw::port::instance_registry::ValidId(targetId))
            return false;
        RefreshRegistry(true);
        ::kw::port::instance_registry::Instance target;
        if (!FindInstance(targetId, target) || target.uiSocket.empty())
            return false;
        if (targetId == connectedInstanceId && sock >= 0)
            return true;
        selectedInstanceId = targetId;
        waitingForInitialId = false;
        socketPath = target.uiSocket;
        Disconnect();
        lastConnectAttempt = {};
        needRedraw = true;
        return true;
    }

    bool Connect()
    {
        Disconnect();
        const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0)
            return false;
        sockaddr_un addr{};
        addr.sun_family = AF_UNIX;
        if (socketPath.size() >= sizeof(addr.sun_path))
        {
            ::close(fd);
            return false;
        }
        std::strncpy(addr.sun_path, socketPath.c_str(), sizeof(addr.sun_path) - 1);
        if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0)
        {
            ::close(fd);
            return false;
        }
        sock = fd;
        if (!explicitSocket)
            connectedInstanceId = selectedInstanceId;
        const int flags = ::fcntl(sock, F_GETFL, 0);
        if (flags >= 0)
            ::fcntl(sock, F_SETFL, flags | O_NONBLOCK);
        int w = 0, h = 0;
        SDL_GetWindowSizeInPixels(window, &w, &h);
        if (w <= 0 || h <= 0)
        {
            w = 1120;
            h = 560;
        }
        ipc::SizeInfo size{static_cast<int32_t>(w), static_cast<int32_t>(h)};
        return SendMsg(ipc::MsgType::Hello, &size, sizeof(size));
    }

    void SetWindowShown(bool show)
    {
        if (show == windowShown)
            return;
        windowShown = show;
        if (show)
        {
            SDL_ShowWindow(window);
            SDL_RaiseWindow(window);
            SDL_StartTextInput(window);
        }
        else
        {
            SDL_StopTextInput(window);
            SDL_HideWindow(window);
        }
        needRedraw = true;
    }

    void RequestHide()
    {
        if (sock >= 0)
            SendMsg(ipc::MsgType::HideRequest, nullptr, 0);
        wantShown = false;
        explicitVisibility = true;
        SetWindowShown(false);
        if (sock < 0)
            quit = true;
    }

    void HandleMessage(uint16_t type, const uint8_t* payload, uint32_t size)
    {
        switch (static_cast<ipc::MsgType>(type))
        {
        case ipc::MsgType::Visibility:
            if (size >= sizeof(ipc::VisibilityInfo))
            {
                ipc::VisibilityInfo info{};
                std::memcpy(&info, payload, sizeof(info));
                wantShown = info.visible != 0;
                explicitVisibility = true;
                SetWindowShown(wantShown);
            }
            break;
        case ipc::MsgType::WindowCommand:
            if (size >= sizeof(ipc::WindowCommandInfo))
            {
                ipc::WindowCommandInfo info{};
                std::memcpy(&info, payload, sizeof(info));
                switch (info.command)
                {
                case ipc::WindowMinimize:
                    SDL_MinimizeWindow(window);
                    break;
                case ipc::WindowMaximizeToggle:
                    if (SDL_GetWindowFlags(window) & SDL_WINDOW_MAXIMIZED)
                        SDL_RestoreWindow(window);
                    else
                        SDL_MaximizeWindow(window);
                    break;
                case ipc::WindowClose:
                    RequestHide();
                    break;
                case ipc::WindowFocus:
                    SDL_RaiseWindow(window);
                    break;
                default:
                    break;
                }
            }
            break;
        case ipc::MsgType::ClipboardSet:
            if (size <= (16u << 20))
            {
                std::string text(reinterpret_cast<const char*>(payload), size);
                SDL_SetClipboardText(text.c_str());
            }
            break;
        case ipc::MsgType::OpenFile:
            if (size > 0 && size <= (16u << 20))
                OpenLocalFile(std::string(reinterpret_cast<const char*>(payload), size));
            break;
        case ipc::MsgType::OpenUrl:
            if (size > 0 && size <= (16u << 20))
                OpenUrl(std::string(reinterpret_cast<const char*>(payload), size));
            break;
        case ipc::MsgType::Restart:
        {
            const std::string targetId = !connectedInstanceId.empty() ? connectedInstanceId : selectedInstanceId;
            uint32_t hostPid = 0;
            ::kw::port::instance_registry::Instance current;
            const bool found = !targetId.empty() && FindInstance(targetId, current);
            if (found)
                hostPid = current.hostPid;
            const std::string relaunchId =
                found && !current.profileHome.empty() ? ::kw::port::instance_registry::GenerateId() : std::string{};
            if (StartRestart(window, targetId, hostPid, explicitSocket,
                             found ? current.profileHome : std::string{},
                             found ? current.profileId : std::string{}, relaunchId) &&
                !relaunchId.empty())
            {
                pendingAutoSwitchId = relaunchId;
                pendingAutoSwitchSince = std::chrono::steady_clock::now();
            }
            break;
        }
        case ipc::MsgType::SwitchInstance:
            if (size > 0 && size <= 128)
            {
                const std::string requested(reinterpret_cast<const char*>(payload), size);
                if (::kw::port::instance_registry::ValidId(requested))
                    pendingSwitchId = requested;
            }
            break;
// launching new instances is too messy to add right now
//         case ipc::MsgType::LaunchInstance:
//         {
//             if (explicitSocket)
//                 break;
//             const std::string launchedId = ::kw::port::instance_registry::GenerateId();
//             const std::string profileId = "p-" + launchedId;
//             if (StartNewInstance(window, launchedId, profileId))
//             {
//                 pendingAutoSwitchId = launchedId;
//                 pendingAutoSwitchSince = std::chrono::steady_clock::now();
//             }
//             break;
//         }
        case ipc::MsgType::Texture:
            if (size >= sizeof(ipc::TextureOp))
            {
                ipc::TextureOp op{};
                std::memcpy(&op, payload, sizeof(op));
                if (op.kind == ipc::TextureDestroy)
                {
                    auto it = textures.find(op.id);
                    if (it != textures.end())
                    {
                        if (it->second.texture)
                            SDL_DestroyTexture(it->second.texture);
                        textures.erase(it);
                    }
                }
                else if (op.kind == ipc::TextureUpsert && op.width > 0 && op.height > 0 &&
                         op.width <= 16384 && op.height <= 16384 &&
                         op.dataSize == op.width * op.height * 4 &&
                         size >= sizeof(ipc::TextureOp) + op.dataSize)
                {
                    auto it = textures.find(op.id);
                    if (it != textures.end() && it->second.texture &&
                        (it->second.width != op.width || it->second.height != op.height))
                    {
                        SDL_DestroyTexture(it->second.texture);
                        it->second.texture = nullptr;
                    }
                    TextureEntry& entry = textures[op.id];
                    if (!entry.texture)
                    {
                        entry.texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC,
                                                          static_cast<int>(op.width), static_cast<int>(op.height));
                        if (entry.texture)
                        {
                            SDL_SetTextureBlendMode(entry.texture, SDL_BLENDMODE_BLEND);
                            SDL_SetTextureScaleMode(entry.texture, SDL_SCALEMODE_LINEAR);
                        }
                    }
                    entry.width = op.width;
                    entry.height = op.height;
                    if (entry.texture)
                    {
                        SDL_UpdateTexture(entry.texture, nullptr, payload + sizeof(ipc::TextureOp),
                                          static_cast<int>(op.width * 4));
                    }
                    needRedraw = true;
                }
            }
            break;
        case ipc::MsgType::Frame:
            if (size >= sizeof(ipc::FrameHeader))
            {
                ipc::FrameHeader fh{};
                std::memcpy(&fh, payload, sizeof(fh));
                const size_t vertexBytes = static_cast<size_t>(fh.vertexCount) * sizeof(ipc::DrawVertex);
                const size_t indexBytes = static_cast<size_t>(fh.indexCount) * sizeof(uint32_t);
                const size_t cmdBytes = static_cast<size_t>(fh.cmdCount) * sizeof(ipc::DrawCmd);
                if (fh.vertexCount <= 1000000 && fh.indexCount <= 5000000 && fh.cmdCount <= 100000 &&
                    size == sizeof(fh) + vertexBytes + indexBytes + cmdBytes)
                {
                    const uint8_t* ptr = payload + sizeof(fh);
                    const auto* rawVerts = reinterpret_cast<const ipc::DrawVertex*>(ptr);
                    frame.vertices.resize(fh.vertexCount);
                    for (uint32_t i = 0; i < fh.vertexCount; ++i)
                    {
                        const ipc::DrawVertex& src = rawVerts[i];
                        SDL_Vertex& dst = frame.vertices[i];
                        dst.position.x = src.x;
                        dst.position.y = src.y;
                        dst.tex_coord.x = src.u;
                        dst.tex_coord.y = src.v;
                        dst.color.r = static_cast<float>(src.col & 0xFF) / 255.0f;
                        dst.color.g = static_cast<float>((src.col >> 8) & 0xFF) / 255.0f;
                        dst.color.b = static_cast<float>((src.col >> 16) & 0xFF) / 255.0f;
                        dst.color.a = static_cast<float>((src.col >> 24) & 0xFF) / 255.0f;
                    }
                    ptr += vertexBytes;
                    const auto* rawIdx = reinterpret_cast<const uint32_t*>(ptr);
                    frame.indices.resize(fh.indexCount);
                    for (uint32_t i = 0; i < fh.indexCount; ++i)
                        frame.indices[i] = static_cast<int>(rawIdx[i]);
                    ptr += indexBytes;
                    frame.cmds.resize(fh.cmdCount);
                    if (fh.cmdCount > 0)
                        std::memcpy(frame.cmds.data(), ptr, cmdBytes);
                    frame.width = fh.width;
                    frame.height = fh.height;
                    frame.frameId = fh.frameId;
                    frame.valid = true;
                    needRedraw = true;
                }
            }
            break;
        default:
            break;
        }
    }

    void ReadSocket()
    {
        if (sock < 0)
            return;
        uint8_t temp[16384];
        for (;;)
        {
            const ssize_t n = ::recv(sock, temp, sizeof(temp), MSG_DONTWAIT);
            if (n > 0)
            {
                inBuffer.insert(inBuffer.end(), temp, temp + n);
                continue;
            }
            if (n == 0)
            {
                Disconnect();
                return;
            }
            if (errno == EINTR)
                continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK)
                break;
            Disconnect();
            return;
        }
        size_t consumed = 0;
        while (inBuffer.size() - consumed >= sizeof(ipc::Header))
        {
            ipc::Header header{};
            std::memcpy(&header, inBuffer.data() + consumed, sizeof(header));
            if (header.magic != ipc::kMagic || header.version != ipc::kVersion ||
                header.payloadSize > ipc::kMaxPayload)
            {
                Disconnect();
                return;
            }
            const size_t total = sizeof(ipc::Header) + header.payloadSize;
            if (inBuffer.size() - consumed < total)
                break;
            HandleMessage(header.type, inBuffer.data() + consumed + sizeof(ipc::Header), header.payloadSize);
            consumed += total;
        }
        if (consumed > 0)
            inBuffer.erase(inBuffer.begin(), inBuffer.begin() + static_cast<long>(consumed));
    }

    void HandleSdlEvent(const SDL_Event& event)
    {
        switch (event.type)
        {
        case SDL_EVENT_QUIT:
        case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
            RequestHide();
            break;
        case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
        case SDL_EVENT_WINDOW_RESIZED:
        {
            int pw = 0, ph = 0;
            SDL_GetWindowSizeInPixels(window, &pw, &ph);
            if (sock >= 0 && pw > 0 && ph > 0)
            {
                ipc::SizeInfo info{static_cast<int32_t>(pw), static_cast<int32_t>(ph)};
                SendMsg(ipc::MsgType::Resize, &info, sizeof(info));
            }
            needRedraw = true;
            break;
        }
        case SDL_EVENT_WINDOW_EXPOSED:
            needRedraw = true;
            break;
        case SDL_EVENT_MOUSE_MOTION:
        {
            ipc::InputEvent ev{};
            ev.type = ipc::InputMouseMove;
            ev.x = event.motion.x * scaleX;
            ev.y = event.motion.y * scaleY;
            if (sock >= 0 && !SendInput(ev))
                Disconnect();
            break;
        }
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP:
        {
            const uint32_t button = SdlButtonToImGui(event.button.button);
            if (button >= 5)
                break;
            ipc::InputEvent ev{};
            ev.type = ipc::InputMouseButton;
            ev.button = static_cast<uint8_t>(button);
            ev.down = event.type == SDL_EVENT_MOUSE_BUTTON_DOWN ? 1 : 0;
            ev.x = event.button.x * scaleX;
            ev.y = event.button.y * scaleY;
            if (sock >= 0 && !SendInput(ev))
                Disconnect();
            break;
        }
        case SDL_EVENT_MOUSE_WHEEL:
        {
            ipc::InputEvent ev{};
            ev.type = ipc::InputWheel;
            ev.x = event.wheel.x;
            ev.y = event.wheel.y;
            if (sock >= 0 && !SendInput(ev))
                Disconnect();
            break;
        }
        case SDL_EVENT_WINDOW_FOCUS_GAINED:
        case SDL_EVENT_WINDOW_FOCUS_LOST:
        {
            ipc::InputEvent ev{};
            ev.type = ipc::InputFocus;
            ev.down = event.type == SDL_EVENT_WINDOW_FOCUS_GAINED ? 1 : 0;
            if (sock >= 0 && !SendInput(ev))
                Disconnect();
            break;
        }
        case SDL_EVENT_WINDOW_MOUSE_LEAVE:
        {
            ipc::InputEvent ev{};
            ev.type = ipc::InputPointerLeave;
            if (sock >= 0 && !SendInput(ev))
                Disconnect();
            break;
        }
        case SDL_EVENT_TEXT_INPUT:
        {
            ipc::InputEvent ev{};
            ev.type = ipc::InputText;
            ev.down = 1;
            if (event.text.text)
            {
                const size_t n = std::min<size_t>(sizeof(ev.text) - 1, std::strlen(event.text.text));
                std::memcpy(ev.text, event.text.text, n);
                ev.text[n] = '\0';
            }
            if (sock >= 0 && !SendInput(ev))
                Disconnect();
            break;
        }
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP:
        {
            if (event.type == SDL_EVENT_KEY_DOWN && event.key.repeat)
                break;
            if (event.type == SDL_EVENT_KEY_DOWN &&
                ((event.key.key == SDLK_V && (event.key.mod & SDL_KMOD_CTRL)) ||
                 (event.key.key == SDLK_INSERT && (event.key.mod & SDL_KMOD_SHIFT))))
            {
                if (char* clip = SDL_GetClipboardText())
                {
                    const size_t clip_len = std::strlen(clip);
                    if (clip_len <= (16u << 20) && sock >= 0)
                    {
                        if (!SendMsg(ipc::MsgType::ClipboardText, clip, static_cast<uint32_t>(clip_len)))
                            Disconnect();
                    }
                    SDL_free(clip);
                }
            }
            ipc::InputEvent ev{};
            ev.type = ipc::InputKey;
            ev.vk = SdlKeyToVk(event.key);
            ev.evdev = kw::port::keymap::vk_to_evdev(ev.vk);
            ev.down = event.type == SDL_EVENT_KEY_DOWN ? 1 : 0;
            if (sock >= 0 && !SendInput(ev))
                Disconnect();
            break;
        }
        default:
            break;
        }
    }

    void Render()
    {
        if (!windowShown)
            return;
        int pw = 0, ph = 0;
        SDL_GetWindowSizeInPixels(window, &pw, &ph);
        if (pw <= 0 || ph <= 0)
            return;
        SDL_SetRenderDrawColor(renderer, 45, 45, 45, 255);
        SDL_RenderClear(renderer);

        if (frame.valid && !frame.vertices.empty() && !frame.indices.empty())
        {
            for (const ipc::DrawCmd& cmd : frame.cmds)
            {
                if (cmd.elemCount == 0)
                    continue;
                float x0 = std::max(cmd.clipX0, 0.0f);
                float y0 = std::max(cmd.clipY0, 0.0f);
                float x1 = std::min(cmd.clipX1, static_cast<float>(pw));
                float y1 = std::min(cmd.clipY1, static_cast<float>(ph));
                if (x1 <= x0 || y1 <= y0)
                    continue;
                const SDL_Rect clip{static_cast<int>(std::floor(x0)), static_cast<int>(std::floor(y0)),
                                    static_cast<int>(std::ceil(x1 - x0)), static_cast<int>(std::ceil(y1 - y0))};
                SDL_SetRenderClipRect(renderer, &clip);
                auto it = textures.find(cmd.textureId);
                if (it == textures.end() || !it->second.texture)
                    continue;
                if (cmd.indexOffset + cmd.elemCount > frame.indices.size())
                    continue;
                SDL_RenderGeometry(renderer, it->second.texture, frame.vertices.data(),
                                   static_cast<int>(frame.vertices.size()),
                                   frame.indices.data() + cmd.indexOffset, static_cast<int>(cmd.elemCount));
            }
            SDL_SetRenderClipRect(renderer, nullptr);
        }
        else if (sock < 0)
        {
            SDL_SetRenderDrawColor(renderer, 190, 198, 214, 255);
            if (!waitingText.Render(renderer, pw, ph, scaleY))
            {
                const char* msg = "Waiting for kittenware / Roblox...";
                const float tw = static_cast<float>(std::strlen(msg) * SDL_DEBUG_TEXT_FONT_CHARACTER_SIZE);
                const float th = static_cast<float>(SDL_DEBUG_TEXT_FONT_CHARACTER_SIZE);
                SDL_RenderDebugText(renderer, (pw - tw) * 0.5f, (ph - th) * 0.5f, msg);
            }
        }
        SDL_RenderPresent(renderer);
        needRedraw = false;
    }

    void UpdateScale()
    {
        int ww = 0, wh = 0, pw = 0, ph = 0;
        SDL_GetWindowSize(window, &ww, &wh);
        SDL_GetWindowSizeInPixels(window, &pw, &ph);
        scaleX = ww > 0 && pw > 0 ? static_cast<float>(pw) / static_cast<float>(ww) : 1.0f;
        scaleY = wh > 0 && ph > 0 ? static_cast<float>(ph) / static_cast<float>(wh) : 1.0f;
    }
};

int Run(int argc, char** argv)
{
    std::string socketPath;
    bool hidden = false;
    for (int i = 1; i < argc; ++i)
    {
        if (!std::strcmp(argv[i], "--version") || !std::strcmp(argv[i], "-v"))
        {
            std::printf("kittenware-ui %s\n", KITTENWARE_VERSION);
            return 0;
        }
        if (!std::strcmp(argv[i], "--help") || !std::strcmp(argv[i], "-h"))
        {
            std::printf("Usage: kittenware-ui [--hidden] [--socket PATH]\n");
            std::printf("Standalone UI process for the kittenware executor.\n");
            return 0;
        }
        if (!std::strcmp(argv[i], "--hidden"))
            hidden = true;
        else if (!std::strcmp(argv[i], "--socket") && i + 1 < argc)
            socketPath = argv[++i];
    }
    const std::string dir = DataDir();
    EnsureDir(dir);
    const bool hasExplicitSocket = !socketPath.empty();

    const std::string lockPath = dir + "/ui-app.lock";
    const int lockFd = ::open(lockPath.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (lockFd >= 0)
        ::fchmod(lockFd, 0600);
    if (lockFd >= 0 && ::flock(lockFd, LOCK_EX | LOCK_NB) != 0)
    {
        std::fprintf(stderr, "[kittenware] already running\n");
        ::close(lockFd);
        return 0;
    }

    const std::string window_title = std::string("kittenware ") + KITTENWARE_VERSION;
    SDL_SetHint(SDL_HINT_APP_ID, "com.kittenware.ui");
    SDL_SetHint(SDL_HINT_APP_NAME, window_title.c_str());
    SDL_SetAppMetadata("kittenware", KITTENWARE_VERSION, "com.kittenware.ui");

    if (!SDL_InitSubSystem(SDL_INIT_VIDEO))
    {
        std::fprintf(stderr, "[kittenware] SDL video init failed: %s\n", SDL_GetError());
        return 1;
    }
    // prevent the cursed 1x1 window screenshot. the ui needs room to breathe.
    constexpr int kInitialWidth = 1120;
    constexpr int kInitialHeight = 600;
    SDL_Window* window = SDL_CreateWindow(window_title.c_str(), kInitialWidth, kInitialHeight,
                                          SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIDDEN |
                                              SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!window)
    {
        std::fprintf(stderr, "[kittenware] SDL_CreateWindow failed: %s\n", SDL_GetError());
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        return 1;
    }
    SDL_SetWindowMinimumSize(window, kInitialWidth, kInitialHeight);
    if (SDL_Surface* icon = SDL_CreateSurfaceFrom(
            kw::render::ui::logo_size, kw::render::ui::logo_size,
            SDL_PIXELFORMAT_RGBA32,
            const_cast<uint32_t*>(kw::render::ui::logo_pixels),
            kw::render::ui::logo_size * static_cast<int>(sizeof(uint32_t))))
    {
        SDL_SetWindowIcon(window, icon);
        SDL_DestroySurface(icon);
    }
    SDL_Renderer* renderer = SDL_CreateRenderer(window, "software");
    if (!renderer)
        renderer = SDL_CreateRenderer(window, nullptr);
    if (!renderer)
    {
        std::fprintf(stderr, "[kittenware] SDL_CreateRenderer failed: %s\n", SDL_GetError());
        SDL_DestroyWindow(window);
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        return 1;
    }
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);

    App app;
    app.window = window;
    app.renderer = renderer;
    app.explicitSocket = hasExplicitSocket;
    app.hiddenArg = hidden;
    if (hasExplicitSocket)
    {
        app.socketPath = socketPath;
    }
    else
    {
        if (const char* instanceId = std::getenv("KITTENWARE_INSTANCE_ID");
            instanceId && ::kw::port::instance_registry::ValidId(instanceId))
        {
            app.selectedInstanceId = instanceId;
            app.waitingForInitialId = true;
        }
        app.RefreshRegistry(true);
        app.EnsureSelection(true);
    }
    if (!hidden)
    {
        app.wantShown = true;
        app.SetWindowShown(true);
    }

    while (!app.quit)
    {
        const auto frameStart = std::chrono::steady_clock::now();

        if (!app.explicitSocket)
        {
            app.RefreshRegistry();
            if (!app.pendingAutoSwitchId.empty())
            {
                ::kw::port::instance_registry::Instance launched;
                if (app.FindInstance(app.pendingAutoSwitchId, launched) && !launched.uiSocket.empty() &&
                    ::access(launched.uiSocket.c_str(), F_OK) == 0)
                {
                    app.pendingSwitchId = app.pendingAutoSwitchId;
                    app.pendingAutoSwitchId.clear();
                }
                else if (std::chrono::steady_clock::now() - app.pendingAutoSwitchSince > std::chrono::seconds(90))
                {
                    app.pendingAutoSwitchId.clear();
                }
            }
            if (!app.pendingSwitchId.empty())
                app.ApplyPendingSwitch();
            if (app.sock >= 0)
            {
                ::kw::port::instance_registry::Instance live;
                if (!app.FindInstance(app.connectedInstanceId, live))
                    app.Disconnect();
            }
        }

        if (app.sock < 0)
        {
            const auto now = std::chrono::steady_clock::now();
            if (now - app.lastConnectAttempt >= std::chrono::milliseconds(200))
            {
                app.lastConnectAttempt = now;
                if (app.explicitSocket || app.EnsureSelection())
                {
                    if (app.Connect())
                        app.needRedraw = true;
                }
            }
        }

        pollfd pfd{-1, POLLIN, 0};
        if (app.sock >= 0)
        {
            pfd.fd = app.sock;
            if (app.outOffset < app.outBuffer.size())
                pfd.events |= POLLOUT;
            const int ready = ::poll(&pfd, 1, 16);
            if (ready > 0)
            {
                if (pfd.revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL))
                    app.ReadSocket();
                if (app.sock >= 0 && (pfd.revents & POLLOUT))
                    app.FlushPending();
            }
        }
        else
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
        }

        app.UpdateScale();
        SDL_Event event;
        while (SDL_PollEvent(&event))
            app.HandleSdlEvent(event);
        if (app.sock >= 0)
            app.FlushPending();

        if (!app.windowShown && !app.explicitVisibility && !hidden)
        {
            app.wantShown = true;
            app.SetWindowShown(true);
        }
        if (app.windowShown && app.needRedraw)
            app.Render();

        const auto elapsed = std::chrono::steady_clock::now() - frameStart;
        if (elapsed < std::chrono::milliseconds(16))
            std::this_thread::sleep_for(std::chrono::milliseconds(16) - elapsed);
    }

    app.Disconnect();
    app.waitingText.Destroy();
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    if (lockFd >= 0)
        ::close(lockFd);
    return 0;
}
} // namespace

int main(int argc, char** argv)
{
    return Run(argc, argv);
}
