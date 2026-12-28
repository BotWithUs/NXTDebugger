#pragma once
#include "Check.h"
#include "PipeIo.h"

#include "ctl/JsonOut.h"
#include "ctl/MsgPackJson.h"

#include <Windows.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// The agent's end of the RPC pipe, for the test's own pid: records every
// request and answers it, with an error for the methods told to refuse.
namespace test
{

using nxtdbg::ctl::JsonValue;

struct AgentCall
{
    std::string method;
    JsonValue   params;
    int         connection = 0;   // which accepted connection it came in on
};

class FakeAgent
{
public:
    FakeAgent() = default;
    FakeAgent(const FakeAgent &)            = delete;
    FakeAgent &operator=(const FakeAgent &) = delete;
    ~FakeAgent() { Stop(); }

    // One pipe instance, so nobody else can join once the test has connected.
    // Another process that gets in first is dropped, and the test's own connect
    // is retried until it is through.
    bool Start()
    {
        wchar_t name[64];
        std::swprintf(name, 64, L"\\\\.\\pipe\\BotWithUs_%lu", GetCurrentProcessId());
        stopEvent = OwnedHandle(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        pipe      = OwnedHandle(CreateNamedPipeW(
            name, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1,
            64 * 1024, 64 * 1024, 0, nullptr));
        if (!stopEvent.IsValid() || !pipe.IsValid())
        {
            return false;
        }
        server = std::jthread([this] { Serve(); });
        return true;
    }

    // Signal, join, then close: the handles stay valid while the thread runs.
    void Stop()
    {
        if (server.joinable())
        {
            SetEvent(stopEvent.Get());
            server.join();
        }
        pipe.Reset();
        stopEvent.Reset();
    }

    void Refuse(const std::string &method, const std::string &error)
    {
        std::lock_guard lock(mutex);
        refusals[method] = error;
    }

    // The result `method` returns from now on, instead of an empty map.
    void Answer(const std::string &method, JsonValue result)
    {
        std::lock_guard lock(mutex);
        answers[method] = std::move(result);
    }

    // Every batch reply reports one item dropped, for `error`.
    void DropOnePerBatch(const std::string &error)
    {
        std::lock_guard lock(mutex);
        dropError = error;
    }

    void AcceptAll()
    {
        std::lock_guard lock(mutex);
        refusals.clear();
        dropError.clear();
    }

    // Every call since the last TakeCalls. A call is recorded before it is
    // answered, so it is here by the time the debugger's own call returns.
    std::vector<AgentCall> TakeCalls()
    {
        std::lock_guard lock(mutex);
        return std::exchange(calls, {});
    }

private:
    bool Accept()
    {
        const OwnedHandle done(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        OVERLAPPED        ov{};
        ov.hEvent = done.Get();
        const DWORD error = ConnectNamedPipe(pipe.Get(), &ov) ? ERROR_SUCCESS : GetLastError();
        if (error == ERROR_PIPE_CONNECTED)
        {
            return true;
        }
        if (error != ERROR_IO_PENDING)
        {
            return false;
        }
        DWORD          unused = 0;
        const IoResult result = FinishIo(pipe.Get(), ov, stopEvent.Get(), kIdleLimitMs, unused);
        return result == IoResult::Ok;
    }

    bool IsOwnClient() const
    {
        ULONG pid = 0;
        return GetNamedPipeClientProcessId(pipe.Get(), &pid) && pid == GetCurrentProcessId();
    }

    void Serve()
    {
        while (Accept())
        {
            ++connection;
            while (IsOwnClient() && ServeOne())
            {
            }
            DisconnectNamedPipe(pipe.Get());
        }
    }

    bool ReadExact(void *buf, DWORD len)
    {
        DWORD have = 0;
        while (have < len)
        {
            DWORD got = 0;
            if (ReadSome(pipe.Get(), static_cast<uint8_t *>(buf) + have, len - have,
                         stopEvent.Get(), kIdleLimitMs, got) != IoResult::Ok || got == 0)
            {
                return false;
            }
            have += got;
        }
        return true;
    }

    // One request: a 4-byte little-endian length, then msgpack {id, method, params?}.
    bool ServeOne()
    {
        uint32_t len = 0;
        if (!ReadExact(&len, sizeof(len)) || len > kMaxFrameBytes)
        {
            return false;
        }
        std::vector<uint8_t> frame(len);
        JsonValue            request;
        if (!ReadExact(frame.data(), len) || !nxtdbg::ctl::MsgPackToJson(frame, request))
        {
            return false;
        }
        const JsonValue *id     = request.Find("id");
        const JsonValue *method = request.Find("method");
        const JsonValue *params = request.Find("params");
        if (id == nullptr || method == nullptr)
        {
            return false;
        }
        AgentCall call{ method->AsString(), params != nullptr ? *params : JsonValue{},
                        connection };
        return SendReply(*id, Record(std::move(call)));
    }

    // Stores the call and returns the reply's {"result" | "error", value}.
    std::pair<std::string, JsonValue> Record(AgentCall call)
    {
        std::lock_guard lock(mutex);
        const auto      refusal = refusals.find(call.method);
        JsonValue       result  = nxtdbg::ctl::JObj();
        if (call.method == "debug_draw_set_batch")
        {
            const JsonValue *items = call.params.Find("items");
            const int64_t    count = items != nullptr ? static_cast<int64_t>(items->arrVal.size())
                                                      : 0;
            const int64_t    drops = dropError.empty() ? 0 : 1;
            nxtdbg::ctl::Put(result, "count", nxtdbg::ctl::JInt(count - drops));
            nxtdbg::ctl::Put(result, "dropped", nxtdbg::ctl::JInt(drops));
            if (drops != 0)
            {
                nxtdbg::ctl::Put(result, "error", nxtdbg::ctl::JStr(dropError));
            }
        }
        if (const auto answer = answers.find(call.method); answer != answers.end())
        {
            result = answer->second;
        }
        calls.push_back(std::move(call));
        if (refusal != refusals.end())
        {
            return { "error", nxtdbg::ctl::JStr(refusal->second) };
        }
        return { "result", std::move(result) };
    }

    bool SendReply(const JsonValue &id, std::pair<std::string, JsonValue> outcome)
    {
        JsonValue envelope = nxtdbg::ctl::JObj();
        nxtdbg::ctl::Put(envelope, "id", id);
        nxtdbg::ctl::Put(envelope, std::move(outcome.first), std::move(outcome.second));
        std::vector<uint8_t> body;
        if (!nxtdbg::ctl::JsonToMsgPack(envelope, body))
        {
            return false;
        }
        const uint32_t len = static_cast<uint32_t>(body.size());
        return WriteAll(pipe.Get(), &len, sizeof(len), stopEvent.Get(), kWaitMs) == IoResult::Ok
            && WriteAll(pipe.Get(), body.data(), len, stopEvent.Get(), kWaitMs) == IoResult::Ok;
    }

    static constexpr DWORD    kIdleLimitMs   = 20000;
    static constexpr uint32_t kMaxFrameBytes = 4 * 1024 * 1024;

    OwnedHandle                        stopEvent;
    OwnedHandle                        pipe;
    std::mutex                         mutex;
    std::map<std::string, std::string> refusals;
    std::map<std::string, JsonValue>   answers;
    std::string                        dropError;
    std::vector<AgentCall>             calls;
    int                                connection = 0;   // the server thread's only
    std::jthread                       server;   // last: joined before the rest goes
};

inline size_t CountCalls(const std::vector<AgentCall> &calls, const std::string &method)
{
    return static_cast<size_t>(std::count_if(calls.begin(), calls.end(),
        [&](const AgentCall &call) { return call.method == method; }));
}

}
