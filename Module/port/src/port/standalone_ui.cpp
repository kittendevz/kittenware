#include "port/standalone_ui.hpp"

#include "port/clipboard.hpp"
#include "port/instance_registry.hpp"
#include "port/paths.hpp"
#include "port/ui_ipc.hpp"

#include <imgui.h>

#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <mutex>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace kw::port::standalone_ui
{
namespace
{
namespace ipc = ui_ipc;

struct Texture
{
    uint32_t id = 0;
    uint32_t width = 0, height = 0;
    std::vector<uint8_t> pixels;
    uint64_t uploadedConn = 0;
    bool released = false;
    uint64_t releasedAt = 0;
};

std::atomic<FrameCallback> g_callback{nullptr};
std::atomic<KeyFilter> g_keyFilter{nullptr};
std::atomic<bool> g_visible{false};
std::atomic<bool> g_hideRequested{false};
std::atomic<bool> g_showRequested{false};
std::atomic<bool> g_stop{false};
std::atomic<bool> g_running{false};
std::atomic<bool> g_connected{false};
std::atomic<bool> g_fontsDirty{true};
std::atomic<uint64_t> g_loops{0};
std::atomic<uint64_t> g_drawn{0};
std::atomic<uint32_t> g_width{1280}, g_height{800};
std::atomic<uint32_t> g_nextTextureId{1};

std::mutex g_texMu;
std::vector<Texture*> g_textures;
void* g_fontTexture = nullptr;

std::mutex g_eventMu;
std::deque<UiEvent> g_events;

std::mutex g_cmdMu;
std::deque<uint8_t> g_windowCommands;
std::deque<std::string> g_openFiles;
std::deque<std::string> g_openUrls;
std::atomic<bool> g_restartRequested{false};
std::atomic<bool> g_launchInstanceRequested{false};
bool g_switchInstanceDirty = false;
std::string g_switchInstance;

std::mutex g_clipMu;
std::string g_clipPending;
bool g_clipDirty = false;

std::mutex g_errMu;
std::string g_lastError;

std::mutex g_initMu;
std::condition_variable g_initCv;
bool g_initDone = false;
bool g_initOk = false;
std::string g_initError;

std::thread g_thread;
bool g_threadStarted = false;
int g_serverFd = -1;
std::string g_socketPath;

void SetError(const std::string& error)
{
    std::lock_guard<std::mutex> lock(g_errMu);
    g_lastError = error;
}

void PushEvent(const UiEvent& event)
{
    std::lock_guard<std::mutex> lock(g_eventMu);
    if (g_events.size() >= 4096)
        g_events.pop_front();
    g_events.push_back(event);
}

void AppendMessage(std::vector<uint8_t>& out, ipc::MsgType type, const void* payload, uint32_t size)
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

void HandleInputEvent(const ipc::InputEvent& in)
{
    UiEvent out{};
    out.type = static_cast<UiEvent::Type>(in.type);
    out.down = in.down != 0;
    out.button = in.button;
    out.vk = in.vk;
    out.evdev = in.evdev;
    out.x = in.x;
    out.y = in.y;
    std::memcpy(out.text, in.text, sizeof(out.text));
    out.text[sizeof(out.text) - 1] = '\0';
    if (out.type == UiEvent::Key)
    {
        if (KeyFilter filter = g_keyFilter.load(std::memory_order_acquire))
        {
            if (filter(out.vk, out.evdev, out.down))
                return;
        }
    }
    PushEvent(out);
}

bool ProcessIncoming(int client, std::vector<uint8_t>& buffer)
{
    uint8_t temp[8192];
    for (;;)
    {
        const ssize_t n = ::recv(client, temp, sizeof(temp), MSG_DONTWAIT);
        if (n > 0)
        {
            buffer.insert(buffer.end(), temp, temp + n);
            continue;
        }
        if (n == 0)
            return false;
        if (errno == EINTR)
            continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK)
            break;
        return false;
    }

    size_t consumed = 0;
    while (buffer.size() - consumed >= sizeof(ipc::Header))
    {
        ipc::Header header{};
        std::memcpy(&header, buffer.data() + consumed, sizeof(header));
        if (header.magic != ipc::kMagic || header.version != ipc::kVersion ||
            header.payloadSize > ipc::kMaxPayload)
            return false;
        const size_t total = sizeof(ipc::Header) + header.payloadSize;
        if (buffer.size() - consumed < total)
            break;
        const uint8_t* payload = buffer.data() + consumed + sizeof(ipc::Header);
        switch (static_cast<ipc::MsgType>(header.type))
        {
        case ipc::MsgType::Hello:
        case ipc::MsgType::Resize:
            if (header.payloadSize >= sizeof(ipc::SizeInfo))
            {
                ipc::SizeInfo info{};
                std::memcpy(&info, payload, sizeof(info));
                if (info.width > 0 && info.height > 0 && info.width <= 16384 && info.height <= 16384)
                {
                    g_width.store(static_cast<uint32_t>(info.width), std::memory_order_relaxed);
                    g_height.store(static_cast<uint32_t>(info.height), std::memory_order_relaxed);
                }
            }
            break;
        case ipc::MsgType::Input:
            if (header.payloadSize >= sizeof(ipc::InputEvent))
            {
                ipc::InputEvent ev{};
                std::memcpy(&ev, payload, sizeof(ev));
                HandleInputEvent(ev);
            }
            break;
        case ipc::MsgType::HideRequest:
            g_hideRequested.store(true, std::memory_order_release);
            break;
        case ipc::MsgType::ClipboardText:
            if (header.payloadSize <= (16u << 20))
                ::kw::port::clipboard_sync_from_ui(
                    std::string(reinterpret_cast<const char*>(payload), header.payloadSize));
            break;
        default:
            break;
        }
        consumed += total;
    }
    if (consumed > 0)
        buffer.erase(buffer.begin(), buffer.begin() + static_cast<long>(consumed));
    return true;
}

void CleanupTextures(uint64_t frame, uint64_t connSerial)
{
    std::lock_guard<std::mutex> lock(g_texMu);
    for (size_t i = 0; i < g_textures.size();)
    {
        Texture* tex = g_textures[i];
        if (tex->released && frame >= tex->releasedAt + 10 && tex->uploadedConn != connSerial)
        {
            delete tex;
            g_textures[i] = g_textures.back();
            g_textures.pop_back();
            continue;
        }
        ++i;
    }
}

bool AppendFrame(std::vector<uint8_t>& out, uint64_t frame, uint32_t width, uint32_t height)
{
    const ImDrawData* dd = ImGui::GetCurrentContext() ? ImGui::GetDrawData() : nullptr;
    if (!dd || dd->TotalVtxCount <= 0 || dd->TotalIdxCount <= 0)
        return true;

    const ImVec2 display_pos = dd->DisplayPos;
    const ImVec2 fb_scale = dd->FramebufferScale;
    const float fb_w = static_cast<float>(width);
    const float fb_h = static_cast<float>(height);

    std::vector<ipc::DrawVertex> vertices;
    std::vector<uint32_t> indices;
    std::vector<ipc::DrawCmd> cmds;
    vertices.reserve(static_cast<size_t>(dd->TotalVtxCount));
    indices.reserve(static_cast<size_t>(dd->TotalIdxCount));

    for (int n = 0; n < dd->CmdListsCount; ++n)
    {
        const ImDrawList* list = dd->CmdLists[n];
        const uint32_t list_base = static_cast<uint32_t>(vertices.size());
        for (int v = 0; v < list->VtxBuffer.Size; ++v)
        {
            const ImDrawVert& src = list->VtxBuffer[v];
            ipc::DrawVertex dst{};
            dst.x = (src.pos.x - display_pos.x) * fb_scale.x;
            dst.y = (src.pos.y - display_pos.y) * fb_scale.y;
            dst.u = src.uv.x;
            dst.v = src.uv.y;
            dst.col = src.col;
            vertices.push_back(dst);
        }
        for (int c = 0; c < list->CmdBuffer.Size; ++c)
        {
            const ImDrawCmd& cmd = list->CmdBuffer[c];
            if (cmd.UserCallback)
                continue;
            if (cmd.ElemCount == 0)
                continue;
            float x0 = (cmd.ClipRect.x - display_pos.x) * fb_scale.x;
            float y0 = (cmd.ClipRect.y - display_pos.y) * fb_scale.y;
            float x1 = (cmd.ClipRect.z - display_pos.x) * fb_scale.x;
            float y1 = (cmd.ClipRect.w - display_pos.y) * fb_scale.y;
            x0 = std::max(x0, 0.0f);
            y0 = std::max(y0, 0.0f);
            x1 = std::min(x1, fb_w);
            y1 = std::min(y1, fb_h);
            if (x1 <= x0 || y1 <= y0)
                continue;
            auto* texture = static_cast<Texture*>(cmd.GetTexID());
            if (!texture || texture->released)
                continue;
            ipc::DrawCmd out{};
            out.elemCount = cmd.ElemCount;
            out.indexOffset = static_cast<uint32_t>(indices.size());
            out.textureId = texture->id;
            out.clipX0 = x0;
            out.clipY0 = y0;
            out.clipX1 = x1;
            out.clipY1 = y1;
            cmds.push_back(out);
            for (unsigned int i = 0; i < cmd.ElemCount; ++i)
            {
                const ImDrawIdx raw = list->IdxBuffer[static_cast<int>(cmd.IdxOffset + i)];
                indices.push_back(list_base + cmd.VtxOffset + static_cast<uint32_t>(raw));
            }
        }
    }
    if (vertices.empty() || indices.empty() || cmds.empty())
        return true;

    const size_t vertexBytes = vertices.size() * sizeof(ipc::DrawVertex);
    const size_t indexBytes = indices.size() * sizeof(uint32_t);
    const size_t cmdBytes = cmds.size() * sizeof(ipc::DrawCmd);
    const size_t payloadSize = sizeof(ipc::FrameHeader) + vertexBytes + indexBytes + cmdBytes;
    if (payloadSize > ipc::kMaxPayload)
    {
        SetError("UI frame exceeds IPC payload limit");
        return true;
    }
    std::vector<uint8_t> payload(payloadSize);
    ipc::FrameHeader fh{};
    fh.frameId = static_cast<uint32_t>(frame);
    fh.width = width;
    fh.height = height;
    fh.vertexCount = static_cast<uint32_t>(vertices.size());
    fh.indexCount = static_cast<uint32_t>(indices.size());
    fh.cmdCount = static_cast<uint32_t>(cmds.size());
    uint8_t* ptr = payload.data();
    std::memcpy(ptr, &fh, sizeof(fh));
    ptr += sizeof(fh);
    std::memcpy(ptr, vertices.data(), vertexBytes);
    ptr += vertexBytes;
    std::memcpy(ptr, indices.data(), indexBytes);
    ptr += indexBytes;
    std::memcpy(ptr, cmds.data(), cmdBytes);
    AppendMessage(out, ipc::MsgType::Frame, payload.data(), static_cast<uint32_t>(payload.size()));
    return true;
}

void SetInitResult(bool ok, const std::string& error)
{
    {
        std::lock_guard<std::mutex> lock(g_initMu);
        g_initDone = true;
        g_initOk = ok;
        g_initError = error;
    }
    g_initCv.notify_all();
}

void UiThread()
{
    g_running.store(true, std::memory_order_release);
    SetInitResult(true, {});

    int client = -1;
    uint64_t connSerial = 0;
    uint64_t nextConnSerial = 1;
    bool lastVisible = false;
    bool visibilityDirty = true;
    std::vector<uint8_t> inBuffer;
    std::vector<uint8_t> outBuffer;
    size_t outOffset = 0;

    auto dropClient = [&]()
    {
        if (client >= 0)
        {
            ::close(client);
            client = -1;
        }
        connSerial = 0;
        g_connected.store(false, std::memory_order_release);
        inBuffer.clear();
        outBuffer.clear();
        outOffset = 0;
        visibilityDirty = true;
        std::lock_guard<std::mutex> lock(g_texMu);
        for (Texture* tex : g_textures)
            tex->uploadedConn = 0;
    };

    while (!g_stop.load(std::memory_order_acquire))
    {
        const auto frameStart = std::chrono::steady_clock::now();
        const uint64_t loop = g_loops.fetch_add(1, std::memory_order_relaxed) + 1;

        pollfd fds[2]{};
        nfds_t count = 0;
        fds[count++] = {g_serverFd, POLLIN, 0};
        int clientIndex = -1;
        if (client >= 0)
        {
            clientIndex = static_cast<int>(count);
            fds[count++] = {client, POLLIN, 0};
        }
        const int ready = ::poll(fds, count, 16);
        if (ready > 0)
        {
            if (fds[0].revents & POLLIN)
            {
                for (;;)
                {
                    const int fd = ::accept(g_serverFd, nullptr, nullptr);
                    if (fd < 0)
                        break;
                    ::fcntl(fd, F_SETFD, FD_CLOEXEC);
                    const int fdFlags = ::fcntl(fd, F_GETFL, 0);
                    if (fdFlags >= 0)
                        ::fcntl(fd, F_SETFL, fdFlags | O_NONBLOCK);
                    dropClient();
                    client = fd;
                    connSerial = nextConnSerial++;
                    g_connected.store(true, std::memory_order_release);
                    g_showRequested.store(true, std::memory_order_release);
                    visibilityDirty = true;
                    {
                        std::lock_guard<std::mutex> lock(g_texMu);
                        for (Texture* tex : g_textures)
                            tex->uploadedConn = 0;
                    }
                }
            }
            if (clientIndex >= 0 && (fds[clientIndex].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL)))
            {
                bool alive = true;
                if (fds[clientIndex].revents & POLLIN)
                    alive = ProcessIncoming(client, inBuffer);
                if (!alive || (fds[clientIndex].revents & (POLLHUP | POLLERR | POLLNVAL)))
                {
                    dropClient();
                    clientIndex = -1;
                }
            }
        }

        const uint32_t width = g_width.load(std::memory_order_relaxed);
        const uint32_t height = g_height.load(std::memory_order_relaxed);
        FrameInfo info;
        info.width = width;
        info.height = height;
        info.imageCount = 2;
        info.format = 0;
        info.srgb = false;
        info.frame = loop;
        FrameCallback callback = g_callback.load(std::memory_order_acquire);
        const bool draw = callback ? callback(info) : false;

        if (client >= 0)
        {
            bool ok = FlushOut(client, outBuffer, outOffset);
            if (ok)
            {
                std::lock_guard<std::mutex> lock(g_cmdMu);
                while (!g_windowCommands.empty())
                {
                    ipc::WindowCommandInfo cmd{};
                    cmd.command = g_windowCommands.front();
                    g_windowCommands.pop_front();
                    AppendMessage(outBuffer, ipc::MsgType::WindowCommand, &cmd, sizeof(cmd));
                }
                while (!g_openFiles.empty())
                {
                    const std::string path = std::move(g_openFiles.front());
                    g_openFiles.pop_front();
                    if (!path.empty() && path.size() <= ipc::kMaxPayload)
                        AppendMessage(outBuffer, ipc::MsgType::OpenFile, path.data(), static_cast<uint32_t>(path.size()));
                }
                while (!g_openUrls.empty())
                {
                    const std::string url = std::move(g_openUrls.front());
                    g_openUrls.pop_front();
                    if (!url.empty() && url.size() <= ipc::kMaxPayload)
                        AppendMessage(outBuffer, ipc::MsgType::OpenUrl, url.data(), static_cast<uint32_t>(url.size()));
                }
                if (g_restartRequested.exchange(false, std::memory_order_acq_rel))
                    AppendMessage(outBuffer, ipc::MsgType::Restart, nullptr, 0);
                if (g_launchInstanceRequested.exchange(false, std::memory_order_acq_rel))
                    AppendMessage(outBuffer, ipc::MsgType::LaunchInstance, nullptr, 0);
                std::string switchTarget;
                if (g_switchInstanceDirty)
                {
                    switchTarget = g_switchInstance;
                    g_switchInstance.clear();
                    g_switchInstanceDirty = false;
                }
                else
                {
                    switchTarget.clear();
                }
                if (!switchTarget.empty() && switchTarget.size() <= 128)
                    AppendMessage(outBuffer, ipc::MsgType::SwitchInstance, switchTarget.data(),
                                  static_cast<uint32_t>(switchTarget.size()));
            }
            if (ok)
            {
                std::string clip;
                bool dirty = false;
                {
                    std::lock_guard<std::mutex> lock(g_clipMu);
                    if (g_clipDirty)
                    {
                        clip = std::move(g_clipPending);
                        g_clipPending.clear();
                        g_clipDirty = false;
                        dirty = true;
                    }
                }
                if (dirty && clip.size() <= ipc::kMaxPayload)
                    AppendMessage(outBuffer, ipc::MsgType::ClipboardSet, clip.data(),
                                  static_cast<uint32_t>(clip.size()));
            }
            if (ok)
            {
                const bool visible = g_visible.load(std::memory_order_acquire);
                if (visibilityDirty || visible != lastVisible)
                {
                    ipc::VisibilityInfo vis{};
                    vis.visible = visible ? 1 : 0;
                    AppendMessage(outBuffer, ipc::MsgType::Visibility, &vis, sizeof(vis));
                    lastVisible = visible;
                    visibilityDirty = false;
                }
            }
            // Only start a new frame batch when the previous one has been
            // handed completely to the kernel; this keeps the module thread
            // non-blocking even if the UI app is slow.
            if (ok && outBuffer.empty())
            {
                std::vector<std::vector<uint8_t>> ops;
                {
                    std::lock_guard<std::mutex> lock(g_texMu);
                    for (Texture* tex : g_textures)
                    {
                        if (tex->released)
                        {
                            if (tex->uploadedConn == connSerial)
                            {
                                std::vector<uint8_t> payload(sizeof(ipc::TextureOp));
                                ipc::TextureOp op{};
                                op.kind = ipc::TextureDestroy;
                                op.id = tex->id;
                                std::memcpy(payload.data(), &op, sizeof(op));
                                ops.push_back(std::move(payload));
                                tex->uploadedConn = 0;
                            }
                        }
                        else if (tex->uploadedConn != connSerial && !tex->pixels.empty())
                        {
                            std::vector<uint8_t> payload(sizeof(ipc::TextureOp) + tex->pixels.size());
                            ipc::TextureOp op{};
                            op.kind = ipc::TextureUpsert;
                            op.id = tex->id;
                            op.width = tex->width;
                            op.height = tex->height;
                            op.dataSize = static_cast<uint32_t>(tex->pixels.size());
                            std::memcpy(payload.data(), &op, sizeof(op));
                            std::memcpy(payload.data() + sizeof(op), tex->pixels.data(), tex->pixels.size());
                            ops.push_back(std::move(payload));
                            tex->uploadedConn = connSerial;
                        }
                    }
                }
                for (auto& payload : ops)
                    AppendMessage(outBuffer, ipc::MsgType::Texture, payload.data(),
                                  static_cast<uint32_t>(payload.size()));
                if (draw && g_visible.load(std::memory_order_acquire))
                {
                    if (!AppendFrame(outBuffer, loop, width, height))
                        ok = false;
                    else if (outBuffer.size() > ipc::kMaxPayload)
                        ok = false;
                    else
                        g_drawn.fetch_add(1, std::memory_order_relaxed);
                }
                if (ok)
                    ok = FlushOut(client, outBuffer, outOffset);
            }
            if (!ok || outBuffer.size() > ipc::kMaxPayload * 2)
                dropClient();
        }

        CleanupTextures(loop, connSerial);
        const auto elapsed = std::chrono::steady_clock::now() - frameStart;
        if (elapsed < std::chrono::milliseconds(16))
            std::this_thread::sleep_for(std::chrono::milliseconds(16) - elapsed);
    }

    dropClient();
    if (g_serverFd >= 0)
    {
        ::close(g_serverFd);
        g_serverFd = -1;
    }
    if (!g_socketPath.empty())
    {
        ::unlink(g_socketPath.c_str());
        g_socketPath.clear();
    }
    g_running.store(false, std::memory_order_release);
}
} // namespace

