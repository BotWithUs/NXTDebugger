// Tap tests: the topic listener registry (src/rpc/TopicRegistry.cpp), then the
// real TapClient, RpcClient and DrawHistoryFeed against a private pipe server.
// The pipe carries this process's own pid, so no agent can be on the other end.
//
// Same no-framework shape as LayerTests.cpp: each CHECK prints what it compared
// and the exit code is the failure count. Expected values are written out.

#include "panels/DrawHistoryFeed.h"
#include "rpc/MsgPack.h"
#include "rpc/RpcClient.h"
#include "rpc/TapClient.h"
#include "rpc/TopicRegistry.h"

#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace
{

using namespace nxtdbg;
using nxt::rpc::msgpack::Reader;
using nxt::rpc::msgpack::Writer;
using rpc::ListenerId;
using rpc::SubscriptionState;

using Bytes = std::vector<uint8_t>;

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
    std::printf("%s  %-56s got \"%s\", want \"%s\"\n", isOk ? "PASS" : "FAIL", what, got.c_str(),
                want.c_str());
    if (!isOk)
    {
        ++failures;
    }
}

bool WaitFor(const std::function<bool()> &isDone)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!isDone())
    {
        if (std::chrono::steady_clock::now() > deadline)
        {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

int State(SubscriptionState s)
{
    return static_cast<int>(s);
}

// --- registry ------------------------------------------------------------------

void TestTwoListeners()
{
    rpc::TopicRegistry reg;
    std::string calls;
    std::string last;
    bool isFirst = false;
    const ListenerId a = reg.Add("t", [&](const uint8_t *, uint32_t) { calls += 'a'; }, isFirst);
    CheckEq("the first listener needs the wire", isFirst, 1);
    const ListenerId b = reg.Add("t", [&](const uint8_t *, uint32_t) { calls += 'b'; }, isFirst);
    CheckEq("the second one does not", isFirst, 0);
    reg.Dispatch("t", nullptr, 0);
    reg.Dispatch("other", nullptr, 0);
    CheckStr("both are called", calls, "ab");

    reg.Remove(a, last);
    CheckStr("one leaving keeps the subscription", last, "");
    reg.Dispatch("t", nullptr, 0);
    CheckStr("the other is still called", calls, "abb");
    reg.Remove(a, last);
    CheckStr("leaving twice does nothing", last, "");
    reg.Remove(b, last);
    CheckStr("the last one leaving ends it", last, "t");
    reg.Dispatch("t", nullptr, 0);
    CheckStr("nobody is called", calls, "abb");
    CheckEq("the registry is empty", reg.IsEmpty(), 1);
}

void TestRegistryStates()
{
    rpc::TopicRegistry reg;
    bool isFirst = false;
    const ListenerId a = reg.Add("t", {}, isFirst);
    reg.NoteRequest("t", 5);
    CheckEq("pending until answered", State(reg.StateOf(a)), State(SubscriptionState::Pending));
    reg.NoteReply(4, true);
    CheckEq("another reply does not count", State(reg.StateOf(a)), State(SubscriptionState::Pending));
    reg.NoteReply(5, true);
    CheckEq("confirmed", State(reg.StateOf(a)), State(SubscriptionState::Active));
    const ListenerId b = reg.Add("t", {}, isFirst);
    CheckEq("a later listener shares it", State(reg.StateOf(b)), State(SubscriptionState::Active));

    reg.Clear();
    CheckEq("cleared", State(reg.StateOf(a)), State(SubscriptionState::None));
    const ListenerId c = reg.Add("t", {}, isFirst);
    CheckEq("needs the wire again", isFirst, 1);
    CheckEq("ids are never reused", c != a && c != b, 1);
    reg.NoteRequest("t", 6);
    reg.NoteReply(5, true);
    CheckEq("an old reply does not confirm it", State(reg.StateOf(c)), State(SubscriptionState::Pending));
    reg.NoteReply(6, false);
    CheckEq("refused", State(reg.StateOf(c)), State(SubscriptionState::Refused));
}

// Removing a listener must wait for its running callback and allow no later one.
void TestRemoveWaitsForCallback()
{
    rpc::TopicRegistry reg;
    std::atomic<bool> hasEntered{false};
    std::atomic<bool> hasLeft{false};
    bool isFirst = false;
    const ListenerId a = reg.Add("t", [&](const uint8_t *, uint32_t)
    {
        hasEntered = true;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        hasLeft = true;
    }, isFirst);
    std::jthread reader([&] { reg.Dispatch("t", nullptr, 0); });
    WaitFor([&] { return hasEntered.load(); });
    std::string last;
    reg.Remove(a, last);
    CheckEq("the callback had finished when Remove returned", hasLeft.load(), 1);
}

// A push already on its way to two listeners must skip the one removed meanwhile.
void TestRemoveDuringDispatch()
{
    rpc::TopicRegistry reg;
    std::atomic<bool> hasEntered{false};
    std::atomic<bool> canLeave{false};
    std::atomic<int>  late{0};
    bool isFirst = false;
    reg.Add("t", [&](const uint8_t *, uint32_t)
    {
        hasEntered = true;
        WaitFor([&] { return canLeave.load(); });
    }, isFirst);
    const ListenerId b = reg.Add("t", [&](const uint8_t *, uint32_t) { ++late; }, isFirst);
    {
        std::jthread reader([&] { reg.Dispatch("t", nullptr, 0); });
        WaitFor([&] { return hasEntered.load(); });
        std::string last;
        reg.Remove(b, last);
        canLeave = true;
    }
    CheckEq("a removed listener is skipped mid-dispatch", late.load(), 0);
}

// --- pipe server ---------------------------------------------------------------

// Two instances of the agent's pipe name, answering every request. Subscribes
// are logged, and a request can be echoed as an rpc.tap push before its reply.
class PipeServer
{
public:
    enum class Answer { Accept, SayNotOk, SayError, Hangup };

    explicit PipeServer(Answer answer = Answer::Accept) : answer_(answer)
    {
        for (Instance &inst : instances_)
        {
            inst.stop   = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            inst.pipe   = MakePipe();
            inst.thread = std::jthread([this, &inst] { Serve(inst); });
        }
    }

    ~PipeServer()
    {
        isStopping_ = true;
        for (Instance &inst : instances_)
        {
            SetEvent(inst.stop);
        }
        for (Instance &inst : instances_)
        {
            inst.thread.join();
            CloseHandle(inst.pipe);
            CloseHandle(inst.stop);
        }
    }

    // Hang up on every client, then keep listening.
    void DropClients()
    {
        for (Instance &inst : instances_)
        {
            DisconnectNamedPipe(inst.pipe);
        }
    }

    // One push frame to every client that subscribed.
    void Push(const Bytes &data, const char *topic = "rpc.tap")
    {
        const Bytes frame = PushFrame(data, topic);
        for (Instance &inst : instances_)
        {
            if (inst.isSubscribed)
            {
                SendRaw(inst, frame);
            }
        }
    }

    void PushRaw(const Bytes &body)
    {
        for (Instance &inst : instances_)
        {
            if (inst.isSubscribed)
            {
                SendRaw(inst, body);
            }
        }
    }

    // A length prefix with no body behind it.
    void PushLength(uint32_t len)
    {
        for (Instance &inst : instances_)
        {
            if (inst.isSubscribed)
            {
                WriteBytes(inst, &len, sizeof(len));
            }
        }
    }

    // "+topic" per subscribe and "-topic" per unsubscribe, in order.
    std::string Log()
    {
        std::lock_guard lock(mx_);
        return log_;
    }

    int     Connections() const { return connections_; }
    int64_t LastCallId()  const { return lastCallId_; }
    void SetAnswer(Answer answer) { answer_ = answer; }
    void SetEchoing(bool isEchoing) { isEchoing_ = isEchoing; }

    static Bytes PushFrame(const Bytes &data, const char *topic)
    {
        Bytes  out(data.size() + 256);
        Writer w(out.data(), out.size());
        w.WriteMapHeader(2);
        w.WriteCStr("topic"); w.WriteCStr(topic);
        w.WriteCStr("data");  w.WriteRaw(data.data(), static_cast<uint32_t>(data.size()));
        out.resize(w.BytesWritten());
        return out;
    }

private:
    struct Instance
    {
        HANDLE            pipe = INVALID_HANDLE_VALUE;
        HANDLE            stop = nullptr;
        std::mutex        writeMx;
        std::atomic<bool> isSubscribed{false};
        std::jthread      thread;
    };

    static HANDLE MakePipe()
    {
        wchar_t name[64];
        std::swprintf(name, 64, L"\\\\.\\pipe\\BotWithUs_%lu", GetCurrentProcessId());
        return CreateNamedPipeW(name, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_REJECT_REMOTE_CLIENTS,
                                2, 65536, 65536, 0, nullptr);
    }

    // Finish an overlapped call; false on failure or when the server stops.
    static bool Finish(Instance &inst, OVERLAPPED &ov, BOOL isDone, DWORD &outBytes)
    {
        if (!isDone && GetLastError() != ERROR_IO_PENDING)
        {
            return false;
        }
        const HANDLE waits[2] = {ov.hEvent, inst.stop};
        if (WaitForMultipleObjects(2, waits, FALSE, INFINITE) != WAIT_OBJECT_0)
        {
            CancelIoEx(inst.pipe, &ov);
            GetOverlappedResult(inst.pipe, &ov, &outBytes, TRUE);
            return false;
        }
        return GetOverlappedResult(inst.pipe, &ov, &outBytes, FALSE) != FALSE;
    }

    static bool ReadAll(Instance &inst, void *out, DWORD len, HANDLE event)
    {
        for (DWORD got = 0; got < len;)
        {
            OVERLAPPED ov{};
            ov.hEvent = event;
            DWORD n = 0;
            const BOOL isDone = ReadFile(inst.pipe, static_cast<uint8_t *>(out) + got, len - got,
                                         nullptr, &ov);
            if (!Finish(inst, ov, isDone, n) || n == 0)
            {
                return false;
            }
            got += n;
        }
        return true;
    }

    static void SendRaw(Instance &inst, const Bytes &body)
    {
        Bytes frame(4 + body.size());
        const uint32_t len = static_cast<uint32_t>(body.size());
        std::memcpy(frame.data(), &len, 4);
        std::copy(body.begin(), body.end(), frame.begin() + 4);
        WriteBytes(inst, frame.data(), static_cast<DWORD>(frame.size()));
    }

    static void WriteBytes(Instance &inst, const void *bytes, DWORD len)
    {
        std::lock_guard lock(inst.writeMx);
        OVERLAPPED ov{};
        ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        DWORD n = 0;
        const BOOL isDone = WriteFile(inst.pipe, bytes, len, nullptr, &ov);
        Finish(inst, ov, isDone, n);
        CloseHandle(ov.hEvent);
    }

    void Serve(Instance &inst)
    {
        const HANDLE event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        while (!isStopping_)
        {
            OVERLAPPED ov{};
            ov.hEvent = event;
            ResetEvent(event);
            DWORD n = 0;
            const BOOL isDone = ConnectNamedPipe(inst.pipe, &ov);
            const bool isIn   = !isDone && GetLastError() == ERROR_PIPE_CONNECTED;
            if (isIn || Finish(inst, ov, isDone, n))
            {
                ++connections_;
                while (answer_ != Answer::Hangup && ServeOne(inst, event))
                {
                }
            }
            inst.isSubscribed = false;
            DisconnectNamedPipe(inst.pipe);
        }
        CloseHandle(event);
    }

    struct Request
    {
        std::string method;
        std::string topic;
        int64_t     id = 0;
        Bytes       params;
    };

    static Request Parse(const Bytes &body)
    {
        Request  req;
        Reader   r(body.data(), body.size());
        uint32_t n = 0;
        r.ReadMapHeader(n);
        for (uint32_t i = 0; i < n; ++i)
        {
            const char *s  = nullptr;
            uint32_t    sn = 0;
            r.ReadString(s, sn);
            const std::string key(s, sn);
            const size_t start = r.Pos();
            r.SkipValue();
            Reader value(body.data() + start, r.Pos() - start);
            if (key == "method" && value.ReadString(s, sn))
            {
                req.method.assign(s, sn);
            }
            else if (key == "id")
            {
                value.ReadInt(req.id);
            }
            else if (key == "params")
            {
                req.params.assign(body.begin() + static_cast<ptrdiff_t>(start),
                                  body.begin() + static_cast<ptrdiff_t>(r.Pos()));
                uint32_t count = 0;
                if (value.ReadMapHeader(count) && value.ReadString(s, sn)
                    && value.ReadArrayHeader(count) && value.ReadString(s, sn))
                {
                    req.topic.assign(s, sn);
                }
            }
        }
        return req;
    }

    bool ServeOne(Instance &inst, HANDLE event)
    {
        uint32_t len = 0;
        if (!ReadAll(inst, &len, 4, event) || len == 0 || len > 1024 * 1024)
        {
            return false;
        }
        Bytes body(len);
        if (!ReadAll(inst, body.data(), len, event))
        {
            return false;
        }
        const Request req = Parse(body);
        if (req.method.starts_with("_debug."))
        {
            const bool isSubscribe = req.method == "_debug.subscribe";
            {
                std::lock_guard lock(mx_);
                log_ += (isSubscribe ? "+" : "-") + req.topic + " ";
            }
            inst.isSubscribed = isSubscribe;
        }
        else
        {
            lastCallId_ = req.id;
            if (isEchoing_)
            {
                // Well before the reply, as the real order can be.
                Push(TapOf(req));
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
        }
        SendRaw(inst, ReplyTo(req.id));
        return true;
    }

    static Bytes TapOf(const Request &req)
    {
        Bytes  out(req.params.size() + 256);
        Writer w(out.data(), out.size());
        w.WriteMapHeader(3);
        w.WriteCStr("method"); w.WriteCStr(req.method.c_str());
        w.WriteCStr("id");     w.WriteInt(req.id);
        w.WriteCStr("params");
        req.params.empty() ? w.WriteNil()
                           : w.WriteRaw(req.params.data(), static_cast<uint32_t>(req.params.size()));
        out.resize(w.BytesWritten());
        return out;
    }

    Bytes ReplyTo(int64_t id) const
    {
        Bytes  out(128);
        Writer w(out.data(), out.size());
        w.WriteMapHeader(2);
        w.WriteCStr("id"); w.WriteInt(id);
        if (answer_ == Answer::SayError)
        {
            w.WriteCStr("error"); w.WriteCStr("no");
        }
        else
        {
            w.WriteCStr("result"); w.WriteMapHeader(1);
            w.WriteCStr("ok"); w.WriteBool(answer_ != Answer::SayNotOk);
        }
        out.resize(w.BytesWritten());
        return out;
    }

    Instance             instances_[2];
    std::atomic<Answer>  answer_;
    std::atomic<bool>    isEchoing_{true};
    std::atomic<bool>    isStopping_{false};
    std::atomic<int>     connections_{0};
    std::atomic<int64_t> lastCallId_{0};
    std::mutex           mx_;
    std::string          log_;
};

uint32_t Pid()
{
    return GetCurrentProcessId();
}

Bytes ParamsWithKey(const char *key)
{
    Bytes  out(64);
    Writer w(out.data(), out.size());
    w.WriteMapHeader(1);
    w.WriteCStr("key"); w.WriteCStr(key);
    out.resize(w.BytesWritten());
    return out;
}

Bytes TapSet(const char *key, int64_t id = 77)
{
    const Bytes params = ParamsWithKey(key);
    Bytes  out(256);
    Writer w(out.data(), out.size());
    w.WriteMapHeader(3);
    w.WriteCStr("method"); w.WriteCStr("debug_draw_set");
    w.WriteCStr("id");     w.WriteInt(id);
    w.WriteCStr("params"); w.WriteRaw(params.data(), static_cast<uint32_t>(params.size()));
    out.resize(w.BytesWritten());
    return out;
}

// --- TapClient -----------------------------------------------------------------

void TestWireSubscriptions()
{
    PipeServer server;
    rpc::TapClient tap;
    tap.Maintain(Pid(), 1000);
    CheckEq("connected", tap.IsConnected(), 1);
    std::atomic<int> a{0};
    std::atomic<int> b{0};
    const ListenerId la = tap.Subscribe("rpc.tap", [&](const uint8_t *, uint32_t) { ++a; });
    const ListenerId lb = tap.Subscribe("rpc.tap", [&](const uint8_t *, uint32_t) { ++b; });
    CheckEq("confirmed", WaitFor([&] { return tap.StateOf(lb) == SubscriptionState::Active; }), 1);
    server.Push(TapSet("x"));
    CheckEq("both listeners get the push", WaitFor([&] { return a == 1 && b == 1; }), 1);

    server.PushRaw({0x82, 0xA5, 't', 'o', 'p', 'i', 'c', 0xDB, 0xFF});
    server.PushRaw({0xC1});
    server.PushRaw({0x81, 0xA5, 't', 'o', 'p', 'i', 'c', 0xA7, 'r', 'p', 'c', '.', 't', 'a', 'p'});
    CheckEq("damaged frames do not end the tap, no data is a push",
            WaitFor([&] { return a == 2 && b == 2; }), 1);

    tap.Unsubscribe(la);
    server.Push(TapSet("x"));
    CheckEq("the other one stays", WaitFor([&] { return b == 3; }), 1);
    CheckEq("the one that left got nothing", a.load(), 2);
    tap.Unsubscribe(lb);
    tap.Unsubscribe(lb);
    CheckEq("the last one ends the subscription",
            WaitFor([&] { return server.Log() == "+rpc.tap -rpc.tap "; }), 1);
}

void TestRefusals()
{
    for (const auto answer : {PipeServer::Answer::SayNotOk, PipeServer::Answer::SayError})
    {
        PipeServer server(answer);
        rpc::TapClient tap;
        tap.Maintain(Pid(), 1000);
        const ListenerId l = tap.Subscribe("rpc.tap", {});
        CheckEq("a refused subscribe is not called active",
                WaitFor([&] { return tap.StateOf(l) == SubscriptionState::Refused; }), 1);
    }
}

void TestDropAndReconnect()
{
    PipeServer server;
    rpc::TapClient tap;
    tap.Maintain(Pid(), 1000);
    const ListenerId l = tap.Subscribe("rpc.tap", {});
    WaitFor([&] { return tap.StateOf(l) == SubscriptionState::Active; });
    server.DropClients();
    CheckEq("a dead reader is noticed", WaitFor([&] { return !tap.IsConnected(); }), 1);
    CheckEq("its listener is not active", State(tap.StateOf(l)), State(SubscriptionState::None));
    CheckEq("nor the status", static_cast<int>(tap.LastStatus()),
            static_cast<int>(rpc::TapStatus::Disconnected));
    tap.Maintain(Pid(), 1999);
    CheckEq("no reconnect within the interval", tap.IsConnected(), 0);
    CheckEq("reconnects after it", WaitFor([&]
    {
        tap.Maintain(Pid(), 2000);
        return tap.IsConnected();
    }), 1);
    CheckEq("the old listener is gone", State(tap.StateOf(l)), State(SubscriptionState::None));
    tap.Maintain(0, 2001);
    CheckEq("detaching disconnects", tap.IsConnected(), 0);
}

// A server that accepts and hangs up must not be hammered once per frame.
void TestNoReconnectStorm()
{
    PipeServer server(PipeServer::Answer::Hangup);
    rpc::TapClient tap;
    bool isDropped = true;
    for (uint64_t now = 1000; now < 3000 && isDropped; now += 10)   // 200 frames over 2 s
    {
        tap.Maintain(Pid(), now);
        isDropped = WaitFor([&] { return !tap.IsConnected(); });
    }
    CheckEq("each hang-up is noticed", isDropped, 1);
    CheckEq("two connections in two seconds", WaitFor([&] { return server.Connections() == 2; }), 1);
}

// Neither length can be a frame, so nothing after it can be trusted either.
void TestBadFrameLength()
{
    for (const uint32_t len : {0u, 4u * 1024 * 1024 + 1})
    {
        PipeServer server;
        rpc::TapClient tap;
        tap.Maintain(Pid(), 1000);
        const ListenerId l = tap.Subscribe("rpc.tap", {});
        WaitFor([&] { return tap.StateOf(l) == SubscriptionState::Active; });
        CheckEq("subscribed before the bad length", tap.IsConnected(), 1);
        server.PushLength(len);
        CheckEq("a bad frame length ends the connection",
                WaitFor([&] { return !tap.IsConnected(); }), 1);
    }
}

// The retry delay belongs to the client that failed, not to the next one.
void TestNewPidConnectsAtOnce()
{
    PipeServer server;
    rpc::TapClient tap;
    tap.Maintain(Pid() + 1, 1000);   // pids are multiples of 4, so nobody serves this one
    CheckEq("no server for the first pid", tap.IsConnected(), 0);
    tap.Maintain(Pid(), 1001);
    CheckEq("another pid does not wait for the retry", tap.IsConnected(), 1);
}

// The server's buffer holds nothing and it never reads, so the write cannot
// finish. It stays connected, so only the failed write can mark the tap broken.
void TestStuckWrite()
{
    wchar_t name[64];
    std::swprintf(name, 64, L"\\\\.\\pipe\\BotWithUs_%lu", GetCurrentProcessId());
    const HANDLE pipe = CreateNamedPipeW(name, PIPE_ACCESS_DUPLEX,
                                         PIPE_TYPE_BYTE | PIPE_REJECT_REMOTE_CLIENTS, 1, 0, 0, 0,
                                         nullptr);
    const HANDLE returned = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    std::atomic<bool> isRescued{false};
    {
        rpc::TapClient tap;
        tap.Maintain(Pid(), 1000);
        CheckEq("connected to a server that never reads", tap.IsConnected(), 1);
        // Without a timeout Subscribe would hang the suite, so end it from here.
        std::jthread rescuer([&]
        {
            if (WaitForSingleObject(returned, 3000) == WAIT_TIMEOUT)
            {
                isRescued = true;
                DisconnectNamedPipe(pipe);
            }
        });
        const ListenerId l = tap.Subscribe("rpc.tap", {});
        SetEvent(returned);
        rescuer.join();
        CheckEq("a stuck subscribe gives up by itself", isRescued.load(), 0);
        CheckEq("and reports no listener", static_cast<long long>(l), 0);
        CheckEq("and the connection counts as broken", tap.IsConnected(), 0);
    }
    CloseHandle(returned);
    CloseHandle(pipe);
}

// Disconnect joins the reader while callbacks are running.
void TestDisconnectUnderLoad()
{
    PipeServer server;
    rpc::TapClient tap;
    std::atomic<int> calls{0};
    tap.Maintain(Pid(), 1000);
    tap.Subscribe("rpc.tap", [&](const uint8_t *, uint32_t)
    {
        ++calls;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    });
    WaitFor([&] { return server.Log() == "+rpc.tap "; });
    std::jthread pusher([&](std::stop_token stop)
    {
        while (!stop.stop_requested())
        {
            server.Push(TapSet("x"));
        }
    });
    WaitFor([&] { return calls > 5; });
    tap.Disconnect();
    const int atReturn = calls;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CheckEq("callbacks ran, and none after Disconnect", atReturn > 5 && calls == atReturn, 1);
}

// --- DrawHistoryFeed -------------------------------------------------------------

panels::HistoryView View(const panels::DrawHistoryFeed &feed)
{
    panels::HistoryView v;
    feed.history.Refresh(v, true);
    return v;
}

// One frame of App::Update.
void Frame(panels::DrawHistoryFeed &feed, rpc::TapClient &tap, uint64_t nowMs, bool isOpen = true)
{
    tap.Maintain(Pid(), nowMs);
    panels::UpdateDrawHistoryFeed(feed, tap, Pid(), isOpen);
}

// Each try is one retry interval later: a server that has just hung up may not be
// listening again yet.
bool WaitActive(panels::DrawHistoryFeed &feed, rpc::TapClient &tap, uint64_t nowMs)
{
    return WaitFor([&]
    {
        Frame(feed, tap, nowMs);
        nowMs += rpc::TapClient::kRetryIntervalMs;
        return View(feed).listeningSince != 0;
    });
}

// The pid is already known when the first connect fails, and stays the same.
void TestFeedConnectFailsFirst()
{
    panels::DrawHistoryFeed feed;
    rpc::TapClient tap;
    Frame(feed, tap, 1000);
    CheckEq("no server: not connected", tap.IsConnected(), 0);
    CheckEq("and not claimed as listening", static_cast<long long>(View(feed).listeningSince), 0);
    PipeServer server;
    CheckEq("subscribes once a later connect works", WaitActive(feed, tap, 2000), 1);
    server.Push(TapSet("x"));
    CheckEq("and records", WaitFor([&] { return View(feed).calls.size() == 1; }), 1);
}

void TestFeedFollowsPanel()
{
    PipeServer server;
    panels::DrawHistoryFeed feed;
    rpc::TapClient tap;
    Frame(feed, tap, 1000, false);
    CheckEq("closed panel: no subscription", State(feed.state), State(SubscriptionState::None));
    WaitActive(feed, tap, 1000);
    std::atomic<int> other{0};
    const ListenerId l = tap.Subscribe("rpc.tap", [&](const uint8_t *, uint32_t) { ++other; });
    Frame(feed, tap, 1000, false);
    server.Push(TapSet("x"));
    CheckEq("closing it leaves the other panel's listener", WaitFor([&] { return other == 1; }), 1);
    CheckEq("and records nothing more", static_cast<long long>(View(feed).calls.size()), 0);
    CheckStr("with nothing sent", server.Log(), "+rpc.tap ");
    tap.Unsubscribe(l);
    CheckEq("the last to leave unsubscribes",
            WaitFor([&] { return server.Log() == "+rpc.tap -rpc.tap "; }), 1);
}

void TestFeedReconnects()
{
    PipeServer server;
    panels::DrawHistoryFeed feed;
    rpc::TapClient tap;
    WaitActive(feed, tap, 1000);
    server.Push(TapSet("before"));
    WaitFor([&] { return View(feed).calls.size() == 1; });
    server.DropClients();
    WaitFor([&] { return !tap.IsConnected(); });
    Frame(feed, tap, 1500);
    CheckEq("not listening while down", static_cast<long long>(View(feed).listeningSince), 0);
    CheckEq("listens again on the same pid", WaitActive(feed, tap, 2000), 1);
    server.Push(TapSet("after"));
    CheckEq("records again", WaitFor([&] { return View(feed).calls.size() == 3; }), 1);
    const panels::HistoryView v = View(feed);
    CheckEq("with the gap in between",
            v.calls.size() == 3 && v.calls[1]->outcome == panels::DrawOutcome::Gap, 1);

    panels::UpdateDrawHistoryFeed(feed, tap, 0, true);
    CheckEq("another client starts empty", static_cast<long long>(View(feed).calls.size()), 0);
}

// The push arrives before the reply, so the call has to be noted before the send.
void TestOwnCallEndToEnd()
{
    PipeServer server;
    panels::DrawHistoryFeed feed;
    rpc::TapClient tap;
    WaitActive(feed, tap, 1000);
    rpc::RpcClient client;
    client.Connect(Pid());
    panels::ObserveOwnCalls(feed.history, client);
    const Bytes params = ParamsWithKey("mine");
    Bytes reply;
    const rpc::CallStatus status = client.Call("debug_draw_set", params.data(),
                                               static_cast<uint32_t>(params.size()), reply, 2000);
    CheckEq("the call went through", static_cast<int>(status), static_cast<int>(rpc::CallStatus::Ok));
    client.Call("debug_draw_clear_all", nullptr, 0, reply, 2000);
    server.Push(TapSet("theirs"));
    WaitFor([&] { return View(feed).calls.size() == 3; });
    const panels::HistoryView v = View(feed);
    CheckEq("three calls seen", static_cast<long long>(v.calls.size()), 3);
    if (v.calls.size() == 3)
    {
        CheckEq("ours, with parameters", v.calls[0]->isOwn, 1);
        CheckEq("ours, without", v.calls[1]->isOwn, 1);
        CheckEq("theirs", v.calls[2]->isOwn, 0);
    }
}

// Another client's debug_draw_set, identical to the last one we sent. 1 when it
// is taken for ours, 0 when not, -1 when it never arrived.
int PushedAsOwn(PipeServer &server, const panels::DrawHistoryFeed &feed)
{
    const uint64_t before = View(feed).revision;
    server.Push(TapSet("same", server.LastCallId()));
    if (!WaitFor([&] { return View(feed).revision != before; }))
    {
        return -1;
    }
    const panels::HistoryView v = View(feed);
    return v.calls.empty() ? -1 : v.calls.back()->isOwn;
}

// Calls of ours that the tap never delivered must not hide another client's.
void TestUndeliveredOwnCalls()
{
    PipeServer server;
    server.SetEchoing(false);
    panels::DrawHistoryFeed feed;
    rpc::TapClient tap;
    rpc::RpcClient client;
    client.Connect(Pid());
    panels::ObserveOwnCalls(feed.history, client);
    const auto send = [&]
    {
        const Bytes params = ParamsWithKey("same");
        Bytes reply;
        client.Call("debug_draw_set", params.data(), static_cast<uint32_t>(params.size()), reply,
                    2000);
    };

    Frame(feed, tap, 1000, false);
    send();
    Frame(feed, tap, 1000);
    WaitFor([&] { return tap.StateOf(feed.listener) == SubscriptionState::Active; });
    CheckEq("sent while closed, seen before the next frame: not ours", PushedAsOwn(server, feed), 0);
    WaitActive(feed, tap, 1000);
    CheckEq("sent while closed, seen after it: not ours", PushedAsOwn(server, feed), 0);

    send();
    CheckEq("sent while subscribed: ours", PushedAsOwn(server, feed), 1);

    send();
    Frame(feed, tap, 1000, false);
    WaitActive(feed, tap, 1000);
    CheckEq("panel closed and reopened since: not ours", PushedAsOwn(server, feed), 0);

    send();
    server.DropClients();
    WaitFor([&] { return !tap.IsConnected(); });
    WaitActive(feed, tap, 2000);
    CheckEq("reconnected since: not ours", PushedAsOwn(server, feed), 0);
}

}   // namespace

int main()
{
    TestTwoListeners();
    TestRegistryStates();
    TestRemoveWaitsForCallback();
    TestRemoveDuringDispatch();
    TestWireSubscriptions();
    TestRefusals();
    TestDropAndReconnect();
    TestNoReconnectStorm();
    TestBadFrameLength();
    TestNewPidConnectsAtOnce();
    TestStuckWrite();
    TestDisconnectUnderLoad();
    TestFeedConnectFailsFirst();
    TestFeedFollowsPanel();
    TestFeedReconnects();
    TestOwnCallEndToEnd();
    TestUndeliveredOwnCalls();
    std::printf("%d failure(s)\n", failures);
    return failures;
}
