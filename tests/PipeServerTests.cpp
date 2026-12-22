// Control pipe transport tests (src/ctl/PipeServer.cpp): a real client on the
// per-pid pipe name, with the test thread standing in for the UI thread that
// drains the queue.
//
// Offline: only this process's own pid is used. The server also claims the
// shared alias name when no running debugger holds it; no test opens it.
//
// Limit: a tool that connects to the alias, or to the per-pid name, while a
// test runs is a client like any other. It is included in ConnectionCount(),
// and a request it sends lands in the queue, so either can fail a check.

#include "support/Check.h"
#include "support/PipeIo.h"

#include "ctl/PipeServer.h"

#include <Windows.h>

#include <chrono>
#include <future>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace
{

using nxtdbg::ctl::CtlRequest;
using nxtdbg::ctl::PipeServer;
using test::CheckEq;
using test::CheckStr;
using test::CheckTrue;
using test::IoResult;
using test::PipeClient;
using test::WaitFor;

using Request = std::shared_ptr<CtlRequest>;

constexpr size_t kLineCap    = 1024 * 1024;   // a longer line is refused
constexpr auto   kPromptStop = std::chrono::seconds(3);

void CheckResult(const char *what, IoResult got, IoResult want)
{
    CheckEq(what, static_cast<int>(got), static_cast<int>(want));
}

// The next queued request, or nullptr if none arrives in time.
Request NextRequest(PipeServer &srv)
{
    std::vector<Request> taken;
    WaitFor([&]
    {
        srv.TakePending(taken);
        return !taken.empty();
    });
    CheckEq("  one request queued", static_cast<long long>(taken.size()), 1);
    return taken.empty() ? nullptr : taken.front();
}

// Checks the text of the next request, answers it, and checks the client gets
// that answer.
void ExpectExchange(const char *what, PipeServer &srv, PipeClient &client,
                    const std::string &wantLine, const std::string &reply)
{
    const Request req = NextRequest(srv);
    if (!req)
    {
        CheckTrue(what, false);
        return;
    }
    CheckStr(what, req->line, wantLine);
    req->reply.set_value(reply);
    std::string got;
    CheckResult("  reply arrives", client.RecvLine(got), IoResult::Ok);
    CheckStr("  reply text", got, reply);
}

// Stop() on its own thread, so one that does not return is a named failure.
// `held` is answered if Stop is stuck on it, to let the test finish.
void CheckStopIsPrompt(const char *what, PipeServer &srv, const Request &held = nullptr)
{
    std::future<void> stopping = std::async(std::launch::async, [&srv] { srv.Stop(); });
    const bool isPrompt = stopping.wait_for(kPromptStop) == std::future_status::ready;
    CheckTrue(what, isPrompt);
    if (!isPrompt && held)
    {
        held->reply.set_value("late");
    }
    stopping.wait();
    CheckTrue("  not running after Stop", !srv.IsRunning());
    CheckEq("  no connections after Stop", srv.ConnectionCount(), 0);
}

bool Connect(PipeServer &srv, PipeClient &client)
{
    const bool isUp = srv.Start(GetCurrentProcessId()) && client.Open(srv.PipeName());
    CheckTrue("  server up, client connected", isUp);
    return isUp;
}

void TestRoundTripAndFraming()
{
    PipeServer srv;
    PipeClient client;
    if (!Connect(srv, client))
    {
        return;
    }
    client.Send("one\n");
    ExpectExchange("round trip", srv, client, "one", "reply one");

    // The second line waits for the first answer: that is what keeps the
    // replies in request order.
    client.Send("two\nthree\n");
    ExpectExchange("two lines in one write: first", srv, client, "two", "reply two");
    ExpectExchange("two lines in one write: second", srv, client, "three", "reply three");

    // Had the first half been queued by itself, it would be the next request.
    client.Send("spl");
    CheckTrue("split line: first half read by the server", client.Flush());
    client.Send("it\n");
    ExpectExchange("split line: joined", srv, client, "split", "reply split");

    client.Send("crlf\r\n");
    ExpectExchange("CRLF stripped", srv, client, "crlf", "reply crlf");

    client.Send("\n\r\nafter\n");
    ExpectExchange("empty lines ignored", srv, client, "after", "reply after");
}

// The client reads only once the server has finished with the connection, so a
// drop that discards the unread error cannot pass by luck of timing.
void TestOverLongLine()
{
    PipeServer srv;
    PipeClient client;
    if (!Connect(srv, client))
    {
        return;
    }
    client.Send(std::string(kLineCap, 'x') + "\n");
    const Request atCap = NextRequest(srv);
    CheckEq("line at the cap is accepted", atCap ? static_cast<long long>(atCap->line.size()) : -1,
            static_cast<long long>(kLineCap));
    std::string reply;
    if (atCap)
    {
        atCap->reply.set_value("fits");
        client.RecvLine(reply);
    }
    CheckStr("line at the cap is answered", reply, "fits");

    CheckTrue("over-long line sent", client.Send(std::string(kLineCap + 1, 'x')));
    CheckTrue("over-long line: server ends the connection",
              WaitFor([&] { return srv.ConnectionCount() == 0; }));
    CheckResult("over-long line: error reply arrives", client.RecvLine(reply), IoResult::Ok);
    CheckStr("over-long line: error text", reply,
             "{\"ok\":false,\"error\":\"request line too long\"}");
    CheckResult("over-long line: then the pipe is closed", client.RecvLine(reply),
                IoResult::Closed);
    std::vector<Request> taken;
    srv.TakePending(taken);
    CheckEq("over-long line: never queued", static_cast<long long>(taken.size()), 0);
}

void TestTwoClients()
{
    PipeServer srv;
    PipeClient first;
    PipeClient second;
    if (!Connect(srv, first) || !second.Open(srv.PipeName()))
    {
        CheckTrue("second client connects", false);
        return;
    }
    CheckTrue("both clients counted", WaitFor([&] { return srv.ConnectionCount() == 2; }));

    // Answered newest first: neither client waits for the other.
    first.Send("from first\n");
    const Request held = NextRequest(srv);
    second.Send("from second\n");
    ExpectExchange("second client served while the first waits", srv, second, "from second", "2");
    std::string reply;
    if (held)
    {
        held->reply.set_value("1");
        first.RecvLine(reply);
    }
    CheckStr("first client gets its own reply", reply, "1");

    first.Close();
    CheckTrue("disconnect lowers the count", WaitFor([&] { return srv.ConnectionCount() == 1; }));
    second.Send("still here\n");
    ExpectExchange("other client unaffected", srv, second, "still here", "ok");
}

void TestStopWithIdleClient()
{
    PipeServer srv;
    PipeClient client;
    if (!Connect(srv, client))
    {
        return;
    }
    CheckTrue("client accepted", WaitFor([&] { return srv.ConnectionCount() == 1; }));
    CheckStopIsPrompt("Stop with an idle client", srv);
    std::string line;
    CheckResult("idle client sees the pipe close", client.RecvLine(line), IoResult::Closed);
}

void TestStopWithWaitingRequest()
{
    PipeServer srv;
    PipeClient client;
    if (!Connect(srv, client))
    {
        return;
    }
    client.Send("never answered\n");
    const Request held = NextRequest(srv);
    CheckStopIsPrompt("Stop with a waiting request", srv, held);
    // Read only after Stop has returned: the reply must outlive the server end.
    std::string line;
    CheckResult("waiter gets a reply", client.RecvLine(line), IoResult::Ok);
    CheckStr("waiter told about the shutdown", line,
             "{\"ok\":false,\"error\":\"debugger is shutting down\"}");
    CheckResult("then the pipe is closed", client.RecvLine(line), IoResult::Closed);
}

// The reply is larger than the pipe buffer, so the server's write is still
// pending when Stop is called and the client never reads a byte of it.
void TestStopWithClientThatNeverReads()
{
    PipeServer srv;
    PipeClient client;
    if (!Connect(srv, client))
    {
        return;
    }
    client.Send("big\n");
    const Request req = NextRequest(srv);
    if (!req)
    {
        return;
    }
    req->reply.set_value(std::string(4 * kLineCap, 'r'));
    CheckTrue("reply write under way", WaitFor([&] { return client.UnreadBytes() > 0; }));
    CheckStopIsPrompt("Stop with a client that never reads", srv);

    // The old client still holds its end. The name must be free regardless.
    PipeClient next;
    CheckTrue("Start again beside a lingering client", srv.Start(GetCurrentProcessId()));
    CheckTrue("new client connects", next.Open(srv.PipeName()));
    next.Send("fresh\n");
    ExpectExchange("restarted server answers", srv, next, "fresh", "ok");
}

void TestStartIsIdempotent()
{
    PipeServer srv;
    PipeClient client;
    if (!Connect(srv, client))
    {
        return;
    }
    CheckTrue("second Start succeeds", srv.Start(GetCurrentProcessId()));
    client.Send("same server\n");
    ExpectExchange("existing client survives it", srv, client, "same server", "ok");
    client.Close();
    CheckStopIsPrompt("one Stop ends it", srv);
    CheckTrue("client refused after Stop", !client.Open(srv.PipeName()));
    CheckEq("the pipe is gone", client.OpenError(), ERROR_FILE_NOT_FOUND);
}

}

int main()
{
    return test::RunTests({
        { "round trip and framing", TestRoundTripAndFraming },
        { "over-long line", TestOverLongLine },
        { "two clients", TestTwoClients },
        { "stop: idle client", TestStopWithIdleClient },
        { "stop: waiting request", TestStopWithWaitingRequest },
        { "stop: client never reads", TestStopWithClientThatNeverReads },
        { "start is idempotent", TestStartIsIdempotent },
    });
}