void set_frame_callback(FrameCallback callback)
{
    g_callback.store(callback, std::memory_order_release);
}

bool start(std::string* error)
{
    std::unique_lock<std::mutex> lock(g_initMu);
    if (g_threadStarted)
        return g_initOk;
    g_stop.store(false, std::memory_order_release);
    g_initDone = false;
    g_initOk = false;
    g_initError.clear();

    const std::string dir = ::kw::port::data_dir();
    ::kw::port::make_dirs(dir);
    const std::string path =
        ::kw::port::instance_registry::UiSocketPath(dir, ::kw::port::instance_registry::CurrentInstanceId());
    struct sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    if (path.size() >= sizeof(addr.sun_path))
    {
        const std::string err = "UI socket path too long: " + path;
        SetError(err);
        if (error)
            *error = err;
        return false;
    }
    ::unlink(path.c_str());
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
    {
        const std::string err = std::string("socket: ") + std::strerror(errno);
        SetError(err);
        if (error)
            *error = err;
        return false;
    }
    std::strncpy(addr.sun_path, path.c_str(), sizeof(addr.sun_path) - 1);
    if (::bind(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) != 0)
    {
        const std::string err = "bind " + path + ": " + std::strerror(errno);
        ::close(fd);
        SetError(err);
        if (error)
            *error = err;
        return false;
    }
    ::chmod(path.c_str(), 0600);
    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags >= 0)
        ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    if (::listen(fd, 4) != 0)
    {
        const std::string err = std::string("listen: ") + std::strerror(errno);
        ::close(fd);
        SetError(err);
        if (error)
            *error = err;
        return false;
    }
    g_serverFd = fd;
    g_socketPath = path;
    g_threadStarted = true;
    g_thread = std::thread(UiThread);
    g_initCv.wait_for(lock, std::chrono::seconds(2), [] { return g_initDone; });
    if (!g_initDone)
    {
        const std::string err = "timed out starting UI bridge thread";
        if (error)
            *error = err;
        return false;
    }
    if (!g_initOk)
    {
        if (error)
            *error = g_initError;
        return false;
    }
    return true;
}

