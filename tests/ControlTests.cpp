// Control command tests (src/ctl/Control.cpp): requests sent through the real
// control pipe and answered by PumpControl on this thread, as in a frame.
//
// `attach {auto: true}` is never sent: it scans for real client processes.

#include "support/Check.h"
#include "support/FakeAgent.h"
#include "support/Harness.h"
#include "support/PipeIo.h"

#include "cache/Json.h"
#include "ctl/Control.h"

#include "imgui.h"
#include "imgui_internal.h"

#include <Windows.h>

#include <string>
#include <vector>

// The one ImGui call in the linked code (`layers set` marks the ini dirty).
// One no-op is less than ImGui's sources plus the context they need.
void ImGui::MarkIniSettingsDirty()
{
}

namespace
{

using test::AgentCall;
using test::CheckEq;
using test::CheckStr;
using test::CheckTrue;
using test::CountCalls;
using test::Harness;
using test::IoResult;
using test::JsonValue;
using test::kNpcKey;
using test::LayerId;
using test::PipeClient;

constexpr DWORD kPumpSliceMs = 5;

std::wstring OwnPipeName()
{
    return L"\\\\.\\pipe\\nxtdebugger-ctl-" + std::to_wstring(GetCurrentProcessId());
}

// Stops the control pipe however the test ends.
struct ControlSession
{
    Harness    h;
    PipeClient client;

    ~ControlSession() { nxtdbg::ctl::StopControl(h.a); }

    bool Setup() { return h.Setup() && Open(nxtdbg::ctl::LaunchOptions{}); }

    bool Open(nxtdbg::ctl::LaunchOptions options)
    {
        options.isCtlEnabled = true;
        nxtdbg::ctl::StartControl(h.a, options);
        const bool isOpen = client.Open(OwnPipeName());
        CheckTrue("  control pipe open", isOpen);
        return isOpen;
    }

