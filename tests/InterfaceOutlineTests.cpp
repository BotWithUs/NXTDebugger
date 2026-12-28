// Interface overlay tests: src/overlay/InterfaceOutline.cpp, the functions the
// overlay window, the Interfaces panel and the Layers panel call. Expected
// pixels are written out, not computed.

#include "overlay/InterfaceOutline.h"
#include "rpc/MsgPack.h"
#include "support/Check.h"

#include <climits>
#include <cstdint>
#include <string>
#include <vector>

namespace
{

using nxt::rpc::msgpack::Writer;
using nxtdbg::app::InterfaceView;
using nxtdbg::app::LayoutSize;
using nxtdbg::app::OverlayBox;
using nxtdbg::overlay::DecodeLayoutSize;
using nxtdbg::overlay::HasRoomForLabel;
using nxtdbg::overlay::HasVisibleBoxes;
using nxtdbg::overlay::NothingToDrawReason;
using nxtdbg::overlay::PixelRect;
using nxtdbg::overlay::ToClientPixels;
using test::CheckEq;
using test::CheckStr;
using test::CheckTrue;

OverlayBox Box(int32_t x, int32_t y, int32_t w, int32_t h)
{
    OverlayBox b;
    b.x = x;
    b.y = y;
    b.w = w;
    b.h = h;
    return b;
}

// "left,top,right,bottom", or "refused".
std::string Drawn(const OverlayBox &b, LayoutSize layout, int clientW, int clientH)
{
    PixelRect r;
    if (!ToClientPixels(b, layout, clientW, clientH, r))
    {
        return "refused";
    }
    char buf[256];
    std::snprintf(buf, sizeof(buf), "%.0f,%.0f,%.0f,%.0f", r.left, r.top, r.right, r.bottom);
    return buf;
}

// --- conversion ------------------------------------------------------------------

void TestUnscaled()
{
    CheckStr("scale 1.0 keeps the rect", Drawn(Box(10, 20, 30, 40), { 1280, 720 }, 1280, 720),
             "10,20,40,60");
}

void TestScaledUp()
{
    const LayoutSize layout{ 1067, 600 };
    CheckStr("1280x720 over 1067x600", Drawn(Box(800, 450, 100, 50), layout, 1280, 720),
             "960,540,1080,600");
    CheckStr("bottom right corner", Drawn(Box(1000, 570, 67, 30), layout, 1280, 720),
             "1200,684,1280,720");
}

void TestUnevenAxes()
{
    CheckStr("x doubled, y tripled", Drawn(Box(10, 10, 20, 20), { 500, 200 }, 1000, 600),
             "20,30,60,90");
    CheckStr("x halved, y doubled", Drawn(Box(100, 50, 40, 25), { 800, 300 }, 400, 600),
             "50,100,70,150");
}

void TestEdges()
{
    const LayoutSize layout{ 1067, 600 };
    CheckStr("root box covers the client", Drawn(Box(0, 0, 1067, 600), layout, 1280, 720),
             "0,0,1280,720");
    CheckStr("root box on a 4K client", Drawn(Box(0, 0, 1707, 960), { 1707, 960 }, 3840, 2160),
             "0,0,3840,2160");
    CheckStr("negative origin", Drawn(Box(-100, -50, 200, 100), layout, 1280, 720),
             "-120,-60,120,60");
    CheckStr("zero size stays zero", Drawn(Box(100, 100, 0, 0), layout, 1280, 720),
             "120,120,120,120");
}

// Rounding an origin and a size on their own would open 1 px gaps in this row.
void TestNeighboursShareAnEdge()
{
    const LayoutSize layout{ 1067, 600 };
    int gaps = 0;
    int converted = 0;
    for (int32_t x = -7; x < 1067; x += 7)
    {
        PixelRect a;
        PixelRect b;
        if (ToClientPixels(Box(x, x, 7, 7), layout, 1280, 720, a)
            && ToClientPixels(Box(x + 7, x + 7, 7, 7), layout, 1280, 720, b))
        {
            ++converted;
            gaps += (a.right != b.left || a.bottom != b.top) ? 1 : 0;
        }
    }
    CheckEq("neighbours converted", converted, 154);
    CheckEq("neighbours with a gap or overlap", gaps, 0);
    CheckStr("each edge rounds on its own", Drawn(Box(7, 7, 7, 7), layout, 1280, 720), "8,8,17,17");
}

void TestInt32Extremes()
{
    CheckStr("far edges pass int32", Drawn(Box(INT_MAX, INT_MAX, INT_MAX, INT_MAX), { 1, 1 }, 1, 1),
             "2147483648,2147483648,4294967296,4294967296");
    CheckStr("far negative edges pass int32",
             Drawn(Box(INT_MIN, INT_MIN, INT_MIN, INT_MIN), { 1, 1 }, 1, 1),
             "-2147483648,-2147483648,-4294967296,-4294967296");
    CheckStr("largest product",
             Drawn(Box(INT_MIN, 0, 0, 0), { 1, 1 }, INT_MAX, INT_MAX),
             "-4611686018427387904,0,-4611686018427387904,0");
    CheckStr("largest layout",
             Drawn(Box(0, 0, INT_MAX, INT_MAX), { INT_MAX, INT_MAX }, 1280, 720), "0,0,1280,720");
}

void TestUnusableSizes()
{
    const OverlayBox b = Box(10, 20, 30, 40);
    CheckStr("layout never read", Drawn(b, {}, 1280, 720), "refused");
    CheckStr("layout width 0", Drawn(b, { 0, 600 }, 1280, 720), "refused");
    CheckStr("layout height 0", Drawn(b, { 1067, 0 }, 1280, 720), "refused");
    CheckStr("layout width negative", Drawn(b, { -1067, 600 }, 1280, 720), "refused");
    CheckStr("layout height negative", Drawn(b, { 1067, INT_MIN }, 1280, 720), "refused");
    CheckStr("client width 0", Drawn(b, { 1067, 600 }, 0, 720), "refused");
    CheckStr("client height 0", Drawn(b, { 1067, 600 }, 1280, 0), "refused");
    CheckStr("client size negative", Drawn(b, { 1067, 600 }, -1280, -720), "refused");
}

// 30x12 units: too small as units, big enough once drawn at 1.2.
void TestLabelRoom()
{
    PixelRect r;
    CheckTrue("scaled box converts", ToClientPixels(Box(0, 0, 30, 12), { 1067, 600 }, 1280, 720, r));
    CheckTrue("30x12 units drawn at 1.2 has room", HasRoomForLabel(r));
    CheckTrue("unscaled box converts", ToClientPixels(Box(0, 0, 30, 12), { 1280, 720 }, 1280, 720, r));
    CheckEq("30x12 units drawn at 1.0 has none", HasRoomForLabel(r), 0);
    CheckTrue("36x14 px has room", HasRoomForLabel({ 0, 0, 36, 14 }));
    CheckEq("35 px wide has none", HasRoomForLabel({ 0, 0, 35, 14 }), 0);
    CheckEq("13 px high has none", HasRoomForLabel({ 0, 0, 36, 13 }), 0);
}

// --- the layout size reply -------------------------------------------------------

struct Field
{
    const char *key;
    int64_t     value;
};

std::string Decoded(const std::vector<uint8_t> &reply)
{
    const LayoutSize size = DecodeLayoutSize(reply.data(), reply.size());
    return std::to_string(size.w) + "x" + std::to_string(size.h);
}

// A component map with a text and a list among the ints, as the agent sends.
std::vector<uint8_t> Reply(const std::vector<Field> &fields)
{
    std::vector<uint8_t> buf(256);
    Writer w(buf.data(), buf.size());
    w.WriteMapHeader(static_cast<uint32_t>(fields.size() + 2));
    w.WriteCStr("text");
    w.WriteCStr("w");
    w.WriteCStr("triggers");
    w.WriteArrayHeader(1);
    w.WriteInt(7);
    for (const Field &f : fields)
    {
        w.WriteCStr(f.key);
        w.WriteInt(f.value);
    }
    buf.resize(w.BytesWritten());
    return buf;
}

void TestLayoutReply()
{
    CheckStr("a found component", Decoded(Reply({ { "iface", 1477 }, { "comp", 0 }, { "x", 3 },
             { "w", 1067 }, { "h", 600 }, { "raw_w", 5 }, { "raw_h", 6 } })), "1067x600");
    CheckStr("not found", Decoded(Reply({ { "iface", -1 }, { "w", 1067 }, { "h", 600 } })), "0x0");
    CheckStr("no iface key", Decoded(Reply({ { "w", 1067 }, { "h", 600 } })), "0x0");
    CheckStr("no width", Decoded(Reply({ { "iface", 1477 }, { "h", 600 } })), "0x0");
    CheckStr("no height", Decoded(Reply({ { "iface", 1477 }, { "w", 1067 } })), "0x0");
    CheckStr("zero width", Decoded(Reply({ { "iface", 1477 }, { "w", 0 }, { "h", 600 } })), "0x0");
    CheckStr("negative height", Decoded(Reply({ { "iface", 1477 }, { "w", 1067 }, { "h", -600 } })),
             "0x0");
    CheckStr("width past int32 is not wrapped",
             Decoded(Reply({ { "iface", 1477 }, { "w", 4294967296LL + 1067 }, { "h", 600 } })), "0x0");
}

void TestLayoutReplyMalformed()
{
    CheckStr("empty reply", Decoded({}), "0x0");
    CheckStr("not a map", Decoded({ 0x01 }), "0x0");
    std::vector<uint8_t> cut = Reply({ { "w", 1067 }, { "h", 600 }, { "iface", 1477 } });
    CheckStr("the whole reply", Decoded(cut), "1067x600");
    cut.pop_back();
    CheckStr("cut in the last value", Decoded(cut), "0x0");
    std::vector<uint8_t> cutLater =
        Reply({ { "iface", 1477 }, { "w", 1067 }, { "h", 600 }, { "x", 3 } });
    CheckStr("the whole reply, size not last", Decoded(cutLater), "1067x600");
    cutLater.pop_back();
    CheckStr("cut after a complete size", Decoded(cutLater), "0x0");
    // {iface: 5, w: "x", h: 6}
    CheckStr("width is a string", Decoded({ 0x83, 0xA5, 'i', 'f', 'a', 'c', 'e', 0x05,
             0xA1, 'w', 0xA1, 'x', 0xA1, 'h', 0x06 }), "0x0");
}

// --- what counts as drawable -----------------------------------------------------

std::string Reason(const InterfaceView &v)
{
    const char *reason = NothingToDrawReason(v);
    return reason ? std::string(reason).substr(0, 40) : "(draws)";
}

void TestDrawable()
{
    InterfaceView v;
    CheckEq("nothing selected", HasVisibleBoxes(v), 0);
    CheckStr("  reason", Reason(v), "Nothing to draw: select an interface in ");

    v.iface     = 1473;
    v.treeIface = 1473;
    v.layout    = { 1067, 600 };
    v.boxes     = { Box(0, 0, 10, 10) };
    v.boxes[0].hidden = 1;
    CheckEq("only a hidden box", HasVisibleBoxes(v), 0);
    CheckStr("  reason", Reason(v), "Nothing to draw: the interface has no vi");

    v.boxes.push_back(Box(0, 0, 10, 10));
    CheckTrue("a visible box and a layout size", HasVisibleBoxes(v));
    CheckStr("  reason", Reason(v), "(draws)");

    v.layout = {};
    CheckEq("a visible box, layout size unknown", HasVisibleBoxes(v), 0);
    CheckStr("  reason", Reason(v), "Nothing to draw: the size of the game's ");
}

// The view as the Interfaces panel publishes it after each outcome of a fetch.
void TestTreeNotRead()
{
    constexpr const char *kNotRead   = "Nothing to draw: the interface's compone";
    constexpr const char *kNoVisible = "Nothing to draw: the interface has no vi";

    InterfaceView v;
    v.iface = 1473;
    CheckStr("failed fetch, no nodes", Reason(v), kNotRead);

    v.treeIface = 1473;
    CheckStr("read, and really empty", Reason(v), kNoVisible);

    v.iface = 1464;
    CheckStr("new selection, only the old interface's tree read", Reason(v), kNotRead);

    // With no connection the panel keeps listing the last tree.
    v.iface     = 1473;
    v.treeIface = -1;
    v.boxes     = { Box(0, 0, 10, 10) };
    CheckStr("failed fetch, old nodes kept", Reason(v), kNotRead);

    v.iface = -1;
    CheckStr("selection cleared", Reason(v), "Nothing to draw: select an interface in ");
}

}

int main()
{
    return test::RunTests({
        { "unscaled", TestUnscaled },
        { "scaled up", TestScaledUp },
        { "uneven axes", TestUnevenAxes },
        { "edges", TestEdges },
        { "neighbours share an edge", TestNeighboursShareAnEdge },
        { "int32 extremes", TestInt32Extremes },
        { "unusable sizes", TestUnusableSizes },
        { "label room", TestLabelRoom },
        { "layout reply", TestLayoutReply },
        { "malformed layout reply", TestLayoutReplyMalformed },
        { "drawable", TestDrawable },
        { "tree not read", TestTreeNotRead },
    });
}
