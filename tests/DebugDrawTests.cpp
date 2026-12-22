// Debug Draw tests: the panel's pure half (src/panels/DebugDrawLogic.cpp) and
// the reply renderer it shows results with (rpc::ValueToText) -- its nesting
// bound, and that a truncated reply ends the walk.
//
// Same no-framework shape as LayerTests.cpp: each CHECK prints what it compared
// and the exit code is the failure count. Expected values are written out.

#include "panels/DebugDrawLogic.h"

#include "rpc/DrawParams.h"
#include "rpc/MsgPack.h"

#include <climits>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace
{

namespace dd = nxtdbg::panels;
using nxt::rpc::msgpack::Reader;
using nxt::rpc::msgpack::Writer;
using nxtdbg::rpc::ValueToText;

int failures = 0;

void CheckEq(const char *what, long long got, long long want)
{
    const bool isOk = got == want;
    std::printf("%s  %-52s got %lld, want %lld\n", isOk ? "PASS" : "FAIL", what, got, want);
    if (!isOk)
    {
        ++failures;
    }
}

void CheckStr(const char *what, const std::string &got, const std::string &want)
{
    const bool isOk = got == want;
    std::printf("%s  %-52s got \"%.160s\", want \"%.160s\"\n", isOk ? "PASS" : "FAIL", what,
                got.c_str(), want.c_str());
    if (!isOk)
    {
        ++failures;
    }
}

std::string Repeat(const char *s, int times)
{
    std::string out;
    for (int i = 0; i < times; ++i)
    {
        out.append(s);
    }
    return out;
}

// --- batch ---------------------------------------------------------------------

void TestBatchOffset()
{
    CheckEq("screen stride is pixels", dd::BatchOffsetX(false, 3, 24, 1), 72);
    CheckEq("world stride is whole tiles", dd::BatchOffsetX(true, 3, 24, 1), 768);
    CheckEq("world stride of 2 tiles", dd::BatchOffsetX(true, 1, 24, 2), 512);
    CheckEq("item 0 stays put", dd::BatchOffsetX(true, 0, 24, 64), 0);
    CheckEq("screen offset past int32", dd::BatchOffsetX(false, 299, INT_MAX, 1), 642097610453LL);
    CheckEq("world offset past int32", dd::BatchOffsetX(true, 299, 0, INT_MAX), 164376988275968LL);
}

void TestBatchClamps()
{
    CheckEq("count 0 becomes 1", dd::ClampBatchCount(0), 1);
    CheckEq("negative count becomes 1", dd::ClampBatchCount(INT_MIN), 1);
    CheckEq("count over the wire cap is kept", dd::ClampBatchCount(300), 300);
    CheckEq("count over the panel's cap is cut", dd::ClampBatchCount(INT_MAX), 300);
    CheckEq("index inside the batch is kept", dd::ClampCorruptIndex(4, 8), 4);
    CheckEq("index follows a shrinking batch", dd::ClampCorruptIndex(7, 3), 2);
    CheckEq("negative index becomes 0", dd::ClampCorruptIndex(-5, 8), 0);
    CheckEq("index with an empty batch is 0", dd::ClampCorruptIndex(4, 0), 0);
    CheckEq("index with a negative batch is 0", dd::ClampCorruptIndex(4, INT_MIN), 0);
}

int CorruptedAfterCount(dd::BatchForm &ioForm, int itemCount)
{
    ioForm.itemCount = itemCount;
    dd::ApplyBatchCountLimits(ioForm);
    return dd::EffectiveCorruptIndex(ioForm);
}

// Typing "20" over 8 passes through 2; the chosen index has to survive that.
void TestCorruptIndexSurvivesCount()
{
    dd::BatchForm form;
    form.corruptIndex = 4;
    CheckEq("count 8 corrupts the chosen item", CorruptedAfterCount(form, 8), 4);
    CheckEq("count 2 corrupts the last item", CorruptedAfterCount(form, 2), 1);
    CheckEq("count 20 corrupts the chosen item again", CorruptedAfterCount(form, 20), 4);
    CheckEq("count 0 is safe", CorruptedAfterCount(form, 0), 0);
    CheckEq("  and sends one item", form.itemCount, 1);
}

void TestTtlHint()
{
    CheckEq("ttl 0 has no hint", dd::TtlHint(0) != nullptr, 0);
    CheckEq("ttl 3000 has no hint", dd::TtlHint(3000) != nullptr, 0);
    CheckEq("ttl -1 has a hint", dd::TtlHint(-1) != nullptr, 1);
    CheckEq("ttl -5000 has the same hint", dd::TtlHint(-5000) == dd::TtlHint(-1), 1);
}

// --- the two `dropped` numbers -------------------------------------------------

std::vector<uint8_t> BatchReply()
{
    std::vector<uint8_t> buf(256);
    Writer w(buf.data(), buf.size());
    w.WriteMapHeader(3);
    w.WriteCStr("count");
    w.WriteInt(3);
    w.WriteCStr("dropped");
    w.WriteInt(2);
    w.WriteCStr("error");
    w.WriteCStr("draw store full (512 commands)");
    buf.resize(w.BytesWritten());
    return buf;
}

void TestDroppedLabels()
{
    CheckStr("stats dropped is renamed", dd::StatLabel("dropped"), "store cap hits [dropped]");
    CheckStr("other stats keep their name", dd::StatLabel("frames"), "frames");
    const std::vector<uint8_t> reply = BatchReply();
    Reader r(reply.data(), reply.size());
    CheckStr("batch dropped is renamed", dd::BatchReplyToText(r),
             "{count: 3, items refused (this batch) [dropped]: 2, "
             "error: draw store full (512 commands)}");
    Reader cut(reply.data(), 9);   // ends inside the `dropped` key
    CheckStr("cut batch reply ends", dd::BatchReplyToText(cut), "{count: 3, <bad key>}");
    const uint8_t text[] = {0xA2, 'n', 'o'};
    Reader other(text, sizeof(text));
    CheckStr("a reply that is not a map", dd::BatchReplyToText(other), "no");
}

// --- ValueToText ---------------------------------------------------------------

void TestValueTextNormal()
{
    const std::vector<uint8_t> reply = BatchReply();
    Reader r(reply.data(), reply.size());
    CheckStr("normal map", ValueToText(r),
             "{count: 3, dropped: 2, error: draw store full (512 commands)}");
    // [nil, true, false, -1, 1.5, "ab", [], {}, bin(1), 7]
    const uint8_t mixed[] = {0x9A, 0xC0, 0xC3, 0xC2, 0xFF, 0xCB, 0x3F, 0xF8, 0, 0, 0, 0, 0, 0,
                             0xA2, 'a', 'b', 0x90, 0x80, 0xC4, 0x01, 0x55, 0x07};
    Reader m(mixed, sizeof(mixed));
    CheckStr("every type", ValueToText(m), "[nil, true, false, -1, 1.5, ab, [], {}, ?, 7]");
    CheckEq("every type consumed", m.AtEnd(), 1);
}

// `containers` one-element arrays (or {"k": ...} maps) around a 5, then a 9 that
// proves the reader is still in step.
std::vector<uint8_t> Nested(int containers, bool isMap)
{
    std::vector<uint8_t> buf = {0x92};
    for (int i = 0; i < containers; ++i)
    {
        buf.push_back(isMap ? 0x81 : 0x91);
        if (isMap)
        {
            buf.push_back(0xA1);
            buf.push_back('k');
        }
    }
    buf.push_back(0x05);
    buf.push_back(0x09);
    return buf;
}

void CheckNested(const char *what, int containers, bool isMap, const std::string &want)
{
    const std::vector<uint8_t> buf = Nested(containers, isMap);
    Reader r(buf.data(), buf.size());
    CheckStr(what, ValueToText(r), want);
    CheckEq("  and the reader is in step", r.AtEnd(), 1);
}

// The outer pair is container 1, so 63 inside it is the last depth that prints.
void TestValueTextNesting()
{
    CheckNested("64 arrays open", 63, false,
                "[" + Repeat("[", 63) + "5" + Repeat("]", 63) + ", 9]");
    CheckNested("65th array is marked", 64, false,
                "[" + Repeat("[", 63) + "<nested too deep>" + Repeat("]", 63) + ", 9]");
    CheckNested("64 maps open", 63, true,
                "[" + Repeat("{k: ", 63) + "5" + Repeat("}", 63) + ", 9]");
    CheckNested("65th map is marked", 64, true,
                "[" + Repeat("{k: ", 63) + "<nested too deep>" + Repeat("}", 63) + ", 9]");
}

// Deep enough that unbounded recursion would exhaust the stack.
void TestValueTextHostileDepth()
{
    const std::vector<uint8_t> buf(1000000, 0x91);
    Reader r(buf.data(), buf.size());
    CheckStr("a million open arrays", ValueToText(r),
             Repeat("[", 64) + "<nested too deep>" + Repeat("]", 64));
}

// The header reader refuses a count that cannot fit in the bytes left, so the
// count here does fit; the first element then claims more than the frame holds.
void TestValueTextTruncated()
{
    std::vector<uint8_t> array(5003, 0x00);
    array[0] = 0xDC;   // array16, 5000 items
    array[1] = 0x13;
    array[2] = 0x88;
    array[3] = 0xC1;   // not a msgpack type
    Reader r(array.data(), array.size());
    CheckStr("array stops at the first unreadable item", ValueToText(r), "[?]");

    const uint8_t map[] = {0x82, 0xA1, 'a', 0xD9, 0x7F, 'x', 'y'};   // str8 of 127 bytes
    Reader m(map, sizeof(map));
    CheckStr("map stops at a cut string", ValueToText(m), "{a: ?}");

    const uint8_t inner[] = {0x93, 0x91, 0xC1, 0x01, 0x02};
    Reader n(inner, sizeof(inner));
    CheckStr("an inner failure ends the outer walk", ValueToText(n), "[[?]]");

    const uint8_t cutInt[] = {0x93, 0xCF, 0x01, 0x02};
    Reader i(cutInt, sizeof(cutInt));
    CheckStr("a cut int ends the walk", ValueToText(i), "[?]");

    const uint8_t cutFloat[] = {0x93, 0xCB, 0x01, 0x02};
    Reader f(cutFloat, sizeof(cutFloat));
    CheckStr("a cut float ends the walk", ValueToText(f), "[?]");

    const uint8_t badKey[] = {0x93, 0x81, 0x05, 0x06, 0x07};   // {5: 6}: not a string key
    Reader k(badKey, sizeof(badKey));
    CheckStr("a bad key in a nested map ends the outer walk", ValueToText(k), "[{<bad key>}]");
}

}   // namespace

int main()
{
    TestBatchOffset();
    TestBatchClamps();
    TestCorruptIndexSurvivesCount();
    TestTtlHint();
    TestDroppedLabels();
    TestValueTextNormal();
    TestValueTextNesting();
    TestValueTextHostileDepth();
    TestValueTextTruncated();
    std::printf("%d failure(s)\n", failures);
    return failures;
}
