#include "DebugDrawLogic.h"

#include "rpc/DrawParams.h"

#include <algorithm>

namespace nxtdbg::panels
{

using nxt::rpc::msgpack::Reader;
using nxt::rpc::msgpack::Type;

std::string StatLabel(std::string_view wireName)
{
    return std::string((wireName == "dropped") ? std::string_view(kStoreCapHitsLabel) : wireName);
}

std::string BatchReplyToText(Reader &r)
{
    uint32_t n = 0;
    if (r.Peek() != Type::Map || !r.ReadMapHeader(n))
    {
        return rpc::ValueToText(r);
    }
    std::string out = "{";
    for (uint32_t i = 0; i < n; ++i)
    {
        if (i != 0)
        {
            out.append(", ");
        }
        const char *k  = nullptr;
        uint32_t    kn = 0;
        if (!r.ReadString(k, kn))
        {
            out.append("<bad key>");
            break;
        }
        const std::string_view key(k, kn);
        out.append((key == "dropped") ? std::string_view(kBatchRefusedLabel) : key);
        out.append(": ");
        out.append(rpc::ValueToText(r));
    }
    out.push_back('}');
    return out;
}

int64_t BatchOffsetX(bool isWorld, int index, int stridePx, int strideTiles)
{
    const int64_t stride = isWorld ? strideTiles * kSubtilesPerTile
                                   : static_cast<int64_t>(stridePx);
    return index * stride;
}

int ClampBatchCount(int itemCount)
{
    return std::clamp(itemCount, 1, kMaxBatchSend);
}

int ClampCorruptIndex(int corruptIndex, int itemCount)
{
    return std::clamp(corruptIndex, 0, ClampBatchCount(itemCount) - 1);
}

void ApplyBatchCountLimits(BatchForm &ioForm)
{
    ioForm.itemCount = ClampBatchCount(ioForm.itemCount);
}

int EffectiveCorruptIndex(const BatchForm &form)
{
    return ClampCorruptIndex(form.corruptIndex, form.itemCount);
}

const char *TtlHint(int ttlMs)
{
    if (ttlMs >= 0)
    {
        return nullptr;
    }
    return "Any negative ttl_ms is read as omitted, so this gets the 3000 ms "
           "default. Send 0 for no expiry; -1 means that only in a list reply.";
}

}
