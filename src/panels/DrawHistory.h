#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

// A bounded record of the drawing calls seen on the `rpc.tap` topic, so that a
// command set and cleared between two polls of the store still leaves a trace.
//
// No ImGui, App or pipe. The tap's reader thread feeds it, the UI thread reads
// it; tests/DrawHistoryTests.cpp drives both sides.
namespace nxtdbg::panels
{

enum class DrawMethodKind : uint8_t
{
    NotDrawing,   // not a debug_draw_* / highlight_* call
    Read,         // changes nothing, and this panel sends several a second
    Change,
};

DrawMethodKind ClassifyDrawMethod(std::string_view method);

enum class DrawOutcome : uint8_t
{
    Ok,
    Partial,   // a normal reply that reports refused batch items
    Error,
    Unknown,   // no readable reply in the tap payload
    Gap,       // not a call: marks a time without a subscription
};

// tickMs is monotonic and used for ageing; wallMs is Unix time, for display.
struct TimeStamp
{
    uint64_t tickMs = 0;
    uint64_t wallMs = 0;
};

struct DrawCall
{
    uint64_t    seq    = 0;   // order of arrival across both rings
    uint64_t    wallMs = 0;   // when the debugger received it
    int64_t     agentUs    = 0;
    int64_t     durationUs = 0;
    DrawOutcome outcome = DrawOutcome::Unknown;
    bool        isOwn   = false;   // best match, see OwnCallLog
    std::string method;
    std::string target;   // key first, then the parameters that name a target
    std::string detail;   // error text or reply summary
};

// What one tap payload says, before it is stored. The bytes point into the
// payload; `paramsBytes` is empty when the call had no parameters.
struct DecodedCall
{
    DrawCall       call;
    int64_t        id    = 0;
    bool           hasId = false;
    const uint8_t *paramsBytes = nullptr;
    uint32_t       paramsLen   = 0;
};

enum class DecodeResult : uint8_t
{
    Ignored,      // some other method, or a read
    Decoded,
    Unreadable,   // no method could be read
};

// The method is looked at before anything else is parsed or copied. A drawing
// call whose payload is damaged further on still decodes, as Unknown: the call
// did happen.
DecodeResult DecodeTapCall(const uint8_t *data, uint32_t len, DecodedCall &out);

// ---------------------------------------------------------------------------
// The calls this debugger sent recently. The tap does not say which client made
// a call, and request ids are counted per connection, so a call is taken for ours
// when id, method and parameter bytes all match one sent within kMaxAgeMs. That
// is a best match, not proof. Each sent call matches once. DrawHistory notes a call
// only while the tap can deliver it: one it never delivers would stay here and
// claim another client's identical call.
// ---------------------------------------------------------------------------
class OwnCallLog
{
public:
    static constexpr size_t   kMaxPending = 256;
    static constexpr uint64_t kMaxAgeMs   = 10000;

    void NoteSent(std::string_view method, int64_t id, const uint8_t *params, uint32_t paramsLen,
                  uint64_t nowMs);
    bool Take(std::string_view method, int64_t id, const uint8_t *params, uint32_t paramsLen,
              uint64_t nowMs);

private:
    struct Sent
    {
        int64_t  id;
        uint64_t callHash;
        uint32_t paramsLen;
        uint64_t sentMs;
    };

    std::deque<Sent> sent_;   // oldest first
};

// Oldest-first storage bounded by entry count AND by bytes.
class CallRing
{
public:
    CallRing(size_t maxEntries, size_t maxBytes) : maxEntries_(maxEntries), maxBytes_(maxBytes) {}

    void Push(std::shared_ptr<const DrawCall> call);
    void Clear();

    const std::deque<std::shared_ptr<const DrawCall>> &Calls() const { return calls_; }
    size_t   Bytes()   const { return bytes_; }
    uint64_t Evicted() const { return evicted_; }

private:
    std::deque<std::shared_ptr<const DrawCall>> calls_;
    size_t   maxEntries_;
    size_t   maxBytes_;
    size_t   bytes_   = 0;
    uint64_t evicted_ = 0;
};

// What the UI draws from, refreshed only when something changed.
struct HistoryView
{
    std::vector<std::shared_ptr<const DrawCall>> calls;   // oldest first
    size_t   ownCount       = 0;
    uint64_t othersEvicted  = 0;
    uint64_t ownEvicted     = 0;
    uint64_t unreadable     = 0;
    uint64_t listeningSince = 0;   // Unix ms, 0 while not subscribed
    uint64_t clearedAt      = 0;   // Unix ms, 0 if never cleared
    uint64_t revision       = 0;
    bool     isOwnIncluded  = false;
};

class DrawHistory
{
public:
    static constexpr size_t kMaxOthers      = 2000;
    static constexpr size_t kMaxOthersBytes = 1024 * 1024;
    static constexpr size_t kMaxOwn         = 500;
    static constexpr size_t kMaxOwnBytes    = 256 * 1024;

    // Reader thread: one rpc.tap payload.
    void OnTap(const uint8_t *data, uint32_t len, TimeStamp now);

    // Any thread, before the request is written. Ignored without a confirmed
    // subscription, so a call sent just before one may be listed as another
    // client's.
    void NoteSent(std::string_view method, int64_t id, const uint8_t *params, uint32_t paramsLen,
                  uint64_t nowMs);

    // Once per frame: the confirmed subscription, or 0 for none. Losing one
    // forgets the calls noted as sent and leaves a Gap entry after its calls, so
    // report the loss before asking for the next subscription, which can deliver
    // at once.
    void NoteListening(uint64_t subscription, uint64_t wallMs);

    // The user's Clear: drops the entries and counters, not the listening state.
    void Clear(uint64_t wallMs);

    // Everything, for another client process.
    void Reset();

    // False, leaving `ioView` alone, when it is already current.
    bool Refresh(HistoryView &ioView, bool isOwnIncluded) const;

private:
    void Store(DrawCall call);

    mutable std::mutex mx_;
    // Two rings, so this debugger's own overlay traffic cannot push out what
    // other clients did.
    CallRing   others_{kMaxOthers, kMaxOthersBytes};
    CallRing   own_{kMaxOwn, kMaxOwnBytes};
    OwnCallLog sentCalls_;
    uint64_t   lastSeq_        = 0;
    uint64_t   gapSeq_         = 0;   // lastSeq_ when the list last ended in a gap or empty
    uint64_t   unreadable_     = 0;
    uint64_t   revision_       = 1;
    uint64_t   subscription_   = 0;
    uint64_t   listeningSince_ = 0;
    uint64_t   lastListened_   = 0;   // Unix ms
    uint64_t   clearedAt_      = 0;
};

}
