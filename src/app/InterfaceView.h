#pragma once
#include <cstdint>
#include <vector>

namespace nxtdbg::app
{

// One component's box, in INTERFACE UNITS as the agent reports them: absolute,
// from the root interface's top-left. Not pixels -- the two differ whenever the
// game's UI is scaled, and overlay::ToClientPixels converts at draw time.
// Published by the Interfaces panel from the component tree it already fetched
// over RPC, reset by the agent frame on a pid change, and consumed read-only by
// the transparent OverlayWindow. Mirrors only the box-relevant fields of the
// panel's internal Comp, not its full identity/content set.
struct OverlayBox
{
    int32_t x        = 0;
    int32_t y        = 0;
    int32_t w        = 0;
    int32_t h        = 0;
    int32_t category = 0;    // WireCategory, drives the outline style
    int32_t comp     = -1;   // component id — label + hover match
    int32_t sub      = -1;   // sub-component index (-1 top-level); paired with comp
    int32_t hidden   = -1;   // -1 unsupported (treat visible) / 0 visible / 1 hidden
    char    label[48] = {};  // precomputed "<comp>[\xC2\xB7<sub>] <Category>"
};

// The root interface's size in interface units, which the game stretches over its
// whole client area. Zero until read; the boxes cannot be placed without it.
struct LayoutSize
{
    int32_t w = 0;
    int32_t h = 0;
};

// Shared view-model of the currently selected interface. The Interfaces panel
// rewrites it every frame it draws; the overlay renders whatever is here. This
// is the whole data path between the two — the overlay opens no pipe and issues
// no RPC, it just paints the tree the panel already has. `rev` bumps on each
// rewrite so a consumer can cheaply tell fresh from stale.
struct InterfaceView
{
    int32_t                 iface      = -1;
    int32_t                 treeIface  = -1;    // whose tree the last fetch read, -1 if it failed
    std::vector<OverlayBox> boxes;
    LayoutSize              layout;             // read with the tree `boxes` came from
    int32_t                 hoverComp  = -1;    // picked/selected comp id, -1 if none
    int32_t                 hoverSub   = -1;    // its sub index (paired with hoverComp)
    bool                    pickActive = false;
    uint64_t                rev        = 0;
};

}
