#include "TapClient.h"

#include "log/Log.h"
#include "rpc/MsgPack.h"

#include <cstdio>
#include <cwchar>
#include <string_view>
#include <utility>
#include <vector>

namespace nxtdbg::rpc
{

namespace
{

constexpr uint32_t kMaxFrameBytes = 4 * 1024 * 1024;   // matches NXTLibrary kMaxMsgSize
constexpr DWORD    kWriteTimeoutMs = 1000;   // the UI thread waits on writes

void BuildPipeName(wchar_t *out, size_t cap, DWORD pid)
{
    std::swprintf(out, cap, L"\\\\.\\pipe\\BotWithUs_%lu", pid);
}

// Wait for an overlapped op, the stop event or the timeout. Returns true iff
// the op completed (bytesOut populated). Otherwise the op has been cancelled
// and the caller stops using the pipe.
bool WaitOverlapped(HANDLE pipe, OVERLAPPED &ov, HANDLE stop, DWORD timeoutMs, DWORD &bytesOut)
{
    HANDLE waits[2] = { ov.hEvent, stop };
    DWORD r = WaitForMultipleObjects(2, waits, FALSE, timeoutMs);
    if (r != WAIT_OBJECT_0)
    {
        CancelIoEx(pipe, &ov);
        DWORD scratch = 0;
        GetOverlappedResult(pipe, &ov, &scratch, TRUE);
        return false;
    }
    return GetOverlappedResult(pipe, &ov, &bytesOut, FALSE) != FALSE;
}

bool ReadExact(HANDLE pipe, void *buf, DWORD n, HANDLE stop, OVERLAPPED &ov)
{
    DWORD got = 0;
    while (got < n)
    {
        ResetEvent(ov.hEvent);
        DWORD chunk = 0;
        BOOL ok = ReadFile(pipe, static_cast<uint8_t *>(buf) + got,
                           n - got, &chunk, &ov);
        if (!ok)
        {
            DWORD err = GetLastError();
            if (err != ERROR_IO_PENDING) return false;
            if (!WaitOverlapped(pipe, ov, stop, INFINITE, chunk)) return false;
        }
        if (chunk == 0) return false;
        got += chunk;
    }
    return true;
}

bool WriteAll(HANDLE pipe, const void *buf, DWORD n, HANDLE stop, OVERLAPPED &ov)
{
    DWORD sent = 0;
    while (sent < n)
    {
        ResetEvent(ov.hEvent);
        DWORD chunk = 0;
        BOOL ok = WriteFile(pipe, static_cast<const uint8_t *>(buf) + sent,
                            n - sent, &chunk, &ov);
        if (!ok)
        {
            DWORD err = GetLastError();
            if (err != ERROR_IO_PENDING) return false;
            if (!WaitOverlapped(pipe, ov, stop, kWriteTimeoutMs, chunk)) return false;
        }
        if (chunk == 0) return false;
        sent += chunk;
    }
    return true;
}

// A decoded {topic, data} push or {id, result|error} reply. Pointers are into
// the frame.
struct ParsedFrame
{
    bool             isPush = false;
    std::string_view topic;
    const uint8_t   *dataPtr = nullptr;
    uint32_t         dataLen = 0;

