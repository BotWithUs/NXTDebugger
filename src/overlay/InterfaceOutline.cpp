#include "overlay/InterfaceOutline.h"

#include "rpc/MsgPack.h"

#include <cmath>

namespace nxtdbg::overlay
{

namespace
{

constexpr float kMinLabelW = 36.0f;
constexpr float kMinLabelH = 14.0f;

// Multiplies before dividing, so an edge at the full layout size lands exactly on
// the client size. The int64 unit and the double hold any int32 input.
float EdgeToPixel(int64_t unit, int client, int32_t layout)
{
    const double pixel = static_cast<double>(unit) * client / layout;
    return static_cast<float>(std::floor(pixel + 0.5));
}

bool HasVisibleNode(const app::InterfaceView &v)
{
    for (const app::OverlayBox &b : v.boxes)
    {
        if (b.hidden != 1)
        {
            return true;
        }
    }
    return false;
}

bool IsPositiveInt32(int64_t value)
{
    return value > 0 && value <= INT32_MAX;
}

}

bool IsUsable(const app::LayoutSize &layout)
{
    return layout.w > 0 && layout.h > 0;
}

app::LayoutSize DecodeLayoutSize(const uint8_t *reply, size_t replyLen)
{
    using nxt::rpc::msgpack::StrEq;
    int64_t iface = -1;
    int64_t w     = 0;
    int64_t h     = 0;
    nxt::rpc::msgpack::Reader r(reply, replyLen);
    const bool isDecoded = nxt::rpc::msgpack::ForEachParam(
        r, [&](const char *key, uint32_t keyLen, nxt::rpc::msgpack::Reader &value)
        {
            if (StrEq(key, keyLen, "iface"))
            {
                return value.ReadInt(iface);
            }
            if (StrEq(key, keyLen, "w"))
            {
                return value.ReadInt(w);
            }
            if (StrEq(key, keyLen, "h"))
            {
                return value.ReadInt(h);
            }
            return false;
        });
    if (!isDecoded || iface < 0 || !IsPositiveInt32(w) || !IsPositiveInt32(h))
    {
        return {};
    }
    return { static_cast<int32_t>(w), static_cast<int32_t>(h) };
}

bool ToClientPixels(const app::OverlayBox &box, const app::LayoutSize &layout,
                    int clientW, int clientH, PixelRect &outRect)
{
    if (!IsUsable(layout) || clientW <= 0 || clientH <= 0)
    {
        return false;
    }
    const int64_t left = box.x;
    const int64_t top  = box.y;
    outRect.left   = EdgeToPixel(left, clientW, layout.w);
    outRect.top    = EdgeToPixel(top, clientH, layout.h);
    outRect.right  = EdgeToPixel(left + box.w, clientW, layout.w);
    outRect.bottom = EdgeToPixel(top + box.h, clientH, layout.h);
    return true;
}

bool HasRoomForLabel(const PixelRect &rect)
{
    return rect.right - rect.left >= kMinLabelW && rect.bottom - rect.top >= kMinLabelH;
}

bool HasVisibleBoxes(const app::InterfaceView &v)
{
    return IsUsable(v.layout) && HasVisibleNode(v);
}

const char *NothingToDrawReason(const app::InterfaceView &v)
{
    if (HasVisibleBoxes(v))
    {
        return nullptr;
    }
    if (v.iface < 0)
    {
        return "Nothing to draw: select an interface in the Interfaces panel.";
    }
    if (v.treeIface != v.iface)
    {
        return "Nothing to draw: the interface's component tree could not be read, or has not "
               "been read yet. Each refresh in the Interfaces panel reads it again.";
    }
    if (!HasVisibleNode(v))
    {
        return "Nothing to draw: the interface has no visible components.";
    }
    return "Nothing to draw: the size of the game's root interface could not be read, "
           "so the boxes cannot be placed. Each refresh of the component tree reads it again.";
}

}