void shutdown()
{
    g_stop.store(true, std::memory_order_release);
    if (g_thread.joinable())
        g_thread.join();
    g_threadStarted = false;
}

bool running()
{
    return g_running.load(std::memory_order_acquire);
}

void new_frame()
{
    ImGuiIO& io = ImGui::GetIO();
    io.BackendRendererName = "kittenware_ipc_bridge";
    io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;
    if (!g_fontTexture || g_fontsDirty.exchange(false) || !io.Fonts->IsBuilt() || io.Fonts->TexID != g_fontTexture)
    {
        unsigned char* pixels = nullptr;
        int width = 0, height = 0;
        io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
        void* old = g_fontTexture;
        g_fontTexture = pixels && width > 0 && height > 0
                            ? create_texture(pixels, static_cast<uint32_t>(width), static_cast<uint32_t>(height))
                            : nullptr;
        io.Fonts->SetTexID(g_fontTexture);
        if (old)
            release_texture(old);
    }
}

void invalidate_fonts()
{
    g_fontsDirty.store(true, std::memory_order_release);
}

void* create_texture(const void* rgba, uint32_t width, uint32_t height)
{
    if (!rgba || width == 0 || height == 0 || width > 16384 || height > 16384)
        return nullptr;
    auto* texture = new Texture;
    texture->id = g_nextTextureId.fetch_add(1, std::memory_order_relaxed);
    texture->width = width;
    texture->height = height;
    const size_t bytes = static_cast<size_t>(width) * height * 4;
    texture->pixels.assign(static_cast<const uint8_t*>(rgba), static_cast<const uint8_t*>(rgba) + bytes);
    std::lock_guard<std::mutex> lock(g_texMu);
    g_textures.push_back(texture);
    return texture;
}