    bool             isReply    = false;
    int64_t          replyId    = 0;
    bool             isAccepted = true;
};

// A subscribe is refused by {id, error} or by {id, result: {ok: false}}.
bool IsOkResult(const uint8_t *bytes, size_t len)
{
    nxt::rpc::msgpack::Reader r(bytes, len);
    bool isOk = true;
    return !nxt::rpc::msgpack::ReadBoolParam(r, "ok", isOk) || isOk;
}

bool ParseField(nxt::rpc::msgpack::Reader &r, std::string_view key, ParsedFrame &out)
{
    if (key == "topic")
    {
        const char *s = nullptr;
        uint32_t    n = 0;
        out.isPush = r.ReadString(s, n);
        out.topic  = std::string_view(s, n);
        return out.isPush;
    }
    if (key == "id")
    {
        out.isReply = r.ReadInt(out.replyId);
        return out.isReply;
    }
    const size_t start = r.Pos();
    if (!r.SkipValue())
    {
        return false;
    }
    if (key == "data")
    {
        out.dataPtr = r.Data() + start;
        out.dataLen = static_cast<uint32_t>(r.Pos() - start);
    }
    else if (key == "error")
    {
        out.isAccepted = false;
    }
    else if (key == "result")
    {
        out.isAccepted = IsOkResult(r.Data() + start, r.Pos() - start);
    }
    return true;
}

// Anything malformed comes back as neither a push nor a reply.
ParsedFrame ParseFrame(const uint8_t *bytes, uint32_t len)
{
    ParsedFrame f;
    nxt::rpc::msgpack::Reader r(bytes, len);
    uint32_t mc = 0;
    if (!r.ReadMapHeader(mc))
    {
        return {};
    }
    for (uint32_t i = 0; i < mc; ++i)
    {
        const char *k = nullptr;
        uint32_t kLen = 0;
        if (!r.ReadString(k, kLen) || !ParseField(r, std::string_view(k, kLen), f))
        {
            return {};
        }
    }
    return f;
}

}

TapClient::TapClient() = default;

TapClient::~TapClient()
{
    Disconnect();
}

bool TapClient::Connect(DWORD pid)
{
    Disconnect();

    wchar_t name[64];
    BuildPipeName(name, 64, pid);

    HANDLE p = CreateFileW(name,
                           GENERIC_READ | GENERIC_WRITE,
                           0,
                           nullptr,
                           OPEN_EXISTING,
                           FILE_FLAG_OVERLAPPED,
                           nullptr);
    if (p == INVALID_HANDLE_VALUE)
    {
        DWORD err = GetLastError();
        wchar_t previousErr[256];
        wcscpy_s(previousErr, lastErr_);
        if (err == ERROR_PIPE_BUSY)
        {
            lastStatus_ = TapStatus::Busy;
            std::swprintf(lastErr_, 256,
                          L"Tap: all pipe slots taken (PID %lu)", pid);
        }
        else
        {
            lastStatus_ = TapStatus::Error;
            std::swprintf(lastErr_, 256,
                          L"Tap: CreateFileW(%s) failed: %lu", name, err);
        }
        // Retried every second, so only a new reason is worth a log line.
        if (std::wcscmp(previousErr, lastErr_) != 0)
        {
            log::LogWarn(lastErr_);
        }
        return false;
    }

    DWORD mode = PIPE_READMODE_BYTE;
    SetNamedPipeHandleState(p, &mode, nullptr, nullptr);

    stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!stopEvent_)
    {
        CloseHandle(p);
        lastStatus_ = TapStatus::Error;
        std::swprintf(lastErr_, 256, L"Tap: CreateEventW failed: %lu",
                      GetLastError());
        return false;
    }

    pipe_       = p;
    pid_        = pid;
    stop_.store(false);
    isBroken_.store(false);
    framesReceived_.store(0);
    lastStatus_ = TapStatus::Connecting;

    reader_ = std::thread([this] { ReaderLoop(); });
    std::swprintf(lastErr_, 256, L"Tap: connected to PID %lu", pid);
    log::LogInfo(lastErr_);
    lastErr_[0] = 0;
    return true;
}

void TapClient::Disconnect()
{
    if (pipe_ == INVALID_HANDLE_VALUE && !reader_.joinable())
    {
        // Clean state already.
        return;
    }

    stop_.store(true);
    if (stopEvent_) SetEvent(stopEvent_);

    // CancelIoEx ensures any in-flight ReadFile completes promptly so the
    // reader thread observes stop_ and exits.
    if (pipe_ != INVALID_HANDLE_VALUE) CancelIoEx(pipe_, nullptr);

    if (reader_.joinable()) reader_.join();

    if (pipe_ != INVALID_HANDLE_VALUE)
    {
        CloseHandle(pipe_);
        pipe_ = INVALID_HANDLE_VALUE;
    }
    if (stopEvent_)
    {
        CloseHandle(stopEvent_);
        stopEvent_ = nullptr;
    }

    topics_.Clear();
    isBroken_.store(false);
    pid_ = 0;
    lastStatus_ = TapStatus::Disconnected;
}