    // One request, pumped until its reply arrives. Null if it never does.
    JsonValue Ask(const std::string &line)
    {
        JsonValue       reply;
        std::string     text;
        const ULONGLONG deadline = GetTickCount64() + test::kWaitMs;
        client.Send(line + "\n");
        IoResult result = IoResult::Timeout;
        while (result == IoResult::Timeout && GetTickCount64() < deadline)
        {
            nxtdbg::ctl::PumpControl(h.a);
            result = client.RecvLine(text, kPumpSliceMs);
        }
        const bool isParsed = result == IoResult::Ok && nxtdbg::cache::ParseJson(text, reply);
        CheckTrue("  reply is one line of JSON", isParsed);
        return reply;
    }
};

std::string Text(const JsonValue &obj, const char *key)
{
    const JsonValue *field = obj.Find(key);
    return field != nullptr ? field->AsString() : "(absent)";
}

int64_t Int(const JsonValue &obj, const char *key)
{
    const JsonValue *field = obj.Find(key);
    return field != nullptr ? field->AsInt(-1) : -1;
}

void TestEnvelope()
{
    ControlSession s;
    if (!s.Setup())
    {
        return;
    }
    const JsonValue help = s.Ask("{\"cmd\":\"help\",\"req_id\":\"h-1\"}");
    CheckStr("help: ok", Text(help, "ok"), "true");
    CheckStr("help: string req_id echoed", Text(help, "req_id"), "h-1");
    CheckStr("help: cmd echoed", Text(help, "cmd"), "help");
    const JsonValue *commands = help.Find("commands");
    CheckTrue("help: lists commands", commands != nullptr && !commands->arrVal.empty());

    const JsonValue status = s.Ask("{\"cmd\":\"status\",\"req_id\":42}");
    CheckStr("status: ok", Text(status, "ok"), "true");
    CheckEq("status: numeric req_id echoed", Int(status, "req_id"), 42);
    CheckStr("status: attached", Text(status, "attached"), "true");
    CheckEq("status: pid", Int(status, "pid"), GetCurrentProcessId());
    CheckEq("status: game state off the snapshot", Int(status, "game_state"), 30);

    const JsonValue bare = s.Ask("{\"cmd\":\"status\"}");
    CheckStr("no req_id sent, none returned", Text(bare, "req_id"), "(absent)");
}

void TestErrors()
{
    ControlSession s;
    if (!s.Setup())
    {
        return;
    }
    const std::string notAnObject = "request must be one JSON object per line";
    for (const char *line : { "{\"cmd\":", "[1]" })
    {
        const JsonValue bad = s.Ask(line);
        CheckStr("malformed: not ok", Text(bad, "ok"), "false");
        CheckStr("malformed: error", Text(bad, "error"), notAnObject);
    }
    const JsonValue unknown = s.Ask("{\"cmd\":\"nope\",\"req_id\":\"u-7\"}");
    CheckStr("unknown cmd: not ok", Text(unknown, "ok"), "false");
    CheckStr("unknown cmd: req_id echoed", Text(unknown, "req_id"), "u-7");
    CheckStr("unknown cmd: error", Text(unknown, "error"), "unknown cmd 'nope' (try: help)");

    const JsonValue refused = s.Ask("{\"cmd\":\"attach\",\"req_id\":8}");
    CheckStr("command error: not ok", Text(refused, "ok"), "false");
    CheckEq("command error: req_id echoed", Int(refused, "req_id"), 8);
    CheckStr("command error: error", Text(refused, "error"), "attach needs {pid} or {auto: true}");
}

void TestNestedArgs()
{
    ControlSession s;
    if (!s.Setup())
    {
        return;
    }
    const JsonValue nested = s.Ask(
        "{\"cmd\":\"layers\",\"req_id\":\"n-1\",\"args\":{\"action\":\"set\",\"refresh_ms\":1234}}");
    CheckStr("nested args: ok", Text(nested, "ok"), "true");
    CheckStr("nested args: req_id echoed", Text(nested, "req_id"), "n-1");
    CheckEq("nested args: applied", s.h.a.layers.config.refreshMs, 1234);

    s.Ask("{\"cmd\":\"layers\",\"action\":\"set\",\"refresh_ms\":2345}");
    CheckEq("flat args: applied", s.h.a.layers.config.refreshMs, 2345);
}

void TestDisabledOpensNoPipe()
{
    Harness h;
    nxtdbg::ctl::StartControl(h.a, nxtdbg::ctl::LaunchOptions{});
    PipeClient client;
    CheckTrue("ctl off: server not running", !h.a.ctl.pipe.IsRunning());
    CheckTrue("ctl off: cannot connect", !client.Open(OwnPipeName()));
    CheckEq("ctl off: no such pipe", client.OpenError(), ERROR_FILE_NOT_FOUND);
    nxtdbg::ctl::StopControl(h.a);
}

void TestDetachClearsLayers()
{
    ControlSession s;
    s.h.Layer(LayerId::Npc).isEnabled = true;
    if (!s.Setup())
    {
        return;
    }
    s.h.Frame();
    CheckEq("detach: a draw is on screen", TotalSentDraws(s.h.a.layers), 1);

    s.h.agent.TakeCalls();
    const JsonValue reply = s.Ask("{\"cmd\":\"detach\"}");
    CheckStr("detach: ok", Text(reply, "ok"), "true");
    CheckStr("detach: reports detached", Text(reply, "attached"), "false");
    CheckTrue("detach: session closed", !s.h.a.session.IsOpen());

    const std::vector<AgentCall> calls = s.h.agent.TakeCalls();
    const JsonValue *keys = calls.empty() ? nullptr : calls.front().params.Find("keys");
    CheckEq("detach: one call", static_cast<long long>(calls.size()), 1);
    CheckEq("detach: it is a clear",
            static_cast<long long>(CountCalls(calls, "debug_draw_clear")), 1);
    CheckStr("detach: clears the sent key",
             keys != nullptr && keys->arrVal.size() == 1 ? keys->arrVal[0].AsString() : "", kNpcKey);
    CheckEq("detach: sent maps empty", TotalSentDraws(s.h.a.layers), 0);
    CheckTrue("detach: agent connection dropped", !s.h.a.rpc.IsConnected());
}

std::string AttachLine(DWORD pid)
{
    return "{\"cmd\":\"attach\",\"pid\":" + std::to_string(pid) + "}";
}

// Attached and connected with one draw on screen, then the connection is put on
// record as another pid's: only this process may be opened, so that is the
// previous client. Returns its connection number, 0 when the setup failed.
int SetupWithPreviousClient(ControlSession &s)
{
    s.h.Layer(LayerId::Npc).isEnabled = true;
    if (!s.Setup())
    {
        return 0;
    }
    s.h.Frame();
    const std::vector<AgentCall> calls = s.h.agent.TakeCalls();
    CheckTrue("  a draw is on screen", !calls.empty() && TotalSentDraws(s.h.a.layers) == 1);
    s.h.a.rpcConnectedPid = GetCurrentProcessId() + 1;
    s.h.a.interfaceView.boxes.resize(3);
    return calls.empty() ? 0 : calls.back().connection;
}

// The methods called on one connection, in order, joined with commas.
std::string MethodsOn(const std::vector<AgentCall> &calls, int connection)
{
    std::string methods;
    for (const AgentCall &call : calls)
    {
        if (call.connection == connection)
        {
            methods += (methods.empty() ? "" : ",") + call.method;
        }
    }
    return methods;
}

// Requests handled after an attach and before the next agent frame. No Frame()
// between them: that is the state the panels run in, too.
void TestAttachLeavesThePreviousClient()
{
    ControlSession s;
    const int      previous = SetupWithPreviousClient(s);
    if (previous == 0)
    {
        return;
    }
    const std::string query =
        "{\"cmd\":\"rpc\",\"method\":\"get_varps\",\"params\":{\"ids\":[5]}}";
    CheckStr("attach: attached", Text(s.Ask(AttachLine(GetCurrentProcessId())), "attached"), "true");
    CheckEq("attach: previous boxes gone",
            static_cast<long long>(s.h.a.interfaceView.boxes.size()), 0);
    s.Ask(query);
    s.Ask("{\"cmd\":\"watch\",\"varp\":5}");
    CheckStr("attach: previous client only sees its layers cleared",
             MethodsOn(s.h.agent.TakeCalls(), previous), "debug_draw_clear");

    CheckTrue("attach: new connection comes up", s.h.FrameUntilConnected());
    s.h.agent.TakeCalls();
    CheckStr("attach: query answered", Text(s.Ask(query), "ok"), "true");
    const std::vector<AgentCall> calls = s.h.agent.TakeCalls();
    CheckTrue("attach: query reached the new connection",
              CountCalls(calls, "get_varps") > 0 && MethodsOn(calls, previous).empty());
}

// A failed attach has still closed the old session. No section is ever published
// for the System process, so opening pid 4 fails.
void TestFailedAttachLeavesThePreviousClient()
{
    ControlSession s;
    const int      previous = SetupWithPreviousClient(s);
    if (previous == 0)
    {
        return;
    }
    CheckStr("failed attach: not attached", Text(s.Ask(AttachLine(4)), "attached"), "false");
    CheckTrue("failed attach: connection dropped", !s.h.a.rpc.IsConnected());
    CheckEq("failed attach: previous boxes gone",
            static_cast<long long>(s.h.a.interfaceView.boxes.size()), 0);
    CheckStr("failed attach: previous client only sees its layers cleared",
             MethodsOn(s.h.agent.TakeCalls(), previous), "debug_draw_clear");
}

void TestAttachToTheSameClientKeepsItsLayers()
{
    ControlSession s;
    s.h.Layer(LayerId::Npc).isEnabled = true;
    if (!s.Setup())
    {
        return;
    }
    s.h.Frame();
    s.h.agent.TakeCalls();
    CheckStr("same client: attached", Text(s.Ask(AttachLine(GetCurrentProcessId())), "attached"),
             "true");
    CheckTrue("same client: still connected", s.h.a.rpc.IsConnected());
    CheckEq("same client: draws kept", TotalSentDraws(s.h.a.layers), 1);
    CheckEq("same client: nothing sent", static_cast<long long>(s.h.agent.TakeCalls().size()), 0);
}

// One pump with the attach retry due, whatever its 3 s throttle says.
void PumpWithRetryDue(Harness &h)
{
    h.a.ctl.lastAttachTry = 0;
    nxtdbg::ctl::PumpControl(h.a);
}

// `--attach <pid>` keeps retrying until the section appears. A detach in the
// meantime has to end that, or the debugger attaches behind the user's back.
void TestDetachCancelsPendingAttach()
{
    ControlSession             s;
    nxtdbg::ctl::LaunchOptions options;
    options.attachMode = nxtdbg::ctl::AttachMode::Pid;
    options.attachPid  = GetCurrentProcessId();
    if (!s.Open(options))
    {
        return;
    }
    PumpWithRetryDue(s.h);
    CheckTrue("pending attach: no section, not bound", !s.h.a.session.IsOpen());
    CheckStr("pending attach: reported",
             Text(s.Ask("{\"cmd\":\"status\"}"), "attach_pending"), "true");

    CheckStr("pending attach: detach ok", Text(s.Ask("{\"cmd\":\"detach\"}"), "ok"), "true");
    s.h.section = test::PublishSection(*test::MakeSnapshot());
    PumpWithRetryDue(s.h);
    PumpWithRetryDue(s.h);
    CheckTrue("pending attach: not bound after detach", !s.h.a.session.IsOpen());

    // The section was there to bind: asking for it again does.
    s.h.a.ctl.isAttachPending = true;
    PumpWithRetryDue(s.h);
    CheckTrue("pending attach: would have bound without the detach", s.h.a.session.IsOpen());
    CheckTrue("pending attach: connection follows in the same frame",
              nxtdbg::app::IsAgentFrameCurrent(s.h.a));
}

// A null window makes the WM_CLOSE a message to this thread, nobody else's.
bool TakeCloseMessage()
{
    MSG msg{};
    return PeekMessageW(&msg, nullptr, WM_CLOSE, WM_CLOSE, PM_REMOVE) != FALSE;
}

void TestQuit()
{
    ControlSession s;
    if (!s.Setup())
    {
        return;
    }
    TakeCloseMessage();   // gives this thread a message queue
    const ULONGLONG before = GetTickCount64();
    const JsonValue reply  = s.Ask("{\"cmd\":\"quit\"}");
    CheckStr("quit: ok", Text(reply, "ok"), "true");
    CheckStr("quit: closing", Text(reply, "closing"), "true");
    // The reply can take longer than the delay on a loaded machine, and the
    // pump then fires early in Ask: only the message proves the outcome.
    if (s.h.a.ctl.quitAt != 0)
    {
        CheckTrue("quit: due after a delay, not at once", s.h.a.ctl.quitAt >= before + 250);
        s.h.a.ctl.quitAt = GetTickCount64() + 60000;
        nxtdbg::ctl::PumpControl(s.h.a);
        CheckTrue("quit: window left open until due", !TakeCloseMessage());
        s.h.a.ctl.quitAt = 1;
        nxtdbg::ctl::PumpControl(s.h.a);
    }
    CheckTrue("quit: window asked to close when due", TakeCloseMessage());
    CheckEq("quit: fires once", static_cast<long long>(s.h.a.ctl.quitAt), 0);
}

}

int main()
{
    return test::RunTests({
        { "envelope", TestEnvelope },
        { "errors", TestErrors },
        { "nested args", TestNestedArgs },
        { "disabled opens no pipe", TestDisabledOpensNoPipe },
        { "detach clears layers", TestDetachClearsLayers },
        { "attach leaves the previous client", TestAttachLeavesThePreviousClient },
        { "failed attach leaves the previous client", TestFailedAttachLeavesThePreviousClient },
        { "attach to the same client keeps its layers", TestAttachToTheSameClientKeepsItsLayers },
        { "detach cancels a pending attach", TestDetachCancelsPendingAttach },
        { "quit", TestQuit },
    });
}
