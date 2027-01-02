#pragma once
#include <cstddef>

#include <cstdint>

namespace kw::port::ui_ipc
{
constexpr uint32_t kMagic = 0x55575652u; // "RVWU" little-endian
constexpr uint16_t kVersion = 1;
constexpr size_t kHeaderSize = 12;
constexpr uint32_t kMaxPayload = 64u * 1024u * 1024u;

enum class MsgType : uint16_t
{
    Hello = 1,       // UI app -> module: window pixel size
    Resize = 2,      // UI app -> module: window pixel size changed
    Input = 3,       // UI app -> module: UiInput
    HideRequest = 4, // UI app -> module: user closed/hid the window
    Frame = 5,       // module -> UI app: draw frame + texture ops
    Visibility = 6,  // module -> UI app: show/hide the window
    WindowCommand = 7, // module -> UI app: minimize/maximize/close
    Texture = 8,     // module -> UI app: create/update/destroy a texture
    ClipboardSet = 9, // module -> UI app: set the system clipboard (UTF-8)
    ClipboardText = 10, // UI app -> module: clipboard contents for paste (UTF-8)
    OpenFile = 11, // module -> UI app: open a local file with the desktop default handler (UTF-8 path)
    OpenUrl = 12, // module -> UI app: open an http(s) URL in the default browser
    Restart = 13, // module -> UI app: restart Sober and the kittenware UI
    SwitchInstance = 14, // module -> UI app: connect to another instance id (UTF-8)
    LaunchInstance = 15 // module -> UI app: launch a new Sober instance
};

enum InputType : uint8_t
{
    InputMouseMove = 0,
    InputMouseButton = 1,
    InputWheel = 2,
    InputKey = 3,
    InputText = 4,
    InputFocus = 5,
    InputPointerLeave = 6
};

enum WindowCommand : uint8_t
{
    WindowMinimize = 1,
    WindowMaximizeToggle = 2,
    WindowClose = 3,
    WindowFocus = 4
};

enum TextureOpKind : uint8_t
{
    TextureUpsert = 1,
    TextureDestroy = 2
};

#pragma pack(push, 1)
struct Header
{
    uint32_t magic;
    uint16_t version;
    uint16_t type;
    uint32_t payloadSize;
};

struct SizeInfo
{
    int32_t width;
    int32_t height;
};

struct InputEvent
{
    uint8_t type;
    uint8_t down;
    uint8_t button;
    uint8_t pad;
    uint32_t vk;
    uint32_t evdev;
    float x;
    float y;
    char text[32];
};

struct VisibilityInfo
{
    uint8_t visible;
};

struct WindowCommandInfo
{
    uint8_t command;
};

struct TextureOp
{
    uint8_t kind;
    uint8_t pad[3];
    uint32_t id;
    uint32_t width;
    uint32_t height;
    uint32_t dataSize;
};

struct DrawVertex
{
    float x, y;
    float u, v;
    uint32_t col;
};

struct DrawCmd
{
    uint32_t elemCount;
    uint32_t indexOffset;
    uint32_t textureId;
    float clipX0, clipY0, clipX1, clipY1;
};

struct FrameHeader
{
    uint32_t frameId;
    uint32_t width;
    uint32_t height;
    uint32_t vertexCount;
    uint32_t indexCount;
    uint32_t cmdCount;
    uint32_t textureOpCount;
    uint32_t reserved;
};
#pragma pack(pop)
} // namespace kw::port::ui_ipc
