// Interfaces panel tests: which component tree is loaded, and what the overlay is
// given, after a pick, a failed fetch and a change of client. The panel's state is
// private to its .cpp, so that file is included rather than copied or opened up.
// Nothing is drawn and the cursor is neither read nor moved: a pick starts from the
// component the agent reported.

#include "panels/InterfacePanel.cpp"

#include "support/Check.h"
#include "support/FakeAgent.h"
#include "support/Harness.h"

#include <string>

namespace
{

using namespace nxtdbg::panels;
using test::CheckEq;
using test::CheckStr;
using test::CheckTrue;
using test::CountCalls;
using test::Harness;
using test::JsonValue;

constexpr int32_t kFirst    = 100;
constexpr int32_t kSecond   = 200;
constexpr int32_t kUnlisted = 300;   // like the root interface: open, but not in the list

JsonValue CompJson(int32_t iface, int32_t comp)
{
    using namespace nxtdbg::ctl;
    JsonValue c = JObj();
    Put(c, "iface", JInt(iface));
    Put(c, "comp", JInt(comp));
    Put(c, "sub", JInt(-1));
    Put(c, "w", JInt(800));
    Put(c, "h", JInt(600));
    Put(c, "parent", JInt(-1));
    return c;
}

void AnswerTree(Harness &h, int32_t iface, int32_t compCount)
{
    using namespace nxtdbg::ctl;
    JsonValue nodes = JArr();
    for (int32_t i = 0; i < compCount; ++i)
    {
        Push(nodes, CompJson(iface, i));
    }
    JsonValue tree = JObj();
    Put(tree, "count", JInt(compCount));
    Put(tree, "nodes", std::move(nodes));
    h.agent.Answer("get_interface_tree", std::move(tree));
}

Comp MakeHit(int32_t iface, int32_t comp)
{
    Comp hit;
    hit.iface = iface;
    hit.comp  = comp;
    hit.sub   = -1;
    return hit;
}

long long TreeCalls(Harness &h)
{
    return static_cast<long long>(CountCalls(h.agent.TakeCalls(), "get_interface_tree"));
}

// The panel with Auto off and the first interface's two components loaded.
bool SetupWithTree(Harness &h, PanelState &s)
{
    if (!h.Setup())
    {
        return false;
    }
    h.agent.Answer("get_component", CompJson(1, 0));
    AnswerTree(h, kFirst, 2);
    EnsureConnection(h.a, s);
    s.autoRefresh   = false;
    s.rootIface     = 1;
    s.prevOpen      = { kFirst, kSecond };
    s.selectedIface = kFirst;
    RefreshTree(s, kFirst);
    PublishOverlayView(h.a, s);
    const bool isLoaded = h.a.interfaceView.treeIface == kFirst
                       && h.a.interfaceView.boxes.size() == 2 && s.treeError[0] == '\0';
    CheckTrue("  first interface loaded", isLoaded);
    h.agent.TakeCalls();
    return isLoaded;
}

void CheckView(Harness &h, PanelState &s, const std::string &what, int32_t treeIface,
               long long boxCount)
{
    PublishOverlayView(h.a, s);
    CheckEq((what + ": tree of").c_str(), h.a.interfaceView.treeIface, treeIface);
    CheckEq((what + ": boxes").c_str(),
            static_cast<long long>(h.a.interfaceView.boxes.size()), boxCount);
}

void TestPickInAnotherInterface()
{
    Harness    h;
    PanelState s;
    if (!SetupWithTree(h, s))
    {
        return;
    }
    AnswerTree(h, kSecond, 5);
    ApplyPick(h.a, s, MakeHit(kSecond, 3));
    CheckView(h, s, "pick elsewhere", kSecond, 5);
    CheckEq("pick elsewhere: layout read with the tree", h.a.interfaceView.layout.w, 800);
    CheckEq("pick elsewhere: interface selected", h.a.interfaceView.iface, kSecond);
    CheckEq("pick elsewhere: component selected", h.a.interfaceView.hoverComp, 3);
    CheckEq("pick elsewhere: one tree fetch", TreeCalls(h), 1);

    ApplyPick(h.a, s, MakeHit(kSecond, 4));
    CheckEq("pick in the same interface: no fetch", TreeCalls(h), 0);
    CheckView(h, s, "pick in the same interface", kSecond, 5);
    CheckEq("pick in the same interface: component selected", h.a.interfaceView.hoverComp, 4);
}

void TestPickWithFailedFetch()
{
    Harness    h;
    PanelState s;
    if (!SetupWithTree(h, s))
    {
        return;
    }
    h.agent.Refuse("get_interface_tree", "no");
    ApplyPick(h.a, s, MakeHit(kSecond, 3));
    CheckView(h, s, "failed fetch", -1, 0);
    CheckTrue("failed fetch: error shown", s.treeError[0] != '\0');
    CheckEq("failed fetch: tried once", TreeCalls(h), 1);
    ApplyPick(h.a, s, MakeHit(kSecond, 4));
    CheckEq("failed fetch: next pick does not retry", TreeCalls(h), 0);
}

void TestPickOutsideTheOpenList()
{
    Harness    h;
    PanelState s;
    if (!SetupWithTree(h, s))
    {
        return;
    }
    ApplyPick(h.a, s, MakeHit(kUnlisted, 3));
    CheckView(h, s, "unlisted interface", -1, 0);
    CheckEq("unlisted interface: no fetch", TreeCalls(h), 0);
}

void TestFetchWithoutConnection()
{
    Harness    h;
    PanelState s;
    if (!SetupWithTree(h, s))
    {
        return;
    }
    h.a.rpc.Disconnect();
    RefreshTree(s, kFirst);
    CheckStr("not connected: error", s.treeError, "get_interface_tree: not connected to the agent");
    CheckView(h, s, "not connected", -1, 0);

    CheckTrue("not connected: connection comes back", h.FrameUntilConnected());
    RefreshTree(s, kFirst);
    CheckStr("connected again: no error", s.treeError, "");
    CheckView(h, s, "connected again", kFirst, 2);
}

// Only this process may be opened, so the previous client is another pid on record.
void TestClientChangeClearsTheError()
{
    Harness    h;
    PanelState s;
    if (!SetupWithTree(h, s))
    {
        return;
    }
    h.agent.Refuse("get_interface_tree", "no");
    RefreshTree(s, kFirst);
    EnsureConnection(h.a, s);
    CheckTrue("same client: error kept", s.treeError[0] != '\0');
    s.lastAttachedPid = GetCurrentProcessId() + 1;
    EnsureConnection(h.a, s);
    CheckStr("client change: error cleared", s.treeError, "");
}

}

int main()
{
    return test::RunTests({
        { "pick in another interface", TestPickInAnotherInterface },
        { "pick with a failed fetch", TestPickWithFailedFetch },
        { "pick outside the open list", TestPickOutsideTheOpenList },
        { "fetch without a connection", TestFetchWithoutConnection },
        { "client change clears the error", TestClientChangeClearsTheError },
    });
}
