// Layer driver tests (src/overlay/LayerSync.cpp): what UpdateLayers,
// ReleaseLayersOnDetach and ClearAllLayers actually send, read off the wire by
// a fake agent. LayerTests.cpp covers the arithmetic and the encoding.
//
// The driver paces on GetTickCount64. Nothing here sleeps for a TTL: the age of
// a sent draw is set directly, seconds away from the threshold under test.

#include "support/Check.h"
#include "support/FakeAgent.h"
#include "support/Harness.h"

#include <Windows.h>

#include <algorithm>
#include <string>
#include <vector>

namespace
{

using nxtdbg::overlay::AgentEntityMode;
using test::AgentCall;
using test::CheckEq;
using test::CheckStr;
using test::CheckTrue;
using test::CountCalls;
using test::Harness;
using test::JsonValue;
using test::kNpcKey;
using test::LayerId;

constexpr const char *kBatch     = "debug_draw_set_batch";
constexpr const char *kClear     = "debug_draw_clear";
constexpr const char *kHighlight = "highlight_entity";
constexpr const char *kOldAgent  = "unknown kind (want line, rect, ellipse, poly, text or component)";

// The keys of every debug_draw_clear, sorted; calls are separated by '|'.
std::string ClearedKeys(const std::vector<AgentCall> &calls)
{
    std::string text;
    for (const AgentCall &call : calls)
    {
        const JsonValue *keys = call.method == kClear ? call.params.Find("keys") : nullptr;
        if (keys == nullptr)
        {
            continue;
        }
        std::vector<std::string> names;
        for (const JsonValue &key : keys->arrVal)
        {
            names.push_back(key.AsString());
        }
        std::sort(names.begin(), names.end());
        text += text.empty() ? "" : "|";
        for (size_t i = 0; i < names.size(); ++i)
        {
            text += (i == 0 ? "" : ",") + names[i];
        }
    }
    return text;
}

// The ttl_ms every item of every batch carries; -1 if there is none, -2 if two
// items disagree.
int64_t BatchTtl(const std::vector<AgentCall> &calls)
{
    int64_t ttl = -1;
    for (const AgentCall &call : calls)
    {
        const JsonValue *items = call.method == kBatch ? call.params.Find("items") : nullptr;
        for (size_t i = 0; items != nullptr && i < items->arrVal.size(); ++i)
        {
            const JsonValue *field = items->arrVal[i].Find("ttl_ms");
            const int64_t    got   = field != nullptr ? field->AsInt(-2) : -2;
            ttl = (ttl == -1 || ttl == got) ? got : -2;
        }
    }
    return ttl;
}

long long Sends(const std::vector<AgentCall> &calls)
{
    return static_cast<long long>(CountCalls(calls, kBatch));
}

long long Clears(const std::vector<AgentCall> &calls)
{
    return static_cast<long long>(CountCalls(calls, kClear));
}

long long SentCount(Harness &h, LayerId id)
{
    return static_cast<long long>(h.Sent(id).sent.size());
}

void SetAge(Harness &h, LayerId id, uint64_t ageMs)
{
    for (auto &entry : h.Sent(id).sent)
    {
        entry.second.sentAtMs = GetTickCount64() - ageMs;
    }
}

// An npc, a player and a projectile (box, line and caption) on screen: both the
// entity and the fast group. The calls that drew them are dropped.
constexpr const char *kAllKeys = "dbg:npc:11,dbg:player:8,dbg:proj:77:5:-1:-1,"
                                 "dbg:proj:77:5:-1:-1:l,dbg:proj:77:5:-1:-1:t";
constexpr long long   kAllDraws = 5;

bool SetupWithDraws(Harness &h)
{
    h.Layer(LayerId::Projectile).isEnabled = true;
    h.Layer(LayerId::Npc).isEnabled    = true;
    h.Layer(LayerId::Player).isEnabled = true;
    if (!h.Setup())
    {
        return false;
    }
    h.Frame();
    CheckEq("  every layer drawn", TotalSentDraws(h.a.layers), kAllDraws);
    h.agent.TakeCalls();
    return true;
}

void TestTtlOnTheWire()
{
    Harness h;
    h.Layer(LayerId::Npc).isEnabled        = true;
    h.Layer(LayerId::Projectile).isEnabled = true;
    if (!h.Setup())
    {
        return;
    }
    h.Frame();
    h.agent.TakeCalls();
    h.a.layers.config.refreshMs     = 1000;
    h.a.layers.config.fastRefreshMs = 300;

    SetAge(h, LayerId::Npc, 60000);
    h.RefreshFrame(false);
    CheckEq("ttl: entity layer, five 1000 ms refreshes", BatchTtl(h.agent.TakeCalls()), 5000);
    SetAge(h, LayerId::Projectile, 60000);
    h.RefreshFrame(true);
    CheckEq("ttl: fast layer, five 300 ms refreshes", BatchTtl(h.agent.TakeCalls()), 1500);
}

void TestTtlInPerEntityMode()
{
    Harness h;
    h.Layer(LayerId::Npc).isEnabled = true;
    if (!h.Setup())
    {
        return;
    }
    h.a.layers.config.refreshMs = 1000;
    h.agent.Refuse(kBatch, kOldAgent);
    h.Frame();
    const std::vector<AgentCall> calls = h.agent.TakeCalls();
    CheckEq("per-entity: one highlight_entity", static_cast<long long>(CountCalls(calls, kHighlight)), 1);
    const JsonValue *ttl = calls.empty() ? nullptr : calls.back().params.Find("ttl_ms");
    CheckEq("per-entity: ttl", ttl != nullptr ? ttl->AsInt() : -1, 5000);
    CheckEq("per-entity: draw recorded as sent", SentCount(h, LayerId::Npc), 1);
}

// 10000 ms refresh: TTL 50000, re-sent from 30000. 2000 ms fast refresh: TTL
// 10000, re-sent from 6000.
void TestResendAge()
{
    Harness h;
    h.Layer(LayerId::Npc).isEnabled        = true;
    h.Layer(LayerId::Projectile).isEnabled = true;
    if (!h.Setup())
    {
        return;
    }
    h.Frame();
    CheckEq("resend: first frame sends both layers", Sends(h.agent.TakeCalls()), 2);

    SetAge(h, LayerId::Npc, 25000);
    h.RefreshFrame(false);
    CheckEq("resend: entity draw still fresh", Sends(h.agent.TakeCalls()), 0);
    SetAge(h, LayerId::Npc, 35000);
    h.RefreshFrame(false);
    CheckEq("resend: entity draw past its age, before its TTL", Sends(h.agent.TakeCalls()), 1);
    h.RefreshFrame(false);
    CheckEq("resend: entity draw fresh again", Sends(h.agent.TakeCalls()), 0);

    SetAge(h, LayerId::Projectile, 4000);
    h.RefreshFrame(true);
    CheckEq("resend: fast draw still fresh", Sends(h.agent.TakeCalls()), 0);
    SetAge(h, LayerId::Projectile, 8000);
    h.RefreshFrame(true);
    CheckEq("resend: fast draw past its age, before its TTL", Sends(h.agent.TakeCalls()), 1);
}

void TestDetachClears()
{
    Harness h;
    if (!SetupWithDraws(h))
    {
        return;
    }
    nxtdbg::overlay::ReleaseLayersOnDetach(h.a);
    CheckEq("detach: nothing sent while attached",
            static_cast<long long>(h.agent.TakeCalls().size()), 0);
    CheckEq("detach: draws kept while attached", TotalSentDraws(h.a.layers), kAllDraws);

    h.a.session.Close();
    h.Frame();
    const std::vector<AgentCall> calls = h.agent.TakeCalls();
    CheckEq("detach: one call", static_cast<long long>(calls.size()), 1);
    CheckStr("detach: clears exactly the sent keys", ClearedKeys(calls),
             kAllKeys);
    CheckEq("detach: sent maps empty", TotalSentDraws(h.a.layers), 0);
}

// Only this process may be opened, so the move is seen from the other side:
// the connection is on record as another pid's than the session's.
void TestMoveToAnotherPidClears()
{
    Harness h;
    if (!SetupWithDraws(h))
    {
        return;
    }
    h.a.rpcConnectedPid = h.a.session.Pid() + 1;
    nxtdbg::overlay::ReleaseLayersOnDetach(h.a);
    const std::vector<AgentCall> calls = h.agent.TakeCalls();
    CheckEq("other pid: one call", static_cast<long long>(calls.size()), 1);
    CheckStr("other pid: clears exactly the sent keys", ClearedKeys(calls),
             kAllKeys);
    CheckEq("other pid: sent maps empty", TotalSentDraws(h.a.layers), 0);
}

// The Interfaces panel rewrites the shared view only while it is drawn, so the
// frame itself has to drop another client's boxes and layout size.
void TestPidChangeDropsInterfaceView()
{
    Harness h;
    if (!SetupWithDraws(h))
    {
        return;
    }
    h.a.interfaceView.iface  = 1473;
    h.a.interfaceView.layout = { 1067, 600 };
    h.a.interfaceView.boxes.resize(3);
    h.Frame();
    CheckEq("same pid: boxes kept", static_cast<long long>(h.a.interfaceView.boxes.size()), 3);
    CheckEq("same pid: layout kept", h.a.interfaceView.layout.w, 1067);

    h.a.session.Close();
    h.Frame();
    CheckEq("detach: boxes gone", static_cast<long long>(h.a.interfaceView.boxes.size()), 0);
    CheckEq("detach: layout width gone", h.a.interfaceView.layout.w, 0);
    CheckEq("detach: layout height gone", h.a.interfaceView.layout.h, 0);
    CheckEq("detach: no interface selected", h.a.interfaceView.iface, -1);
}

// main.cpp asks this before the overlay uses the view. An attach after the agent
// frame leaves the old client's boxes in it until the next one. Only this process
// may be opened, so the old client is another pid on record.
void TestViewWaitsForTheAttachedClient()
{
    using nxtdbg::app::IsAgentFrameCurrent;
    Harness h;
    if (!SetupWithDraws(h))
    {
        return;
    }
    CheckTrue("same client: view usable", IsAgentFrameCurrent(h.a));

    h.a.rpcConnectedPid = h.a.session.Pid() + 1;
    h.a.interfaceView.boxes.resize(3);
    CheckTrue("other client's boxes: not usable", !IsAgentFrameCurrent(h.a));
    h.Frame();
    CheckTrue("next frame: usable", IsAgentFrameCurrent(h.a));
    CheckEq("next frame: old boxes gone",
            static_cast<long long>(h.a.interfaceView.boxes.size()), 0);

    h.a.session.Close();
    CheckTrue("detached: not usable", !IsAgentFrameCurrent(h.a));
    h.Frame();
    CheckTrue("detached, next frame: not usable", !IsAgentFrameCurrent(h.a));
}

// The overlay needs no pipe, so an agent that does not answer must not hide it.
void TestViewUsableWithoutRpc()
{
    using nxtdbg::app::IsAgentFrameCurrent;
    const test::OwnedHandle section = test::PublishSection(*test::MakeSnapshot());
    nxtdbg::app::App        a;
    CheckTrue("no agent pipe: attached", a.session.Open(GetCurrentProcessId()));
    CheckTrue("first attach: waits for the agent frame", !IsAgentFrameCurrent(a));
    nxtdbg::app::UpdateAgentFrame(a);
    CheckTrue("no agent pipe: not connected", !a.rpc.IsConnected());
    CheckTrue("no agent pipe: view usable", IsAgentFrameCurrent(a));
}

// A re-attach can drop one connection and open the next between two frames, so
// the driver sees "connected" both times. Only this process may be opened: the
// old connection is put on record as another pid's.
void TestNewPidWithoutVisibleDisconnect()
{
    Harness h;
    if (!SetupWithDraws(h))
    {
        return;
    }
    h.a.layers.connectedPid = h.a.rpc.Pid() + 1;
    h.Frame();
    const std::vector<AgentCall> calls = h.agent.TakeCalls();
    CheckEq("new pid: every layer sent again", Sends(calls), 3);
    CheckEq("new pid: nothing to clear on the new connection", Clears(calls), 0);
    CheckEq("new pid: draws on record", TotalSentDraws(h.a.layers), kAllDraws);
}

// The reply says how many items were dropped, not which, so none can be
// trusted to be on screen.
void TestPartialBatchIsSentAgain()
{
    Harness h;
    h.Layer(LayerId::Projectile).isEnabled = true;
    if (!h.Setup())
    {
        return;
    }
    h.agent.DropOnePerBatch("bad colour");
    h.Frame();
    h.agent.TakeCalls();
    CheckEq("partial batch: every key kept for a later clear", SentCount(h, LayerId::Projectile), 3);
    CheckTrue("partial batch: shown as a warning", h.Sent(LayerId::Projectile).isWarning);

    h.agent.AcceptAll();
    h.RefreshFrame(true);
    const std::vector<AgentCall> calls = h.agent.TakeCalls();
    const JsonValue *items = calls.empty() ? nullptr : calls.front().params.Find("items");
    CheckEq("partial batch: whole layer sent again",
            items != nullptr ? static_cast<long long>(items->arrVal.size()) : 0, 3);
    h.RefreshFrame(true);
    CheckEq("partial batch: settled once accepted", Sends(h.agent.TakeCalls()), 0);
}

void TestRejectedLayerIsCleared()
{
    Harness h;
    if (!SetupWithDraws(h))
    {
        return;
    }
    h.agent.Refuse(kBatch, "bad colour");
    SetAge(h, LayerId::Npc, 40000);
    h.RefreshFrame(false);
    CheckTrue("rejected layer: latched off", h.Sent(LayerId::Npc).isRejected);
    CheckStr("rejected layer: its draws are cleared", ClearedKeys(h.agent.TakeCalls()), kNpcKey);
    CheckEq("rejected layer: nothing on record", SentCount(h, LayerId::Npc), 0);
    CheckEq("rejected layer: the others stay", TotalSentDraws(h.a.layers), kAllDraws - 1);

    h.agent.AcceptAll();
    h.RefreshFrame(false);
    CheckEq("rejected layer: not sent again", Sends(h.agent.TakeCalls()), 0);
}

void TestAppExit()
{
    Harness h;
    if (!SetupWithDraws(h))
    {
        return;
    }
    nxtdbg::overlay::ClearAllLayers(h.a);
    const std::vector<AgentCall> calls = h.agent.TakeCalls();
    CheckEq("exit: one call", static_cast<long long>(calls.size()), 1);
    CheckStr("exit: clears exactly the sent keys", ClearedKeys(calls),
             kAllKeys);
    CheckEq("exit: sent maps empty", TotalSentDraws(h.a.layers), 0);

    h.a.rpc.Disconnect();
    nxtdbg::overlay::ClearAllLayers(h.a);
    CheckEq("exit: no call when not connected",
            static_cast<long long>(h.agent.TakeCalls().size()), 0);
}

void TestUntickOneLayer()
{
    Harness h;
    if (!SetupWithDraws(h))
    {
        return;
    }
    h.Layer(LayerId::Npc).isEnabled = false;
    h.RefreshFrame(false);
    const std::vector<AgentCall> calls = h.agent.TakeCalls();
    CheckEq("untick: one call", static_cast<long long>(calls.size()), 1);
    CheckStr("untick: clears only that layer", ClearedKeys(calls), kNpcKey);
    CheckEq("untick: its sent map is empty", SentCount(h, LayerId::Npc), 0);
    CheckEq("untick: the other layer keeps its draw", SentCount(h, LayerId::Player), 1);
}

void TestRefusedClearIsRetried()
{
    Harness h;
    if (!SetupWithDraws(h))
    {
        return;
    }
    h.agent.Refuse(kClear, "busy");
    h.Layer(LayerId::Npc).isEnabled = false;
    h.RefreshFrame(false);
    CheckEq("refused clear: tried once", Clears(h.agent.TakeCalls()), 1);
    CheckEq("refused clear: key kept", SentCount(h, LayerId::Npc), 1);

    h.Frame();
    CheckEq("refused clear: not retried before the next refresh", Clears(h.agent.TakeCalls()), 0);

    h.agent.AcceptAll();
    h.RefreshFrame(false);
    CheckStr("refused clear: retried with the same key", ClearedKeys(h.agent.TakeCalls()), kNpcKey);
    CheckEq("refused clear: key gone once accepted", SentCount(h, LayerId::Npc), 0);
}

void TestReconnectStartsClean()
{
    Harness h;
    h.Layer(LayerId::Npc).isEnabled = true;
    if (!h.Setup())
    {
        return;
    }
    h.agent.Refuse(kBatch, kOldAgent);
    h.Frame();
    CheckTrue("reconnect: per-entity mode first",
              h.a.layers.agentMode == AgentEntityMode::PerEntity);
    CheckEq("reconnect: one draw sent first", SentCount(h, LayerId::Npc), 1);
    h.agent.Refuse(kHighlight, "no such npc");
    SetAge(h, LayerId::Npc, 60000);
    h.RefreshFrame(false);
    CheckTrue("reconnect: layer latched off first", h.Sent(LayerId::Npc).isRejected);
    h.Sent(LayerId::Player).sent["dbg:player:99"].sentAtMs = GetTickCount64();

    h.a.rpc.Disconnect();
    nxtdbg::overlay::UpdateLayers(h.a);
    CheckEq("reconnect: sent maps reset", TotalSentDraws(h.a.layers), 0);
    CheckTrue("reconnect: latch reset", !h.Sent(LayerId::Npc).isRejected);
    CheckTrue("reconnect: agent mode reset", h.a.layers.agentMode == AgentEntityMode::Unknown);

    h.agent.AcceptAll();
    h.agent.TakeCalls();
    CheckTrue("reconnect: connected again", h.FrameUntilConnected());
    CheckEq("reconnect: layer sent again, as a batch", Sends(h.agent.TakeCalls()), 1);
    CheckTrue("reconnect: batch mode detected", h.a.layers.agentMode == AgentEntityMode::Batch);
}

}

int main()
{
    return test::RunTests({
        { "ttl on the wire", TestTtlOnTheWire },
        { "ttl in per-entity mode", TestTtlInPerEntityMode },
        { "resend age", TestResendAge },
        { "detach clears", TestDetachClears },
        { "move to another pid clears", TestMoveToAnotherPidClears },
        { "pid change drops the interface view", TestPidChangeDropsInterfaceView },
        { "view waits for the attached client", TestViewWaitsForTheAttachedClient },
        { "view usable without rpc", TestViewUsableWithoutRpc },
        { "new pid without a visible disconnect", TestNewPidWithoutVisibleDisconnect },
        { "partial batch is sent again", TestPartialBatchIsSentAgain },
        { "rejected layer is cleared", TestRejectedLayerIsCleared },
        { "app exit", TestAppExit },
        { "untick one layer", TestUntickOneLayer },
        { "refused clear is retried", TestRefusedClearIsRetried },
        { "reconnect starts clean", TestReconnectStartsClean },
    });
}
