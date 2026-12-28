#pragma once
#include "app/InterfaceView.h"

#include <cstddef>
#include <cstdint>

// The interface overlay's decisions that need neither ImGui nor Win32, kept
// apart so tests/InterfaceOutlineTests.cpp can drive the code the overlay runs.
namespace nxtdbg::overlay
{

// One outline in the game's client pixels, on whole pixels.
struct PixelRect
{
    float left   = 0.0f;
    float top    = 0.0f;
    float right  = 0.0f;
    float bottom = 0.0f;
};

bool IsUsable(const app::LayoutSize &layout);

// The layout size from a get_component reply for component 0 of the root
// interface. An unusable size when the reply is not-found (iface -1), does not
// decode, or carries no positive int32 w and h.
app::LayoutSize DecodeLayoutSize(const uint8_t *reply, size_t replyLen);

// Interface units to client pixels: pixel = unit * client / layout, each axis by
// its own ratio. Both edges are converted, not an origin and a size, so boxes
// that touch in the layout share an edge on screen. Returns false, leaving
// outRect alone, when either size is unusable: an unscaled box would be wrong.
bool ToClientPixels(const app::OverlayBox &box, const app::LayoutSize &layout,
                    int clientW, int clientH, PixelRect &outRect);

// Big enough on screen to carry its label without burying the component.
bool HasRoomForLabel(const PixelRect &rect);

// Anything to paint: a known layout size and at least one visible box. The
// overlay window is created only once this holds and is hidden whenever it does
// not; the overlay draws no text of its own.
bool HasVisibleBoxes(const app::InterfaceView &v);

// Why HasVisibleBoxes is false, for the Layers panel; nullptr when it is true.
const char *NothingToDrawReason(const app::InterfaceView &v);

}