void TapClient::Maintain(DWORD pid, uint64_t nowMs)
{
    if (pid != wantedPid_)
    {
        Disconnect();
        wantedPid_   = pid;
        nextRetryMs_ = 0;
    }
    if (pid == 0 || IsConnected() || nowMs < nextRetryMs_)
    {
        return;
    }
    // Set before the outcome is known: a server that accepts and then hangs up
    // must not be reconnected to on every frame either.
    nextRetryMs_ = nowMs + kRetryIntervalMs;
    Connect(pid);
}

// A failed send marks the connection broken: part of the frame may be out.
bool TapClient::SendTopicFrame(const char *method, const std::string &topic, int64_t id)
{
    if (!IsConnected()) return false;

    // {id, method, params: {topics: [topic]}}
    uint8_t buf[1024];
    nxt::rpc::msgpack::Writer w(buf + 4, sizeof(buf) - 4);
    w.WriteMapHeader(3);
    w.WriteCStr("id");        w.WriteInt(id);
    w.WriteCStr("method");    w.WriteCStr(method);
    w.WriteCStr("params");
        w.WriteMapHeader(1);
        w.WriteCStr("topics");
            w.WriteArrayHeader(1);
            w.WriteString(topic.data(), static_cast<uint32_t>(topic.size()));
    if (w.Overflowed()) return false;
    const uint32_t bodyLen = static_cast<uint32_t>(w.BytesWritten());
    buf[0] = static_cast<uint8_t>(bodyLen      );
    buf[1] = static_cast<uint8_t>(bodyLen >> 8 );
    buf[2] = static_cast<uint8_t>(bodyLen >> 16);
    buf[3] = static_cast<uint8_t>(bodyLen >> 24);

    OVERLAPPED ov{};
    ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ov.hEvent) return false;

    bool ok = WriteAll(pipe_, buf, 4 + bodyLen, stopEvent_, ov);
    CloseHandle(ov.hEvent);
    if (!ok)
    {
        isBroken_.store(true);
    }
    return ok;
}

ListenerId TapClient::Subscribe(const std::string &topic, TopicCallback cb)
{
    if (!IsConnected())
    {
        return kNoListener;
    }
    bool isFirst = false;
    const ListenerId id = topics_.Add(topic, std::move(cb), isFirst);
    if (isFirst)
    {
        const int64_t requestId = nextId_++;
        topics_.NoteRequest(topic, requestId);
        if (!SendTopicFrame("_debug.subscribe", topic, requestId))
        {
            std::string lastTopic;
            topics_.Remove(id, lastTopic);
            return kNoListener;
        }
    }
    lastStatus_ = TapStatus::Subscribed;
    return id;
}

void TapClient::Unsubscribe(ListenerId id)
{
    std::string lastTopic;
    topics_.Remove(id, lastTopic);
    if (lastTopic.empty())
    {
        return;
    }
    (void)SendTopicFrame("_debug.unsubscribe", lastTopic, nextId_++);
    if (topics_.IsEmpty() && IsConnected())
    {
        lastStatus_ = TapStatus::Connecting;
    }
}

void TapClient::DispatchFrame(const uint8_t *frame, uint32_t len)
{
    const ParsedFrame pf = ParseFrame(frame, len);
    if (pf.isPush)
    {
        framesReceived_.fetch_add(1, std::memory_order_relaxed);
        topics_.Dispatch(pf.topic, pf.dataPtr, pf.dataLen);
    }
    else if (pf.isReply)
    {
        topics_.NoteReply(pf.replyId, pf.isAccepted);
    }
}

void TapClient::ReaderLoop()
{
    OVERLAPPED ov{};
    ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ov.hEvent)
    {
        isBroken_.store(true);
        return;
    }

    std::vector<uint8_t> body;

    while (!stop_.load())
    {
        uint32_t len = 0;
        if (!ReadExact(pipe_, &len, 4, stopEvent_, ov)) break;
        if (len == 0 || len > kMaxFrameBytes)
        {
            log::LogWarn(L"Tap: bad frame length, disconnecting");
            break;
        }
        body.resize(len);
        if (!ReadExact(pipe_, body.data(), len, stopEvent_, ov)) break;
        DispatchFrame(body.data(), len);
    }

    CloseHandle(ov.hEvent);
    // The handle stays open until Disconnect; this is what says it is dead.
    isBroken_.store(true);
}

}
