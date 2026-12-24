// Draw history tests: what the Debug Draw panel keeps of the rpc.tap stream
// (src/panels/DrawHistory.cpp) -- the method filter, decoding, both bounds,
// own-call matching, and damaged input.
//
// Same no-framework shape as LayerTests.cpp: each CHECK prints what it compared
// and the exit code is the failure count. Expected values are written out.

#include "panels/DrawHistory.h"

#include "rpc/MsgPack.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace
{

namespace dd = nxtdbg::panels;
using nxt::rpc::msgpack::Writer;

using Bytes = std::vector<uint8_t>;
using Fill  = std::function<void(Writer &)>;

int failures = 0;

void CheckEq(const char *what, long long got, long long want)
{
    const bool isOk = got == want;
    std::printf("%s  %-56s got %lld, want %lld\n", isOk ? "PASS" : "FAIL", what, got, want);
    if (!isOk)
    {
        ++failures;
    }
}

void CheckStr(const char *what, const std::string &got, const std::string &want)
{
    const bool isOk = got == want;
    std::printf("%s  %-56s got \"%.220s\", want \"%.220s\"\n", isOk ? "PASS" : "FAIL", what,
                got.c_str(), want.c_str());
    if (!isOk)
    {
        ++failures;
    }
}

Bytes Encode(const Fill &fill)
{
    Bytes  out(80 * 1024);
    Writer w(out.data(), out.size());
    fill(w);
    out.resize(w.Overflowed() ? 0 : w.BytesWritten());
    return out;
}

Bytes KeyParams(const char *key)
{
    return Encode([key](Writer &w)
    {
        w.WriteMapHeader(1);
        w.WriteCStr("key"); w.WriteCStr(key);
    });
}

const Fill kOkReply = [](Writer &w)
{
    w.WriteMapHeader(2);
    w.WriteCStr("id");     w.WriteInt(1);
    w.WriteCStr("result"); w.WriteMapHeader(0);
};

// The payload shape wire/PROTOCOL.md section 4.5 documents.
Bytes TapPayload(const char *method, int64_t id, const Bytes &params, const Fill &reply = kOkReply)
{
    return Encode([&](Writer &w)
    {
        w.WriteMapHeader(6);
        w.WriteCStr("method"); w.WriteCStr(method);
        w.WriteCStr("id");     w.WriteInt(id);
        w.WriteCStr("t_us");   w.WriteInt(5000000);
        w.WriteCStr("dur_us"); w.WriteInt(1250);
        w.WriteCStr("params");
        if (params.empty())
        {
            w.WriteNil();
        }
        else
        {
            w.WriteRaw(params.data(), static_cast<uint32_t>(params.size()));
        }
        w.WriteCStr("reply");
        reply(w);
    });
}

void Feed(dd::DrawHistory &h, const Bytes &payload, uint64_t tickMs = 1000)
{
    h.OnTap(payload.data(), static_cast<uint32_t>(payload.size()), {tickMs, 1700000000000 + tickMs});
}

void Sent(dd::DrawHistory &h, const char *method, int64_t id, const Bytes &params, uint64_t nowMs)
{
    h.NoteSent(method, id, params.data(), static_cast<uint32_t>(params.size()), nowMs);
}

dd::HistoryView View(const dd::DrawHistory &h, bool isOwnIncluded = true)
{
    dd::HistoryView v;
    h.Refresh(v, isOwnIncluded);
    return v;
}

dd::DrawCall Decode(const Bytes &payload)
{
    dd::DecodedCall out;
    const auto result = dd::DecodeTapCall(payload.data(), static_cast<uint32_t>(payload.size()), out);
    CheckEq("  decodes", static_cast<int>(result), static_cast<int>(dd::DecodeResult::Decoded));
    return out.call;
}

// --- filter ------------------------------------------------------------------

void TestClassify()
{
    using dd::DrawMethodKind;
    const auto kind = [](const char *m) { return static_cast<int>(dd::ClassifyDrawMethod(m)); };
    constexpr int kNone = static_cast<int>(DrawMethodKind::NotDrawing);
    constexpr int kRead = static_cast<int>(DrawMethodKind::Read);
    constexpr int kChange = static_cast<int>(DrawMethodKind::Change);
    for (const char *m : {"debug_draw_set", "debug_draw_set_batch", "debug_draw_clear",
                          "debug_draw_clear_all", "debug_draw_enable", "highlight_component",
                          "highlight_entity", "highlight_tile", "highlight_area",
                          "debug_draw_some_future_call"})
    {
        CheckEq(m, kind(m), kChange);
    }
    for (const char *m : {"debug_draw_list", "debug_draw_stats", "debug_draw_probe_pixels"})
    {
        CheckEq(m, kind(m), kRead);
    }
    for (const char *m : {"get_varps", "debug_draw", "Debug_draw_set", "xhighlight_tile", ""})
    {
        CheckEq(m, kind(m), kNone);
    }
}

void TestReadsAreNotStored()
{
    dd::DrawHistory h;
    const uint64_t before = View(h).revision;
    Feed(h, TapPayload("debug_draw_list", 1, {}));
    Feed(h, TapPayload("debug_draw_stats", 2, {}));
    Feed(h, TapPayload("debug_draw_probe_pixels", 3, {}));
    Feed(h, TapPayload("get_varps", 4, {}));
    const dd::HistoryView v = View(h);
    CheckEq("reads store nothing", static_cast<long long>(v.calls.size()), 0);
    CheckEq("reads do not even wake the UI", v.revision == before, 1);
    CheckEq("reads are not counted unreadable", static_cast<long long>(v.unreadable), 0);
}

// The point of the feature: both halves of a set + clear that no poll would see.
void TestSetThenClear()
{
    dd::DrawHistory h;
    Feed(h, TapPayload("debug_draw_set", 1, KeyParams("flash")), 1000);
    Feed(h, TapPayload("debug_draw_clear", 2, KeyParams("flash")), 1002);
    const dd::HistoryView v = View(h, false);
    CheckEq("set and clear both kept", static_cast<long long>(v.calls.size()), 2);
    CheckStr("first is the set", v.calls[0]->method, "debug_draw_set");
    CheckStr("then the clear", v.calls[1]->method, "debug_draw_clear");
    CheckStr("clear names its key", v.calls[1]->target, "flash");
    CheckEq("received time kept", static_cast<long long>(v.calls[1]->wallMs), 1700000001002);
    CheckEq("duration kept", v.calls[0]->durationUs, 1250);
}

// --- decode ------------------------------------------------------------------

void TestMethodKeyNotFirst()
{
    const Bytes payload = Encode([](Writer &w)
    {
        w.WriteMapHeader(3);
        w.WriteCStr("id");     w.WriteInt(9);
        w.WriteCStr("future"); w.WriteArrayHeader(1); w.WriteInt(1);
        w.WriteCStr("method"); w.WriteCStr("highlight_tile");
    });
    CheckStr("method found behind other keys", Decode(payload).method, "highlight_tile");
}

void TestTargets()
{
    const Bytes tile = Encode([](Writer &w)
    {
        w.WriteMapHeader(4);
        w.WriteCStr("x");     w.WriteInt(3200);
        w.WriteCStr("y");     w.WriteInt(3201);
        w.WriteCStr("plane"); w.WriteInt(0);
        w.WriteCStr("color"); w.WriteInt(-1);
    });
    const auto autoKeyReply = [](Writer &w)
    {
        w.WriteMapHeader(2);
        w.WriteCStr("id");     w.WriteInt(1);
        w.WriteCStr("result"); w.WriteMapHeader(1);
            w.WriteCStr("key"); w.WriteCStr("tile:3200:3201:0");
    };
    CheckStr("an auto key comes from the reply",
             Decode(TapPayload("highlight_tile", 1, tile, autoKeyReply)).target,
             "tile:3200:3201:0 x=3200 y=3201 plane=0");

    const Bytes keys = Encode([](Writer &w)
    {
        w.WriteMapHeader(1);
        w.WriteCStr("keys"); w.WriteArrayHeader(6);
        w.WriteCStr("a"); w.WriteInt(7); w.WriteCStr("c");
        w.WriteCStr("d"); w.WriteCStr("e"); w.WriteCStr("f");
    });
    CheckStr("a key list is shortened", Decode(TapPayload("debug_draw_clear", 1, keys)).target,
             "6 keys: a 7 c d ...");

    const Bytes batch = Encode([](Writer &w)
    {
        w.WriteMapHeader(1);
        w.WriteCStr("items"); w.WriteArrayHeader(3);
        w.WriteMapHeader(2);
            w.WriteCStr("kind"); w.WriteCStr("rect");
            w.WriteCStr("key");  w.WriteCStr("b-0");
        w.WriteInt(0);   // not a map
        w.WriteMapHeader(1);
            w.WriteCStr("key");  w.WriteCStr("b-2");
    });
    CheckStr("a batch names its items", Decode(TapPayload("debug_draw_set_batch", 1, batch)).target,
             "3 items: b-0 ? b-2");
    CheckStr("no parameters, no target", Decode(TapPayload("debug_draw_clear_all", 1, {})).target, "");
}

void TestOutcomes()
{
    const auto outcome = [](const dd::DrawCall &c) { return static_cast<int>(c.outcome); };
    const Bytes params = KeyParams("k");

    const dd::DrawCall ok = Decode(TapPayload("debug_draw_set", 1, params));
    CheckEq("a result is ok", outcome(ok), static_cast<int>(dd::DrawOutcome::Ok));

    const dd::DrawCall error = Decode(TapPayload("debug_draw_set", 1, params, [](Writer &w)
    {
        w.WriteMapHeader(2);
        w.WriteCStr("id");    w.WriteInt(1);
        w.WriteCStr("error"); w.WriteCStr("unknown kind");
    }));
    CheckEq("an error envelope is an error", outcome(error), static_cast<int>(dd::DrawOutcome::Error));
    CheckStr("with its text", error.detail, "unknown kind");

    const auto batchReply = [](int dropped, const char *text)
    {
        return [=](Writer &w)
        {
            w.WriteMapHeader(2);
            w.WriteCStr("id");     w.WriteInt(1);
            w.WriteCStr("result"); w.WriteMapHeader(3);
                w.WriteCStr("count");   w.WriteInt(5);
                w.WriteCStr("dropped"); w.WriteInt(dropped);
                w.WriteCStr("error");   w.WriteCStr(text);
        };
    };
    const dd::DrawCall partial =
        Decode(TapPayload("debug_draw_set_batch", 1, {}, batchReply(2, "unknown kind")));
    CheckEq("refused items make it partial", outcome(partial),
            static_cast<int>(dd::DrawOutcome::Partial));
    CheckStr("with the counts", partial.detail, "count=5 dropped=2 error=unknown kind");
    const dd::DrawCall whole = Decode(TapPayload("debug_draw_set_batch", 1, {}, batchReply(0, "")));
    CheckEq("no refused items is ok", outcome(whole), static_cast<int>(dd::DrawOutcome::Ok));
    CheckStr("an empty error is left out", whole.detail, "count=5 dropped=0");

    const dd::DrawCall none =
        Decode(TapPayload("debug_draw_set", 1, params, [](Writer &w) { w.WriteNil(); }));
    CheckEq("no reply is unknown, not ok", outcome(none), static_cast<int>(dd::DrawOutcome::Unknown));
}

void TestTextIsBounded()
{
    const std::string longKey = std::string(63, 'k') + "\xE2\x82\xAC" + std::string(60000, 'k');
    const dd::DrawCall call   = Decode(TapPayload("debug_draw_set", 1, KeyParams(longKey.c_str())));
    CheckStr("cut before a split UTF-8 character", call.target, std::string(63, 'k') + "...");
    CheckStr("control characters become spaces",
             Decode(TapPayload("debug_draw_set", 1, KeyParams("a\nb\tc"))).target, "a b c");
}

// --- damaged input -----------------------------------------------------------

// Every prefix of a real payload, from a heap block of exactly that size.
void TestTruncated()
{
    const Bytes whole = TapPayload("debug_draw_set", 1, KeyParams("k"));
    dd::DrawHistory h;
    for (size_t n = 0; n < whole.size(); ++n)
    {
        const auto cut = std::make_unique<uint8_t[]>(n);
        std::copy_n(whole.begin(), n, cut.get());
        h.OnTap(cut.get(), static_cast<uint32_t>(n), {1, 1});
    }
    const dd::HistoryView v = View(h);
    CheckEq("each cut payload is stored or counted",
            static_cast<long long>(v.calls.size() + v.unreadable),
            static_cast<long long>(whole.size()));
    bool isAnyOk = false;
    for (const auto &call : v.calls)
    {
        isAnyOk = isAnyOk || call->outcome == dd::DrawOutcome::Ok;
    }
    CheckEq("no cut payload reads as ok", isAnyOk, 0);
    h.OnTap(nullptr, 0, {1, 1});
    CheckEq("an empty payload is unreadable", static_cast<long long>(View(h).unreadable),
            static_cast<long long>(v.unreadable + 1));
}

void TestHostile()
{
    dd::DrawHistory h;
    Feed(h, {0xDF, 0xFF, 0xFF, 0xFF, 0xFF, 0xA6, 'm', 'e', 't', 'h', 'o', 'd'});
    Feed(h, Bytes(100000, 0x91));
    Feed(h, {0x81, 0xA6, 'm', 'e', 't', 'h', 'o', 'd', 0x05});
    CheckEq("huge counts, depth and a non-string method", static_cast<long long>(View(h).unreadable), 3);

    // items: array32 claiming 4 billion entries, inside an otherwise fine call.
    const Bytes prefix = Encode([](Writer &w)
    {
        w.WriteMapHeader(2);
        w.WriteCStr("method"); w.WriteCStr("debug_draw_set_batch");
        w.WriteCStr("params"); w.WriteMapHeader(1); w.WriteCStr("items");
    });
    Bytes huge = prefix;
    huge.insert(huge.end(), {0xDD, 0xFF, 0xFF, 0xFF, 0xFF, 0x01});
    Feed(h, huge);
    const dd::HistoryView v = View(h);
    CheckEq("the call itself is still recorded", static_cast<long long>(v.calls.size()), 1);
    CheckEq("as unknown", static_cast<int>(v.calls[0]->outcome),
            static_cast<int>(dd::DrawOutcome::Unknown));

    const Bytes wrong = Encode([](Writer &w)
    {
        w.WriteMapHeader(2);
        w.WriteCStr("keys");  w.WriteInt(3);
        w.WriteCStr("items"); w.WriteCStr("x");
    });
    CheckStr("wrong types are marked", Decode(TapPayload("debug_draw_clear", 1, wrong)).target,
             "keys ? items ?");
}

// --- bounds ------------------------------------------------------------------

std::shared_ptr<const dd::DrawCall> CallNamed(const std::string &method)
{
    dd::DrawCall call;
    call.method = method;
    return std::make_shared<const dd::DrawCall>(std::move(call));
}

void TestRingBounds()
{
    dd::CallRing byCount(3, 1 << 20);
    for (const char *m : {"1", "2", "3", "4", "5"})
    {
        byCount.Push(CallNamed(m));
    }
    CheckEq("count bound holds", static_cast<long long>(byCount.Calls().size()), 3);
    CheckStr("the oldest went first", byCount.Calls().front()->method, "3");
    CheckEq("evictions counted", static_cast<long long>(byCount.Evicted()), 2);

    const size_t maxBytes = 4 * (sizeof(dd::DrawCall) + 1100);
    dd::CallRing byBytes(1000, maxBytes);
    size_t worst = 0;
    for (int i = 0; i < 20; ++i)
    {
        byBytes.Push(CallNamed(std::string(1000, 'x')));
        worst = std::max(worst, byBytes.Bytes());
    }
    CheckEq("byte bound holds throughout", worst <= maxBytes, 1);
    CheckEq("byte bound evicts", static_cast<long long>(byBytes.Calls().size() + byBytes.Evicted()), 20);
    CheckEq("and keeps what fits", byBytes.Calls().size() >= 3, 1);
    byBytes.Clear();
    CheckEq("clear resets the byte count", static_cast<long long>(byBytes.Bytes()), 0);
}

// Whichever text is long, the byte bound has to see it.
void TestRingCountsEveryText()
{
    for (std::string dd::DrawCall::*text :
         {&dd::DrawCall::method, &dd::DrawCall::target, &dd::DrawCall::detail})
    {
        dd::CallRing ring(1000, 4 * (sizeof(dd::DrawCall) + 1100));
        for (int i = 0; i < 20; ++i)
        {
            dd::DrawCall call;
            call.*text = std::string(1000, 'x');
            ring.Push(std::make_shared<const dd::DrawCall>(std::move(call)));
        }
        CheckEq("four long calls fit, whichever text is long",
                static_cast<long long>(ring.Calls().size()), 4);
    }
}

// Our own overlay traffic is far heavier than what it could push out.
void TestOwnNeverEvictsOthers()
{
    dd::DrawHistory h;
    h.NoteListening(1, 100);
    Feed(h, TapPayload("debug_draw_set", 7, KeyParams("theirs")), 1000);
    const Bytes ours = KeyParams("ours");
    for (int i = 0; i < 5000; ++i)
    {
        Sent(h, "debug_draw_set_batch", i, ours, 1000);
        Feed(h, TapPayload("debug_draw_set_batch", i, ours), 1000);
    }
    const dd::HistoryView hidden = View(h, false);
    CheckEq("own calls hidden, theirs left", static_cast<long long>(hidden.calls.size()), 1);
    CheckStr("and it is theirs", hidden.calls[0]->target, "theirs");
    CheckEq("nothing of theirs evicted", static_cast<long long>(hidden.othersEvicted), 0);
    CheckEq("own calls are bounded", static_cast<long long>(hidden.ownCount), 500);
    CheckEq("own evictions counted", static_cast<long long>(hidden.ownEvicted), 4500);
    const dd::HistoryView shown = View(h, true);
    CheckEq("shown together", static_cast<long long>(shown.calls.size()), 501);
    CheckStr("in order of arrival", shown.calls[0]->target, "theirs");
    CheckEq("own calls are marked", shown.calls[1]->isOwn, 1);

    for (int i = 0; i < 2100; ++i)
    {
        Feed(h, TapPayload("debug_draw_set", 100000 + i, KeyParams("t")), 1000);
    }
    CheckEq("others are bounded too", static_cast<long long>(View(h, false).calls.size()), 2000);
    CheckEq("with a count", static_cast<long long>(View(h, false).othersEvicted), 101);
}

// --- own-call matching -------------------------------------------------------

bool IsOwn(dd::DrawHistory &h, const char *method, int64_t id, const Bytes &params, uint64_t tickMs)
{
    Feed(h, TapPayload(method, id, params), tickMs);
    return View(h).calls.back()->isOwn;
}

void TestOwnMatching()
{
    const Bytes a = KeyParams("a");
    const Bytes b = KeyParams("b");
    dd::DrawHistory h;
    h.NoteListening(1, 100);
    Sent(h, "debug_draw_set", 5, a, 1000);
    CheckEq("same id, other parameters: not ours", IsOwn(h, "debug_draw_set", 5, b, 1001), 0);
    CheckEq("same id, other method: not ours", IsOwn(h, "debug_draw_clear", 5, a, 1001), 0);
    CheckEq("other id: not ours", IsOwn(h, "debug_draw_set", 6, a, 1001), 0);
    CheckEq("all three match: ours", IsOwn(h, "debug_draw_set", 5, a, 1001), 1);
    CheckEq("a sent call matches once", IsOwn(h, "debug_draw_set", 5, a, 1002), 0);

    Sent(h, "debug_draw_clear_all", 6, {}, 2000);
    CheckEq("no parameters matches nil", IsOwn(h, "debug_draw_clear_all", 6, {}, 2001), 1);

    Sent(h, "debug_draw_set", 7, a, 3000);
    CheckEq("still ours after 10 s", IsOwn(h, "debug_draw_set", 7, a, 13000), 1);
    Sent(h, "debug_draw_set", 8, a, 3000);
    CheckEq("too old to trust", IsOwn(h, "debug_draw_set", 8, a, 13001), 0);
}

// A sent call the tap cannot deliver must not claim another client's later one.
void TestSentNeedsSubscription()
{
    const Bytes a = KeyParams("a");
    dd::DrawHistory h;
    Sent(h, "debug_draw_set", 1, a, 1000);
    CheckEq("sent without a subscription: not ours", IsOwn(h, "debug_draw_set", 1, a, 1001), 0);
    h.NoteListening(1, 100);
    CheckEq("nor once there is one", IsOwn(h, "debug_draw_set", 1, a, 1001), 0);

    Sent(h, "debug_draw_set", 2, a, 1000);
    h.NoteListening(1, 200);
    CheckEq("the same subscription keeps it: ours", IsOwn(h, "debug_draw_set", 2, a, 1001), 1);

    Sent(h, "debug_draw_set", 3, a, 1000);
    h.NoteListening(2, 300);
    CheckEq("subscription replaced: not ours", IsOwn(h, "debug_draw_set", 3, a, 1001), 0);

    Sent(h, "debug_draw_set", 4, a, 1000);
    h.NoteListening(0, 400);
    CheckEq("subscription lost: not ours", IsOwn(h, "debug_draw_set", 4, a, 1001), 0);
}

void TestOwnLogIsBounded()
{
    dd::OwnCallLog log;
    for (int i = 0; i < 257; ++i)
    {
        log.NoteSent("debug_draw_set", i, nullptr, 0, 1000);
    }
    CheckEq("the oldest sent call was forgotten", log.Take("debug_draw_set", 0, nullptr, 0, 1000), 0);
    CheckEq("the next one was not", log.Take("debug_draw_set", 1, nullptr, 0, 1000), 1);
}

// This panel's polls must not push a real call out of the pending list.
void TestSentReadsAreIgnored()
{
    dd::DrawHistory h;
    h.NoteListening(1, 100);
    const Bytes a = KeyParams("a");
    Sent(h, "debug_draw_set", 1, a, 1000);
    for (int i = 0; i < 1000; ++i)
    {
        Sent(h, "debug_draw_list", 2 + i, {}, 1000);
    }
    CheckEq("still recognised after 1000 polls", IsOwn(h, "debug_draw_set", 1, a, 1001), 1);
}

// --- listening state ---------------------------------------------------------

void TestGaps()
{
    dd::DrawHistory h;
    h.NoteListening(1, 100);
    CheckEq("listening since", static_cast<long long>(View(h).listeningSince), 100);
    Feed(h, TapPayload("debug_draw_set", 1, KeyParams("a")));
    h.NoteListening(1, 200);
    h.NoteListening(0, 300);
    CheckEq("not listening", static_cast<long long>(View(h).listeningSince), 0);
    h.NoteListening(2, 400);
    h.NoteListening(0, 500);
    h.NoteListening(3, 600);
    Feed(h, TapPayload("debug_draw_set", 2, KeyParams("b")));
    const dd::HistoryView v = View(h, false);
    CheckEq("one gap for a run of short subscriptions", static_cast<long long>(v.calls.size()), 3);
    CheckEq("the gap sits between the calls", static_cast<int>(v.calls[1]->outcome),
            static_cast<int>(dd::DrawOutcome::Gap));
    CheckEq("dated when last known good", static_cast<long long>(v.calls[1]->wallMs), 200);
    h.NoteListening(4, 700);
    CheckEq("a direct switch is a gap too", static_cast<int>(View(h).calls.back()->outcome),
            static_cast<int>(dd::DrawOutcome::Gap));
}

void TestClearAndReset()
{
    dd::DrawHistory h;
    h.NoteListening(1, 100);
    Feed(h, TapPayload("debug_draw_set", 1, KeyParams("a")));
    Feed(h, {0xC0});
    h.Clear(900);
    dd::HistoryView v = View(h);
    CheckEq("clear empties the list", static_cast<long long>(v.calls.size() + v.unreadable), 0);
    CheckEq("and says when", static_cast<long long>(v.clearedAt), 900);
    CheckEq("but keeps listening", static_cast<long long>(v.listeningSince), 100);
    CheckEq("an unchanged view is not rebuilt", h.Refresh(v, true), 0);
    CheckEq("the toggle rebuilds it", h.Refresh(v, false), 1);

    const Bytes a = KeyParams("a");
    Sent(h, "debug_draw_set", 9, a, 1000);
    h.Reset();
    CheckEq("reset forgets the subscription", static_cast<long long>(View(h).listeningSince), 0);
    CheckEq("and the calls sent to the old client", IsOwn(h, "debug_draw_set", 9, a, 1000), 0);
}

}   // namespace

int main()
{
    TestClassify();
    TestReadsAreNotStored();
    TestSetThenClear();
    TestMethodKeyNotFirst();
    TestTargets();
    TestOutcomes();
    TestTextIsBounded();
    TestTruncated();
    TestHostile();
    TestRingBounds();
    TestRingCountsEveryText();
    TestOwnNeverEvictsOthers();
    TestOwnMatching();
    TestSentNeedsSubscription();
    TestOwnLogIsBounded();
    TestSentReadsAreIgnored();
    TestGaps();
    TestClearAndReset();
    std::printf("%d failure(s)\n", failures);
    return failures;
}
