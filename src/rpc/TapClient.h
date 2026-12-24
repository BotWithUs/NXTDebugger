#pragma once
#include "rpc/TopicRegistry.h"

#include <Windows.h>

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>

namespace nxtdbg::rpc
{

// Outcome of the most recent connect / subscribe attempt. Mirrors the shape
// of RpcClient::CallStatus closely so the UI can render both with the same
// status pill.
enum class TapStatus : uint8_t
{
    Disconnected,    // not connected to a pipe
    Connecting,      // pipe open + subscription in flight
    Subscribed,      // happy path: pipe + reader thread + at least one topic
    Busy,            // CreateFileW returned ERROR_PIPE_BUSY
    Error,           // see LastError() for a wide message
};

// A pipe client tuned for the push side of the broker. Distinct from
// RpcClient (which is the sync request-response one the console uses) so
// adding a reader thread + per-request demux didn't have to touch the
// working console code mid-Phase-3.
//
// One TapClient owns:
//   - one pipe HANDLE
//   - one background reader thread (started on Connect, joined on Disconnect)
//   - a TopicRegistry: any number of listeners per topic, one subscription on
//     the wire per topic
//
// The reader thread does overlapped ReadFile, demuxes each frame by which
// keys are present in the msgpack map:
//   - `topic` + `data` → push: call the topic's listeners with the raw data
//   - `id` + (`result`|`error`) → reply: only Subscribe / Unsubscribe get one
//     (everything else flows over the separate RpcClient)
//
// Every public method belongs to one owner thread (the UI thread). None may be
// called from a topic callback, or while holding a lock a callback takes:
// Unsubscribe and Disconnect wait for a running callback to finish.
class TapClient
{
public:
    TapClient();
    TapClient(const TapClient &)            = delete;
    TapClient &operator=(const TapClient &) = delete;
    ~TapClient();

    // Open the pipe + start the reader thread. Returns true on success.
    // On false, call LastStatus() to distinguish Busy / Error.
    bool Connect(DWORD pid);

    // Cancel the reader thread, close the pipe, drop all listeners. Idempotent.
    void Disconnect();

    // Once per frame: match the connection to `pid` (0 = none), replacing one
    // whose pipe broke. At most one attempt per kRetryIntervalMs for the same
    // pid, however the last one ended. Listeners do not survive a reconnect;
    // their owners see StateOf answer None and subscribe again.
    static constexpr uint64_t kRetryIntervalMs = 1000;
    void Maintain(DWORD pid, uint64_t nowMs);

    // False as soon as the reader or a write has failed, although the handle
    // stays open until Disconnect.
    bool IsConnected() const noexcept
    {
        return pipe_ != INVALID_HANDLE_VALUE && !isBroken_.load();
    }
    DWORD     Pid()        const noexcept { return pid_; }
    TapStatus LastStatus() const noexcept
    {
        return isBroken_.load() ? TapStatus::Disconnected : lastStatus_;
    }
    const wchar_t *LastError() const noexcept { return lastErr_; }

    // Add a listener for `topic`. The first one on a topic also sends
    // {_debug.subscribe, topics: [topic]}; later ones share that subscription.
    // Returns kNoListener without a connection or when the send failed.
    ListenerId Subscribe(const std::string &topic, TopicCallback cb);

    // Drop one listener; the last one on a topic also sends
    // {_debug.unsubscribe, ...}, best effort. An unknown or stale id is a no-op.
    void Unsubscribe(ListenerId id);

    // None once the listener is gone, or while the connection is down.
    SubscriptionState StateOf(ListenerId id) const
    {
        return IsConnected() ? topics_.StateOf(id) : SubscriptionState::None;
    }

    // Diagnostic counter — number of push frames received since Connect.
    // Read across thread boundaries via atomic load. Used by the tap
    // panel's status row.
    uint64_t FramesReceived() const noexcept { return framesReceived_.load(); }

private:
    void ReaderLoop();
    void DispatchFrame(const uint8_t *frame, uint32_t len);
    bool SendTopicFrame(const char *method, const std::string &topic, int64_t id);

    HANDLE                                pipe_       = INVALID_HANDLE_VALUE;
    HANDLE                                stopEvent_  = nullptr;
    DWORD                                 pid_        = 0;
    TapStatus                             lastStatus_ = TapStatus::Disconnected;
    wchar_t                               lastErr_[256]{};

    std::thread                           reader_;
    std::atomic<bool>                     stop_{false};
    std::atomic<bool>                     isBroken_{false};
    std::atomic<uint64_t>                 framesReceived_{0};

    int64_t                               nextId_      = 1;
    TopicRegistry                         topics_;

    DWORD                                 wantedPid_   = 0;
    uint64_t                              nextRetryMs_ = 0;
};

}
