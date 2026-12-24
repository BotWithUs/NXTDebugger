#include "DrawHistory.h"

#include "rpc/IntText.h"
#include "rpc/MsgPack.h"

#include <algorithm>
#include <cstdio>
#include <iterator>
#include <utility>

namespace nxtdbg::panels
{

namespace
{

using nxt::rpc::msgpack::Reader;
using nxt::rpc::msgpack::Type;

constexpr size_t   kMaxMethodBytes = 64;
constexpr size_t   kMaxTargetBytes = 200;
constexpr size_t   kMaxDetailBytes = 200;
constexpr size_t   kMaxValueBytes  = 64;
constexpr uint32_t kMaxKeysShown   = 4;

// ---------------------------------------------------------------------------
// Bounded text. Strings come from other clients: they are cut at a UTF-8
// boundary and control characters are replaced, so a row stays one line.
// ---------------------------------------------------------------------------

std::string CleanText(std::string_view text, size_t maxBytes)
{
    size_t n = std::min(text.size(), maxBytes);
    if (n < text.size())
    {
        while (n > 0 && (static_cast<uint8_t>(text[n]) & 0xC0) == 0x80)
        {
            --n;
        }
    }
    std::string out(text.substr(0, n));
    for (char &c : out)
    {
        const uint8_t byte = static_cast<uint8_t>(c);
        if (byte < 0x20 || byte == 0x7F)
        {
            c = ' ';
        }
    }
    if (n < text.size())
    {
        out.append("...");
    }
    return out;
}

void AppendPart(std::string &out, std::string_view part, size_t maxBytes)
{
    if (part.empty() || out.size() >= maxBytes)
    {
        return;
    }
    if (!out.empty())
    {
        out.push_back(' ');
    }
    out.append(CleanText(part, maxBytes - std::min(maxBytes, out.size())));
}

std::string_view ReadView(Reader &r)
{
    const char *s = nullptr;
    uint32_t    n = 0;
    return r.ReadString(s, n) ? std::string_view(s, n) : std::string_view();
}

// Scalars only; a container is named by its size.
std::string ScalarText(Reader &r)
{
    switch (r.Peek())
    {
    case Type::Nil:
        return "nil";
    case Type::Bool:
    {
        bool v = false;
        r.ReadBool(v);
        return v ? "true" : "false";
    }
    case Type::Int:
        return rpc::ReadIntText(r);
    case Type::Str:
        return CleanText(ReadView(r), kMaxValueBytes);
    case Type::Float:
    {
        double v = 0.0;
        r.ReadDouble(v);
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%g", v);
        return buf;
    }
    default:
        return "?";
    }
}

// Calls visit(name, valueReader) per entry. The visitor gets a reader over just
// that value, so a visitor that misreads it cannot derail the walk. False when
// the map is malformed; the entries before the damage have been visited.
template <typename F>
bool WalkMap(const uint8_t *data, size_t len, F &&visit)
{
    Reader   r(data, len);
    uint32_t n = 0;
    if (r.Peek() != Type::Map || !r.ReadMapHeader(n))
    {
        return false;
    }
    for (uint32_t i = 0; i < n; ++i)
    {
        const char *k  = nullptr;
        uint32_t    kn = 0;
        if (!r.ReadString(k, kn))
        {
            return false;
        }
        const size_t start = r.Pos();
        if (!r.SkipValue())
        {
            return false;
        }
        visit(std::string_view(k, kn), Reader(data + start, r.Pos() - start));
    }
    return true;
}

template <typename F>
bool WalkMap(const Reader &value, F &&visit)
{
    return WalkMap(value.Data() + value.Pos(), value.Remaining(), std::forward<F>(visit));
}

// ---------------------------------------------------------------------------
// Target: which command(s) the call is about
// ---------------------------------------------------------------------------

std::string KeyListText(Reader keys)
{
    uint32_t n = 0;
    if (keys.Peek() != Type::Array || !keys.ReadArrayHeader(n))
    {
        return "keys ?";
    }
    std::string out = std::to_string(n) + " keys:";
    for (uint32_t i = 0; i < std::min(n, kMaxKeysShown); ++i)
    {
        const size_t start = keys.Pos();
        if (!keys.SkipValue())
        {
            break;
        }
        Reader key(keys.Data() + start, keys.Pos() - start);
        AppendPart(out, ScalarText(key), kMaxTargetBytes);
    }
    if (n > kMaxKeysShown)
    {
        AppendPart(out, "...", kMaxTargetBytes);
    }
    return out;
}

// Only the first few items are looked at, whatever count the array declares.
std::string BatchText(Reader items)
{
    uint32_t n = 0;
    if (items.Peek() != Type::Array || !items.ReadArrayHeader(n))
    {
        return "items ?";
    }
    std::string out = std::to_string(n) + " items:";
    for (uint32_t i = 0; i < std::min(n, kMaxKeysShown); ++i)
    {
        const size_t start = items.Pos();
        if (!items.SkipValue())
        {
            break;
        }
        std::string key = "?";
        WalkMap(items.Data() + start, items.Pos() - start,
                [&key](std::string_view name, Reader value)
                {
                    if (name == "key")
                    {
                        key = ScalarText(value);
                    }
                });
        AppendPart(out, key, kMaxTargetBytes);
    }
    if (n > kMaxKeysShown)
    {
        AppendPart(out, "...", kMaxTargetBytes);
    }
    return out;
}

bool IsShownParam(std::string_view name)
{
    constexpr std::string_view kShown[] = {
        "kind", "space", "iface", "comp", "npc", "player", "self", "x", "y", "w", "h",
        "width", "height", "plane", "text", "label", "value", "ttl_ms", "scope", "enabled",
    };
    return std::ranges::find(kShown, name) != std::end(kShown);
}

struct ParamSummary
{
    std::string key;    // the caller's own
    std::string rest;
};

ParamSummary SummariseParams(const uint8_t *params, uint32_t len)
{
    ParamSummary out;
    const bool isWhole = WalkMap(params, len,
        [&out](std::string_view name, Reader value)
        {
            if (name == "key")
            {
                out.key = ScalarText(value);
            }
            else if (name == "keys")
            {
                AppendPart(out.rest, KeyListText(value), kMaxTargetBytes);
            }
            else if (name == "items")
            {
                AppendPart(out.rest, BatchText(value), kMaxTargetBytes);
            }
            else if (IsShownParam(name))
            {
                AppendPart(out.rest, std::string(name) + "=" + ScalarText(value), kMaxTargetBytes);
            }
        });
    if (!isWhole && len > 0)
    {
        AppendPart(out.rest, "(unreadable parameters)", kMaxTargetBytes + 32);
    }
    return out;
}

// ---------------------------------------------------------------------------
// Reply: {id, result} or {id, error}
// ---------------------------------------------------------------------------

struct ReplySummary
{
    DrawOutcome outcome = DrawOutcome::Unknown;
    std::string key;      // the one used, which an auto-keyed highlight learns here
    std::string detail;
};

void SummariseResult(const Reader &result, ReplySummary &out)
{
    bool hasRefused = false;
    const bool isMap = WalkMap(result,
        [&](std::string_view name, Reader value)
        {
            if (name == "key")
            {
                out.key = ScalarText(value);
                return;
            }
            const bool        isNil = value.Peek() == Type::Nil;
            const std::string text  = ScalarText(value);
            if (isNil || text.empty())   // a batch that refused nothing has no error
            {
                return;
            }
            hasRefused = hasRefused || (name == "dropped" && text != "0");
            AppendPart(out.detail, std::string(name) + "=" + text, kMaxDetailBytes);
        });
    out.outcome = !isMap ? DrawOutcome::Unknown
                         : (hasRefused ? DrawOutcome::Partial : DrawOutcome::Ok);
}

ReplySummary SummariseReply(const Reader &reply)
{
    ReplySummary out;
    WalkMap(reply,
        [&out](std::string_view name, Reader value)
        {
            if (name == "result")
            {
                SummariseResult(value, out);
            }
            else if (name == "error")
            {
                out.outcome = DrawOutcome::Error;
                out.detail  = CleanText((value.Peek() == Type::Str) ? ReadView(value) : "?",
                                        kMaxDetailBytes);
            }
        });
    return out;
}

// ---------------------------------------------------------------------------

// `method` is the first key an agent writes, so this normally reads one entry.
std::string_view FindMethod(const uint8_t *data, uint32_t len)
{
    Reader   r(data, len);
    uint32_t n = 0;
    if (!r.ReadMapHeader(n))
    {
        return {};
    }
    for (uint32_t i = 0; i < n; ++i)
    {
        const char *k  = nullptr;
        uint32_t    kn = 0;
        if (!r.ReadString(k, kn))
        {
            return {};
        }
        if (std::string_view(k, kn) == "method")
        {
            return ReadView(r);
        }
        if (!r.SkipValue())
        {
            return {};
        }
    }
    return {};
}

uint64_t HashBytes(uint64_t hash, const uint8_t *bytes, size_t len)
{
    for (size_t i = 0; i < len; ++i)   // FNV-1a
    {
        hash = (hash ^ bytes[i]) * 0x100000001B3ull;
    }
    return hash;
}

uint64_t HashCall(std::string_view method, const uint8_t *params, uint32_t paramsLen)
{
    const uint64_t hash = HashBytes(0xCBF29CE484222325ull,
                                    reinterpret_cast<const uint8_t *>(method.data()),
                                    method.size());
    return HashBytes(hash, params, paramsLen);
}

size_t CallBytes(const DrawCall &call)
{
    return sizeof(DrawCall) + call.method.capacity() + call.target.capacity()
         + call.detail.capacity();
}

}   // namespace

DrawMethodKind ClassifyDrawMethod(std::string_view method)
{
    if (!method.starts_with("debug_draw_") && !method.starts_with("highlight_"))
    {
        return DrawMethodKind::NotDrawing;
    }
    if (method == "debug_draw_list" || method == "debug_draw_stats"
        || method == "debug_draw_probe_pixels")
    {
        return DrawMethodKind::Read;
    }
    return DrawMethodKind::Change;   // also one this build does not know
}

DecodeResult DecodeTapCall(const uint8_t *data, uint32_t len, DecodedCall &out)
{
    const std::string_view method = FindMethod(data, len);
    if (method.empty())
    {
        return DecodeResult::Unreadable;
    }
    if (ClassifyDrawMethod(method) != DrawMethodKind::Change)
    {
        return DecodeResult::Ignored;
    }
    out             = {};
    out.call.method = CleanText(method, kMaxMethodBytes);
    ReplySummary reply;
    WalkMap(data, len,
        [&](std::string_view name, Reader value)
        {
            if (name == "id")
            {
                out.hasId = value.ReadInt(out.id);
            }
            else if (name == "t_us")
            {
                value.ReadInt(out.call.agentUs);
            }
            else if (name == "dur_us")
            {
                value.ReadInt(out.call.durationUs);
            }
            else if (name == "params" && value.Peek() != Type::Nil)
            {
                out.paramsBytes = value.Data();
                out.paramsLen   = static_cast<uint32_t>(value.Remaining());
            }
            else if (name == "reply")
            {
                reply = SummariseReply(value);
            }
        });

    const ParamSummary params = SummariseParams(out.paramsBytes, out.paramsLen);
    out.call.target  = params.key.empty() ? reply.key : params.key;
    AppendPart(out.call.target, params.rest, kMaxTargetBytes);
    out.call.outcome = reply.outcome;
    out.call.detail  = std::move(reply.detail);
    return DecodeResult::Decoded;
}

// ---------------------------------------------------------------------------
// OwnCallLog
// ---------------------------------------------------------------------------

void OwnCallLog::NoteSent(std::string_view method, int64_t id, const uint8_t *params,
                          uint32_t paramsLen, uint64_t nowMs)
{
    if (sent_.size() >= kMaxPending)
    {
        sent_.pop_front();
    }
    sent_.push_back({id, HashCall(method, params, paramsLen), paramsLen, nowMs});
}

bool OwnCallLog::Take(std::string_view method, int64_t id, const uint8_t *params,
                      uint32_t paramsLen, uint64_t nowMs)
{
    while (!sent_.empty() && sent_.front().sentMs + kMaxAgeMs < nowMs)
    {
        sent_.pop_front();
    }
    const uint64_t callHash = HashCall(method, params, paramsLen);
    const auto it = std::ranges::find_if(sent_,
        [&](const Sent &s)
        {
            return s.id == id && s.callHash == callHash && s.paramsLen == paramsLen;
        });
    if (it == sent_.end())
    {
        return false;
    }
    sent_.erase(it);
    return true;
}

// ---------------------------------------------------------------------------
// CallRing
// ---------------------------------------------------------------------------

void CallRing::Push(std::shared_ptr<const DrawCall> call)
{
    bytes_ += CallBytes(*call);
    calls_.push_back(std::move(call));
    while (calls_.size() > maxEntries_ || bytes_ > maxBytes_)
    {
        bytes_ -= CallBytes(*calls_.front());
        calls_.pop_front();
        ++evicted_;
    }
}

void CallRing::Clear()
{
    calls_.clear();
    bytes_   = 0;
    evicted_ = 0;
}

// ---------------------------------------------------------------------------
// DrawHistory
// ---------------------------------------------------------------------------

void DrawHistory::OnTap(const uint8_t *data, uint32_t len, TimeStamp now)
{
    DecodedCall decoded;
    const DecodeResult result = DecodeTapCall(data, len, decoded);
    if (result == DecodeResult::Ignored)
    {
        return;
    }
    std::lock_guard lock(mx_);
    if (result == DecodeResult::Unreadable)
    {
        ++unreadable_;
        ++revision_;
        return;
    }
    decoded.call.wallMs = now.wallMs;
    decoded.call.isOwn  = decoded.hasId
                       && sentCalls_.Take(decoded.call.method, decoded.id, decoded.paramsBytes,
                                          decoded.paramsLen, now.tickMs);
    Store(std::move(decoded.call));
}

void DrawHistory::Store(DrawCall call)
{
    call.seq = ++lastSeq_;
    CallRing &ring = call.isOwn ? own_ : others_;
    ring.Push(std::make_shared<const DrawCall>(std::move(call)));
    ++revision_;
}

void DrawHistory::NoteSent(std::string_view method, int64_t id, const uint8_t *params,
                           uint32_t paramsLen, uint64_t nowMs)
{
    if (ClassifyDrawMethod(method) != DrawMethodKind::Change)
    {
        return;
    }
    std::lock_guard lock(mx_);
    if (subscription_ == 0)
    {
        return;
    }
    sentCalls_.NoteSent(method, id, params, paramsLen, nowMs);
}

void DrawHistory::NoteListening(uint64_t subscription, uint64_t wallMs)
{
    std::lock_guard lock(mx_);
    if (subscription != subscription_)
    {
        if (subscription_ != 0 && lastSeq_ != gapSeq_)
        {
            DrawCall gap;
            gap.outcome = DrawOutcome::Gap;
            gap.wallMs  = lastListened_;
            Store(std::move(gap));
            gapSeq_ = lastSeq_;
        }
        sentCalls_      = {};
        subscription_   = subscription;
        listeningSince_ = (subscription != 0) ? wallMs : 0;
        ++revision_;
    }
    if (subscription != 0)
    {
        lastListened_ = wallMs;
    }
}

void DrawHistory::Clear(uint64_t wallMs)
{
    std::lock_guard lock(mx_);
    others_.Clear();
    own_.Clear();
    unreadable_ = 0;
    gapSeq_     = lastSeq_;
    clearedAt_  = wallMs;
    ++revision_;
}

void DrawHistory::Reset()
{
    std::lock_guard lock(mx_);
    others_.Clear();
    own_.Clear();
    sentCalls_      = {};
    unreadable_     = 0;
    gapSeq_         = lastSeq_;
    subscription_   = 0;
    listeningSince_ = 0;
    lastListened_   = 0;
    clearedAt_      = 0;
    ++revision_;
}

bool DrawHistory::Refresh(HistoryView &ioView, bool isOwnIncluded) const
{
    std::lock_guard lock(mx_);
    if (ioView.revision == revision_ && ioView.isOwnIncluded == isOwnIncluded)
    {
        return false;
    }
    const auto &others = others_.Calls();
    const auto &own    = own_.Calls();
    ioView.calls.clear();
    if (isOwnIncluded)
    {
        const auto seqOf = [](const auto &call) { return call->seq; };
        std::ranges::merge(others, own, std::back_inserter(ioView.calls), {}, seqOf, seqOf);
    }
    else
    {
        ioView.calls.assign(others.begin(), others.end());
    }
    ioView.ownCount       = own.size();
    ioView.othersEvicted  = others_.Evicted();
    ioView.ownEvicted     = own_.Evicted();
    ioView.unreadable     = unreadable_;
    ioView.listeningSince = listeningSince_;
    ioView.clearedAt      = clearedAt_;
    ioView.revision       = revision_;
    ioView.isOwnIncluded  = isOwnIncluded;
    return true;
}

}
