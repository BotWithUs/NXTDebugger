#pragma once
#include "Check.h"

#include "ctl/PipeServer.h"

#include <Windows.h>

#include <algorithm>
#include <string>

// Bounded overlapped pipe I/O, and a line client for the control pipe.
namespace test
{

using nxtdbg::ctl::OwnedHandle;

enum class IoResult
{
    Ok,
    Timeout,
    Closed,   // the other end went away, or `stopEvent` fired
};

// Completes one started overlapped operation, or cancels it at the deadline.
// Never returns while the kernel can still write to `ov` or the I/O buffer. A
// cancel that loses the race to a completion reports the completion, so no
// byte is ever dropped.
inline IoResult FinishIo(HANDLE pipe, OVERLAPPED &ov, HANDLE stopEvent, DWORD timeoutMs,
                         DWORD &outBytes)
{
    const HANDLE waits[2] = { ov.hEvent, stopEvent };
    const DWORD  count    = stopEvent != nullptr ? 2 : 1;
    const DWORD  wait     = WaitForMultipleObjects(count, waits, FALSE, timeoutMs);
    if (wait != WAIT_OBJECT_0)
    {
        CancelIoEx(pipe, &ov);
    }
    if (GetOverlappedResult(pipe, &ov, &outBytes, TRUE))
    {
        return IoResult::Ok;
    }
    return wait == WAIT_TIMEOUT ? IoResult::Timeout : IoResult::Closed;
}

inline IoResult ReadSome(HANDLE pipe, void *buf, DWORD len, HANDLE stopEvent, DWORD timeoutMs,
                         DWORD &outBytes)
{
    outBytes = 0;
    const OwnedHandle done(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    OVERLAPPED        ov{};
    ov.hEvent = done.Get();
    if (!ReadFile(pipe, buf, len, nullptr, &ov) && GetLastError() != ERROR_IO_PENDING)
    {
        return IoResult::Closed;
    }
    return FinishIo(pipe, ov, stopEvent, timeoutMs, outBytes);
}

inline IoResult WriteAll(HANDLE pipe, const void *data, size_t len, HANDLE stopEvent,
                         DWORD timeoutMs)
{
    const auto *bytes = static_cast<const char *>(data);
    size_t      sent  = 0;
    while (sent < len)
    {
        const OwnedHandle done(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        OVERLAPPED        ov{};
        ov.hEvent = done.Get();
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - sent, 32 * 1024));
        if (!WriteFile(pipe, bytes + sent, chunk, nullptr, &ov)
            && GetLastError() != ERROR_IO_PENDING)
        {
            return IoResult::Closed;
        }
        DWORD          wrote  = 0;
        const IoResult result = FinishIo(pipe, ov, stopEvent, timeoutMs, wrote);
        if (result != IoResult::Ok)
        {
            return result;
        }
        sent += wrote;
    }
    return IoResult::Ok;
}

// One control-pipe client. Single-threaded: a timed-out RecvLine leaves no read
// in flight and keeps the partial line for the next call.
class PipeClient
{
public:
    bool Open(const std::wstring &name)
    {
        // Between accepting one client and offering the next instance the
        // server is briefly busy; nxtdbgctl retries that too.
        WaitFor([&]
        {
            pipe = OwnedHandle(CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                           OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr));
            openError = pipe.IsValid() ? ERROR_SUCCESS : GetLastError();
            return openError != ERROR_PIPE_BUSY;
        });
        return pipe.IsValid();
    }

    bool Send(const std::string &bytes)
    {
        return WriteAll(pipe.Get(), bytes.data(), bytes.size(), nullptr, kWaitMs) == IoResult::Ok;
    }

    // Returns once the server has read everything sent so far.
    bool Flush() { return FlushFileBuffers(pipe.Get()) != FALSE; }

    IoResult RecvLine(std::string &outLine, DWORD timeoutMs = kWaitMs)
    {
        outLine.clear();
        size_t newline = pending.find('\n');
        while (newline == std::string::npos)
        {
            char           buf[4096];
            DWORD          got    = 0;
            const IoResult result = ReadSome(pipe.Get(), buf, sizeof(buf), nullptr, timeoutMs, got);
            if (result != IoResult::Ok)
            {
                return result;
            }
            pending.append(buf, got);
            newline = pending.find('\n');
        }
        outLine = pending.substr(0, newline);
        pending.erase(0, newline + 1);
        return IoResult::Ok;
    }

    // Bytes the server has written and this client has not read.
    DWORD UnreadBytes() const
    {
        DWORD available = 0;
        PeekNamedPipe(pipe.Get(), nullptr, 0, nullptr, &available, nullptr);
        return available;
    }

    DWORD OpenError() const { return openError; }
    void  Close() { pipe.Reset(); }

private:
    OwnedHandle pipe;
    DWORD       openError = ERROR_SUCCESS;
    std::string pending;
};

}
