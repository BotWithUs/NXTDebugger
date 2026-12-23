#pragma once
#include "ipc/SharedLayout.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>

// Decoding for an entity's follow target (wire v26): followingIndex, the full
// i32 server index, and its kind in the kFlagFollowingNpc / kFlagFollowingPlayer
// bits of the row's flags byte. Shared by NpcEntry, PlayerEntry and LocalPlayer.
//
// Deliberately free of ImGui and of attach::Session, so the wire test target
// can test exactly the code the panels, the overlay and the control pipe run.

namespace nxtdbg::wire
{

// Inconsistent is a producer bug, not a state: the contract is that the index
// is -1 exactly when neither bit is set, and otherwise exactly one bit is set.
enum class FollowingKind
{
    None,
    Npc,
    Player,
    Inconsistent,
};

// The two kind bits are the predicate; followingIndex is the message. The
// index is checked only to catch a row that breaks the contract.
constexpr FollowingKind DecodeFollowingKind(uint8_t flags, int32_t followingIndex) noexcept
{
    const bool isNpc    = (flags & nxt::ipc::kFlagFollowingNpc) != 0;
    const bool isPlayer = (flags & nxt::ipc::kFlagFollowingPlayer) != 0;
    if (!isNpc && !isPlayer)
    {
        return followingIndex == -1 ? FollowingKind::None : FollowingKind::Inconsistent;
    }
    if (isNpc == isPlayer || followingIndex < 0)
    {
        return FollowingKind::Inconsistent;
    }
    return isNpc ? FollowingKind::Npc : FollowingKind::Player;
}

// "npc" / "player" / "" (none) / "BAD" (inconsistent). The same words the
// script-facing hosts use for the kind.
constexpr const char *FollowingKindName(FollowingKind kind) noexcept
{
    switch (kind)
    {
    case FollowingKind::Npc:
        return "npc";
    case FollowingKind::Player:
        return "player";
    case FollowingKind::None:
        return "";
    case FollowingKind::Inconsistent:
        break;
    }
    return "BAD";
}

// Display text for a follow target: "npc 40000", "player 325", "(none)", or
// "BAD idx 7 flags 0x0C" so a contract break is visible rather than guessed at.
inline void FormatFollowing(char *out, size_t outSize, uint8_t flags, int32_t followingIndex)
{
    const FollowingKind kind = DecodeFollowingKind(flags, followingIndex);
    switch (kind)
    {
    case FollowingKind::None:
        std::snprintf(out, outSize, "(none)");
        return;
    case FollowingKind::Npc:
    case FollowingKind::Player:
        std::snprintf(out, outSize, "%s %d", FollowingKindName(kind), followingIndex);
        return;
    case FollowingKind::Inconsistent:
        break;
    }
    std::snprintf(out, outSize, "BAD idx %d flags 0x%02X", followingIndex, unsigned(flags));
}

}
