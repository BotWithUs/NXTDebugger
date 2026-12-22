#pragma once

#include "rpc/MsgPack.h"

#include <cstdint>
#include <string>
#include <string_view>

// The Debug Draw panel's decisions that need neither ImGui nor App, kept apart
// so tests/DebugDrawTests.cpp can drive the code the panel runs.
namespace nxtdbg::panels
{

// World coordinates on the wire are fixed-point tile * 256 + subtile.
constexpr int64_t kSubtilesPerTile = 256;

// The most items the Batch tab will send. Deliberately above the agent's cap of
// 256, so the over-cap refusal can be provoked by hand.
constexpr int kMaxBatchSend = 300;

// Two unrelated numbers are both called `dropped` on the wire. The UI names them
// apart and keeps the wire name in brackets.
//   debug_draw_stats:      store-wide, moves only when a store cap is hit.
//   debug_draw_set_batch:  this call only, counts every item it refused.
constexpr const char *kStoreCapHitsLabel = "store cap hits [dropped]";
constexpr const char *kBatchRefusedLabel = "items refused (this batch) [dropped]";

// Label for one debug_draw_stats field: its wire name, except `dropped`.
std::string StatLabel(std::string_view wireName);

// ValueToText for a debug_draw_set_batch reply, with `dropped` relabelled.
std::string BatchReplyToText(nxt::rpc::msgpack::Reader &r);

// How far item `index` of a batch moves along x, in wire units: pixels in screen
// space, sub-tiles in world space.
int64_t BatchOffsetX(bool isWorld, int index, int stridePx, int strideTiles);

// Ctrl+click typing gets past a slider's limits, so both batch fields are
// clamped after every edit rather than trusted.
int ClampBatchCount(int itemCount);
int ClampCorruptIndex(int corruptIndex, int itemCount);

// What to tell the user about a ttl_ms that is about to be sent, or nullptr when
// the value means what it says. EVERY negative reads as "omitted" on a set; -1
// is special only in a list reply.
const char *TtlHint(int ttlMs);

}
