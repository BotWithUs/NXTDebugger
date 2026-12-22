#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

// Who listens to which broker topic, and what the agent has said about each
// subscription. No pipe here: TapClient asks this what to put on the wire, and
// tests/TapTests.cpp drives it directly.
namespace nxtdbg::rpc
{

// Topic callback shape: fired on the reader thread, NOT the UI thread. `data`
// points into a frame buffer owned by the reader; copy anything kept.
using TopicCallback = std::function<void(const uint8_t *data, uint32_t dataLen)>;

// Never reused, so an id kept across a reconnect can only be stale, never
// somebody else's.
using ListenerId = uint64_t;
constexpr ListenerId kNoListener = 0;

enum class SubscriptionState : uint8_t
{
    None,      // no such listener
    Pending,   // asked for, not yet answered
    Active,    // the agent confirmed it
    Refused,   // the agent answered with an error or ok: false
};

class TopicRegistry
{
public:
    // Adds one more listener. `outIsFirst` says the topic was not listened to
    // before, so the caller has to subscribe it on the wire.
    ListenerId Add(std::string_view topic, TopicCallback cb, bool &outIsFirst);

    // Drops one listener. `outLastTopic` is the topic when that was its last
    // listener, so the caller has to unsubscribe it; empty otherwise. Once this
    // returns, the callback is not running and will not run again. So never call
    // it from a callback, or while holding a lock the callback takes.
    void Remove(ListenerId id, std::string &outLastTopic);

    // Drops every listener, with the same guarantee.
    void Clear();

    // Ties the subscribe request `requestId` to `topic`. Call before sending:
    // the reply can arrive before the send returns.
    void NoteRequest(std::string_view topic, int64_t requestId);
    void NoteReply(int64_t requestId, bool isAccepted);

    SubscriptionState StateOf(ListenerId id) const;
    bool              IsEmpty() const;

    // Calls every listener on `topic`, in the order they were added.
    void Dispatch(std::string_view topic, const uint8_t *data, uint32_t dataLen);

private:
    struct Listener
    {
        ListenerId    id = kNoListener;
        TopicCallback cb;
        std::mutex    callMx;              // held while cb runs
        bool          isRemoved = false;   // guarded by callMx
    };

    struct Topic
    {
        std::string                            name;
        SubscriptionState                      state     = SubscriptionState::Pending;
        int64_t                                requestId = 0;
        std::vector<std::shared_ptr<Listener>> listeners;
    };

    static void Retire(Listener &listener);

    mutable std::mutex mx_;
    std::vector<Topic> topics_;
    ListenerId         lastId_ = kNoListener;
};

}
