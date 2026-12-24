#include "DrawParams.h"

#include "IntText.h"

#include <cstdio>

namespace nxtdbg::rpc
{

using nxt::rpc::msgpack::kMaxNesting;
using nxt::rpc::msgpack::Reader;
using nxt::rpc::msgpack::Type;
using nxt::rpc::msgpack::Writer;

namespace
{

constexpr uint32_t kMaxParamEntries = 32;
constexpr size_t   kParamsBufBytes  = 8192;

// Each of these appends one value as text and returns false once the reader can
// no longer be trusted to sit on the next one, which ends every enclosing walk.
// `depth` counts the containers already open, as Reader::SkipValue does.
bool AppendValue(Reader &r, uint32_t depth, std::string &out);

bool AppendUnreadable(std::string &out)
{
    out.push_back('?');
    return false;
}

bool AppendArray(Reader &r, uint32_t depth, std::string &out)
{
    uint32_t n = 0;
    if (!r.ReadArrayHeader(n))
    {
        return AppendUnreadable(out);
    }
    bool isInStep = true;
    out.push_back('[');
    for (uint32_t i = 0; i < n && isInStep; ++i)
    {
        if (i != 0)
        {
            out.append(", ");
        }
        isInStep = AppendValue(r, depth + 1, out);
    }
    out.push_back(']');
    return isInStep;
}

bool AppendMap(Reader &r, uint32_t depth, std::string &out)
{
    uint32_t n = 0;
    if (!r.ReadMapHeader(n))
    {
        return AppendUnreadable(out);
    }
    bool isInStep = true;
    out.push_back('{');
    for (uint32_t i = 0; i < n && isInStep; ++i)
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
            isInStep = false;
            break;
        }
        out.append(k, kn);
        out.append(": ");
        isInStep = AppendValue(r, depth + 1, out);
    }
    out.push_back('}');
    return isInStep;
}

bool AppendContainer(Reader &r, uint32_t depth, std::string &out)
{
    if (depth >= kMaxNesting)
    {
        out.append("<nested too deep>");
        return r.SkipValue();
    }
    // EVERY successful reply on this surface is a map -- {key},
    // {count, dropped, error}, {removed}, {removed, scope}, {enabled}, and the
    // whole of the probe's result. Leaving maps to the "?" fallback once made the
    // panel look healthy in exactly the case where it was not.
    return (r.Peek() == Type::Map) ? AppendMap(r, depth, out) : AppendArray(r, depth, out);
}

bool AppendInt(Reader &r, std::string &out)
{
    const size_t before = r.Pos();
    out.append(ReadIntText(r));
    return r.Pos() != before;
}

bool AppendFloat(Reader &r, std::string &out)
{
    double v = 0.0;
    if (!r.ReadDouble(v))
    {
        return AppendUnreadable(out);
    }
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%g", v);
    out.append(buf);
    return true;
}

bool AppendString(Reader &r, std::string &out)
{
    std::string s;
    if (!ReadStrInto(r, s))
    {
        return AppendUnreadable(out);
    }
    out.append(s);
    return true;
}

bool AppendValue(Reader &r, uint32_t depth, std::string &out)
{
    switch (r.Peek())
    {
    case Type::Nil:
        out.append("nil");
        return r.ReadNil();
    case Type::Bool:
    {
        bool v = false;
        const bool isRead = r.ReadBool(v);
        out.append(v ? "true" : "false");
        return isRead;
    }
    case Type::Int:
        return AppendInt(r, out);
    case Type::Str:
        return AppendString(r, out);
    case Type::Float:
        return AppendFloat(r, out);
    case Type::Array:
    case Type::Map:
        return AppendContainer(r, depth, out);
    default:   // a bin value, or nothing readable at all
        out.push_back('?');
        return r.SkipValue();
    }
}

}   // namespace

uint32_t ArgbFromFloats(const float rgba[4])
{
    auto quant = [](float v) -> uint32_t
    {
        const float c = (v < 0.0f) ? 0.0f : ((v > 1.0f) ? 1.0f : v);
        return static_cast<uint32_t>(c * 255.0f + 0.5f);
    };
    return (quant(rgba[3]) << 24) | (quant(rgba[0]) << 16)
         | (quant(rgba[1]) << 8)  | quant(rgba[2]);
}

void ParamBuilder::AddInt(const char *name, int64_t v)
{
    if (count >= kMaxParamEntries) { return; }
    entries[count++] = { name, ParamEntry::Kind::Int, v, false, nullptr, nullptr, 0 };
}

void ParamBuilder::AddBool(const char *name, bool v)
{
    if (count >= kMaxParamEntries) { return; }
    entries[count++] = { name, ParamEntry::Kind::Bool, 0, v, nullptr, nullptr, 0 };
}

void ParamBuilder::AddStr(const char *name, const char *s)
{
    if (count >= kMaxParamEntries) { return; }
    entries[count++] = { name, ParamEntry::Kind::Str, 0, false, s, nullptr, 0 };
}

void ParamBuilder::AddIntArray(const char *name, const int32_t *arr, uint32_t n)
{
    if (count >= kMaxParamEntries) { return; }
    entries[count++] = { name, ParamEntry::Kind::IntArray, 0, false, nullptr, arr, n };
}

void WriteParamEntry(Writer &w, const ParamEntry &e)
{
    w.WriteCStr(e.name);
    switch (e.kind)
    {
    case ParamEntry::Kind::Int:
        w.WriteInt(e.asInt);
        break;
    case ParamEntry::Kind::Bool:
        w.WriteBool(e.asBool);
        break;
    case ParamEntry::Kind::Str:
        w.WriteCStr(e.asStr);
        break;
    case ParamEntry::Kind::IntArray:
        w.WriteArrayHeader(e.arrayLen);
        for (uint32_t i = 0; i < e.arrayLen; ++i)
        {
            w.WriteInt(e.asArray[i]);
        }
        break;
    }
}

void WriteParamMap(Writer &w, const ParamBuilder &b)
{
    w.WriteMapHeader(b.count);
    for (uint32_t i = 0; i < b.count; ++i)
    {
        WriteParamEntry(w, b.entries[i]);
    }
}

bool EmitParams(const ParamBuilder &b, std::vector<uint8_t> &out)
{
    out.assign(kParamsBufBytes, 0);
    Writer w(out.data(), out.size());
    WriteParamMap(w, b);
    if (w.Overflowed())
    {
        out.clear();
        return false;
    }
    out.resize(w.BytesWritten());
    return true;
}

bool ReadStrInto(Reader &r, std::string &out)
{
    const char *s = nullptr;
    uint32_t    n = 0;
    if (!r.ReadString(s, n))
    {
        return false;
    }
    out.assign(s, n);
    return true;
}

std::string ValueToText(Reader &r)
{
    std::string out;
    AppendValue(r, 0, out);
    return out;
}

const char *StatusText(CallStatus s)
{
    switch (s)
    {
    case CallStatus::Ok:            return "OK";
    case CallStatus::Busy:          return "PIPE BUSY";
    case CallStatus::Disconnected:  return "DISCONNECTED";
    case CallStatus::Timeout:       return "TIMEOUT";
    case CallStatus::ProtocolError: return "PROTOCOL ERROR";
    case CallStatus::HandlerError:  return "REJECTED";
    }
    return "?";
}

}