void release_texture(void* handle)
{
    if (!handle)
        return;
    std::lock_guard<std::mutex> lock(g_texMu);
    for (Texture* texture : g_textures)
    {
        if (texture == handle && !texture->released)
        {
            texture->released = true;
            texture->releasedAt = g_loops.load(std::memory_order_relaxed);
            texture->pixels.clear();
            texture->pixels.shrink_to_fit();
            return;
        }
    }
}

Stats stats()
{
    Stats s;
    s.running = g_running.load(std::memory_order_acquire);
    s.visible = g_visible.load(std::memory_order_acquire);
    s.connected = g_connected.load(std::memory_order_acquire);
    s.frames = g_drawn.load(std::memory_order_relaxed);
    const uint64_t loops = g_loops.load(std::memory_order_relaxed);
    s.skipped = loops > s.frames ? loops - s.frames : 0;
    s.width = g_width.load(std::memory_order_relaxed);
    s.height = g_height.load(std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(g_errMu);
    s.lastError = g_lastError;
    return s;
}

void set_window_visible(bool visible)
{
    g_visible.store(visible, std::memory_order_release);
}

bool window_visible()
{
    return g_visible.load(std::memory_order_acquire);
}

bool consume_hide_request()
{
    return g_hideRequested.exchange(false, std::memory_order_acq_rel);
}

bool consume_show_request()
{
    return g_showRequested.exchange(false, std::memory_order_acq_rel);
}

void request_window_command(uint8_t command)
{
    std::lock_guard<std::mutex> lock(g_cmdMu);
    if (g_windowCommands.size() < 32)
        g_windowCommands.push_back(command);
}

void set_clipboard_text(const std::string& utf8)
{
    std::lock_guard<std::mutex> lock(g_clipMu);
    g_clipPending = utf8;
    g_clipDirty = true;
}

void open_file(const std::string& path)
{
    if (path.empty())
        return;
    std::lock_guard<std::mutex> lock(g_cmdMu);
    if (g_openFiles.size() < 16)
        g_openFiles.push_back(path);
}

void open_url(const std::string& url)
{
    if (url.empty())
        return;
    std::lock_guard<std::mutex> lock(g_cmdMu);
    if (g_openUrls.size() < 16)
        g_openUrls.push_back(url);
}

void request_restart()
{
    g_restartRequested.store(true, std::memory_order_release);
}

void request_switch_instance(const std::string& instanceId)
{
    if (instanceId.empty() || instanceId.size() > 128)
        return;
    std::lock_guard<std::mutex> lock(g_cmdMu);
    g_switchInstance = instanceId;
    g_switchInstanceDirty = true;
}

void request_new_instance()
{
    g_launchInstanceRequested.store(true, std::memory_order_release);
}

bool poll_ui_event(UiEvent& out)
{
    std::lock_guard<std::mutex> lock(g_eventMu);
    if (g_events.empty())
        return false;
    out = g_events.front();
    g_events.pop_front();
    return true;
}

void set_key_filter(KeyFilter filter)
{
    g_keyFilter.store(filter, std::memory_order_release);
}

std::string describe()
{
    Stats s = stats();
    char buffer[256];
    std::snprintf(buffer, sizeof(buffer), "running=%d connected=%d visible=%d %ux%u frames=%llu skipped=%llu err='%s'",
                  s.running, s.connected, s.visible, s.width, s.height,
                  static_cast<unsigned long long>(s.frames), static_cast<unsigned long long>(s.skipped),
                  s.lastError.c_str());
    return buffer;
}
} // namespace kw::port::standalone_ui
