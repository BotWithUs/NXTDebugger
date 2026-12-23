#pragma once
#include <cstdint>
#include <cstddef>

// Wire-stable layout for the cross-process shared memory region. This file is
// the single source of truth — the consumer-side client library binds against
// the same offsets, so any field change here MUST bump kProtocolVersion and
// the client library must be rebuilt. Static_asserts pin every offset so a
// compiler that pads differently fails to build instead of silently breaking
// readers in another process.
//
// Layout of the mapping:
//   +0x0000  SharedHeader                           (64 bytes, cache-line)
//   +0x0040  Snapshot[0]                            (kSnapshotStride bytes)
//   +0x????  Snapshot[1]                            (kSnapshotStride bytes)
//   +0x????  EventRing                              (kRingStride bytes; at kRingOff,
//                                                    published as header.ringOff)
//
// All fields are little-endian (Windows x64). No pointers — only integers and
// indices, because virtual addresses do not translate across processes.

namespace nxt::ipc {

// Magic = 'N' 'X' 'T' 'S' little-endian. Consumers verify before binding.
inline constexpr uint32_t kMagic           = 0x5354584Eu;
// v26 widened followingIndex from i16 to i32 and published the follow target's
// kind. followingIndex is the target's server index, or -1 for none; an NPC
// index is 0..65535, and 65535 names no loaded NPC. The old i16 could not carry
// an NPC index >= 32768 (it read negative, and 65535 read as -1, "none"), and
// without the kind NPC 325 and player 325 were the same value. The producer
// publishes -1 when the source value is out of range. Each row swaps two fields
// so that no size changes:
//   * NpcEntry: orientation 36 -> 14, followingIndex i16 @14 -> i32 @36 (the
//     old _pad0 at 38 is absorbed).
//   * PlayerEntry: orientation 28 -> 10, followingIndex i16 @10 -> i32 @28 (the
//     old _pad0 at 30 is absorbed).
//   * LocalPlayer: orientation 32 -> 14, followingIndex i16 @14 -> i32 @32 (the
//     old _orientationPad at 34 is absorbed).
// Two new bits in each row's flags byte give the kind: kFlagFollowingNpc and
// kFlagFollowingPlayer. following <=> followingIndex != -1 <=> exactly one of
// the two bits is set. Every row size, every other field offset and
// sizeof(Snapshot) (469192) are unchanged, but a v25 reader would read
// orientation out of half of followingIndex, so this is a hard version bump.
//
// v25 added the server tile: where the server has told the client the entity is
// going, as opposed to tileX/tileY, the visual tile it is drawn on.
//   * PlayerEntry 48 -> 56: serverTileX at +48, serverTileY at +50, serverPlane
//     at +52, three zero pad bytes. _pad0 at +30 is only 2 bytes and is left
//     alone, so the 5 bytes of new data take a new 8-byte tail.
//   * LocalPlayer 560 -> 568: the same three fields at +560, +562, +564.
// tileX/tileY/plane are unchanged and stay visual. Every row stays a multiple of
// 8, so every field after players[] moves by 8 + 8 * kPlayerCap = 16392 bytes
// and keeps its alignment. sizeof(Snapshot) goes from 452800 to 469192. Hard
// version bump.
//
// v24 grew the three entity rows with new per-entity fields:
//   * PlayerEntry 32 -> 48: char name[16] at +32, the player's UTF-8 display
//     name, NUL-terminated, at most 15 bytes copied. A longer source sets
//     kFlagNameTruncated in flags. Empty until the client has decoded the
//     player's appearance.
//   * NpcEntry 40 -> 48: activeTypeId at +40 (the morph-resolved NpcType id,
//     -1 when the morph resolves to nothing and the NPC is hidden) and
//     combatLevel at +44 (the per-instance level the client shows). typeId
//     stays the BASE id the server sent; a name/options lookup wants
//     activeTypeId.
//   * LocalPlayer 552 -> 560: runEnergy at +552 (0..100) and runWeight at +556
//     (kg), appended after skills[] so every existing self offset is unmoved.
// Every row stays a multiple of 8, so every field after them moves by
// 8 + 8 * kNpcCap + 16 * kPlayerCap = 40968 bytes and keeps its alignment.
// sizeof(Snapshot) goes from 411832 to 452800. Hard version bump.
//
// v23 added openIfaceFlags[kOpenIfaceCap], one u8 per openIfaces[] entry at
// the same index: the sub-interface's open type (modal / overlay / CS2 child)
// and whether CS2 rather than a server packet opened it. It sits between
// openIfaces[] and the existing _padAfterOpenIfaces. 256 bytes is a multiple
// of 8, so the open-ifaces block still ends at 4 mod 8 and every field from
// the pad on moves by exactly +256 with its alignment unchanged.
// sizeof(Snapshot) goes from 411576 to 411832. Hard version bump.
//
// v22 raised kOpenIfaceCap from 64 to 256 and added openIfaceTotal beside
// openIfaceCount. A default RS3 HUD already holds ~56 open sub-interfaces, so
// 64 overflowed as soon as a couple of panels opened. The order of openIfaces[]
// carries no meaning, so any id could be the one cut: the bank (517) was visibly
// open while the snapshot said it was not. openIfaceTotal is the full number of
// open sub-interfaces (0 when it is unavailable), so a consumer
// can now see truncation instead of inferring absence from it. The block is
// followed by an explicit u32 pad that keeps it ending at 4 mod 8 as before,
// so every field after it moves by exactly 776 bytes and keeps its alignment.
// sizeof(Snapshot) goes from 410800 to 411576. Hard version bump.
//
// v21 added entity facing: a u16 `orientation` on NpcEntry (+36), PlayerEntry
// (+28) and LocalPlayer (+32). NpcEntry grows 36 -> 40 and PlayerEntry 28 -> 32;
// LocalPlayer reuses its existing 4-byte pad and keeps sizeof 552. Growing the
// two entity rows shifts every offset past npcs[] by 4 * (kNpcCap + kPlayerCap)
// = 12288, so sizeof(Snapshot) goes from 398512 to 410800 and this is a hard
// version bump. Value domain and conventions are on kOrientationUnknown below.
//
// v20 widened LocationEntry from 20 to 24 bytes with a trailing resolvedId —
// the loc id after the producer applies the morphvarp ("multiloc") transform.
// Scene locs whose look and menu are chosen by a var are published by the
// server as a base id whose definition has an empty name and empty options, so
// every consumer that matched a Range, a bonfire, a bank chest, a construction
// hotspot or most instanced scenery by name or option matched nothing. The
// base id stays exactly where it was (typeId on a section, interactId on a
// direct LOCATION), because that is
// what identity, hardcoded id sets and interaction are keyed on; resolvedId is
// additive beside it and is what a definition lookup must use. Growing the row
// shifts every offset past locations[], so this is a hard version bump —
// sizeof(Snapshot) goes from 365744 to 398512.
//
// v19 appended the dynRegion + dynChunks[] tail block — the RS3 "dynamic
// region" (instance) descriptor. An instanced scene (POH, Dungeoneering floor,
// most boss instances) is made of 8x8-tile chunks copied from static source
// regions, and dynChunks[] is a grid of packed 26-bit descriptors naming the
// source of each chunk.
// Publishing that grid lets a consumer map an instance tile back to the static
// tile it was copied from, which is what a navigation layer baked against
// static map data needs in order to path inside an instance at all. Appending
// the block grows sizeof(Snapshot) from 300168 to 365744, so this is a hard
// version bump.
//
// v18 made the snapshot's three time bases separately readable and honestly
// named. The u64 at offset 0 was called tickId but is neither a tick nor the
// client's cycle counter — it is this producer's own publish counter, +1 per
// client logic step, so it is now publishSeq. Alongside it the snapshot gained
// the two clocks a consumer actually reasons in: serverTick (the 600ms
// server-side game-logic step) and gameCycle (the
// client's live 20ms counter — the
// number ProjectileEntry::startCycle/endCycle are measured in, which had no
// snapshot source before). Both new fields land in slots that were already
// reserved padding (_reserved0 at +20, _padAfterProjectiles at the tail), so
// sizeof(Snapshot) and every downstream offset are unchanged from v17 — but a
// v17 consumer would read the new fields as the pad bytes it was told to
// ignore, so this is still a hard version bump.
//
// v17 added the projectileCount + projectiles[] tail block — per-tick snapshot
// of every in-flight projectile (a thrown spell/arrow graphic travelling from a
// source to a target). Each row
// carries the graphic id, the launch/land game-cycle stamps, the source/target
// entity server index + type tag (index -1 when the endpoint is a fixed tile),
// and the start/end world tiles. Snapshot-array only — there is no projectile
// event on the ring in v17. Appending the block shifts the total snapshot size,
// so this is a hard version bump.
//
// v16 added a per-entity spotAnimId field to NpcEntry / PlayerEntry / LocalPlayer
// — the first active spot animation (graphic) playing on that entity this tick,
// or -1 if none. Entities can carry several concurrent spot anims; this field
// surfaces only the first for polling, while the kEventSpotAnim event ring
// reports every newly-started one (see Events.h). Growing the three per-entity
// records shifts every downstream snapshot offset, so this is a hard version
// bump.
//
// v15 added the groundItemCount + groundItems[] tail block — per-tick snapshot
// of every alive ground-item stack within the loaded-scene tile bounds.
// Pairs with the host-side rewire of GroundItems and
// SceneObjects facades onto the SHM snapshot (parity with NPCs/Players), and
// retires query_locations / query_ground_items RPCs (and their probe
// subcommands). Bumping the version forces a hard "expected version 15"
// failure if an older consumer binds.
//
// v14 added the openIfaceCount + openIfaces[] tail block — a per-tick snapshot
// of every sub-interface the client currently has open. Replaces the RPC
// round-trip scripts would otherwise pay for an "is-open" probe. The keyset
// was assumed to be ~20 ids; it is not (a bare HUD is ~56, see v22), but it is
// still small enough that consumers scan it locally.
//
// v13 dropped the per-interface ifaceVersions[] array. Interface state is now
// read fresh on demand via the RPC handlers, so the consumer no longer caches
// component results behind an invalidation token.
inline constexpr uint32_t kProtocolVersion = 26;

// Caps mirror the game's own protocol caps:
//   - NPCs: the client tracks at most 1024 loaded NPCs.
//   - Players: protocol slot space is 2048; the client usually holds fewer,
//     but we size for the worst case so the ring never overflows.
inline constexpr uint32_t kNpcCap    = 1024;
inline constexpr uint32_t kPlayerCap = 2048;
// Skills cap leaves headroom over RS3's ~27 player skills.
inline constexpr uint32_t kSkillCap  = 32;
// Inventories: backpack/bank/equipment + a few specialty inventories
// (deposit box, beast of burden, currency pouch, etc.) — 32 is comfortable.
// Total items across all inventories capped to 2048; bank alone can be ~600,
// so 2048 covers bank + everything else with room to spare.
inline constexpr uint32_t kInventoryCap     = 32;
inline constexpr uint32_t kInventoryItemCap = 2048;

// Scene Locations cap. A heavily-decorated scene (Prif city centre, GE,
// Varrock crowded by other players' summoned objects) can push past 4k
// entries; 8192 leaves headroom and costs 160 KB at 20 B per entry. Any
// overflow is silently truncated — the producer stops appending once it
// hits the cap.
inline constexpr uint32_t kLocationCap = 8192;

// Open sub-interfaces cap (256 since v22; was 64). Bounds the per-tick snapshot
// of the client's set of open sub-interfaces. Measured live on 950-1: a default
// HUD with nothing else open is already 56 entries, and every panel, dialog and
// bank adds more, so the old cap of 64 overflowed in ordinary play. 256 is ~4x
// the measured baseline and costs 1 KB per snapshot buffer. On overflow the
// producer stops appending, but openIfaceTotal still carries the true count,
// so the truncation is visible to consumers rather than silent.
inline constexpr uint32_t kOpenIfaceCap = 256;

// openIfaceFlags[] byte layout (v23+). The type field is the sub-interface's
// raw open type, clamped, not a decoded bool, so a later re-reading
// of the values needs no wire bump. Observed on 950-1:
//   0  modal     closes when the player moves (bank 517, chat 1184/1191,
//                choice 1188); isModal = (flags & kOpenIfaceTypeMask) == 0
//   1  overlay   HUD subs and the permanently mounted XP popup 1213
//   3  child     opened by CS2, cascade-closed with its parent (1432, 1322,
//                1486); always seen with kOpenIfaceFlagClientOpened set
//   7  unknown   the raw type was above 6
// Bits 4-7 are reserved and published as 0.
inline constexpr uint8_t kOpenIfaceTypeMask         = 0x07;
inline constexpr uint8_t kOpenIfaceTypeUnknown      = 0x07;
inline constexpr uint8_t kOpenIfaceFlagClientOpened = 0x08;

// Ground items cap. Ground-item tracking is bounds-gated by the loaded scene
// (~104x104 tiles) and most tiles carry no drops, so realistic live counts
// rarely exceed a couple hundred even in drop-heavy areas (GE, Flash Events).
// 1024 matches kNpcCap, costs 16 KB per snapshot buffer at 16 B per entry,
// and silently truncates on overflow.
inline constexpr uint32_t kGroundItemCap = 1024;

// In-flight projectiles cap (v17+). Live projectiles are sparse even in busy
// multi-combat (a barrage volley tops out around a dozen concurrent flights);
// 256 leaves ample headroom and costs 8 KB per snapshot buffer at 32 B per
// entry. Overflow truncates silently — the producer stops appending once it
// hits the cap.
inline constexpr uint32_t kProjectileCap = 256;

// Dynamic-region chunk-descriptor cap (v19+). Sized 4 planes x 64 x 64.
//
// The only size class measured live is scene mode 6, which is a 32x32 chunk
// grid and needs 4*32*32 = 4096 entries. The headroom is deliberate: larger
// grids cannot be ruled out, modes 4/5/7 have never been
// observed, and a grid that overflows this cap publishes ZERO chunks (with
// truncated set) — so an undersized cap does not degrade, it leaves the whole
// instance unresolvable. A silent no-op is the worst failure this feature can
// have, and 64 KB per snapshot buffer is cheap insurance against shipping a
// v20 to fix it.
inline constexpr uint32_t kDynChunkCap = 16384;

// Entity facing (v21), shared by NpcEntry, PlayerEntry and LocalPlayer.
//
// Value domain -- a producer invariant, not a hint: every published
// orientation is either in [0, kOrientationMask] or exactly
// kOrientationUnknown. Nothing in 0x4000..0xFFFE is ever written, so a consumer
// may treat such a value as a producer bug. Test "known" with
// `orientation != kOrientationUnknown`; never infer it from tileX, because the
// out-of-world self block's tileX reads 0, not -1.
//
// What it measures: the entity model's CURRENT (rendered) facing, not the goal
// of a turn in progress and not a movement direction, as a 14-bit angle:
// kOrientationUnitsPerTurn (16384) units per full turn, no rescale.
//
// Convention (not yet confirmed by a live check):
//   0 = south, 4096 = west, 8192 = north, 12288 = east -- increasing
//   clockwise seen from above with north (+tileY) up.
// Compass degrees (0 = north, 90 = east):
//   compassDeg = ((raw - 8192) mod 16384) * 360 / 16384
// with a non-negative mod. Worked: 8192 -> 0 (N), 10240 -> 45 (NE),
// 12288 -> 90 (E), 14336 -> 135 (SE), 0 -> 180 (S), 2048 -> 225 (SW),
// 4096 -> 270 (W), 6144 -> 315 (NW).
// The value is truncated, not rounded, so a facing set from server angle j can
// read back as j - 1; compare with a tolerance of one unit, not for equality.
inline constexpr uint16_t kOrientationUnknown      = 0xFFFFu;
inline constexpr uint16_t kOrientationMask         = 0x3FFFu;
inline constexpr uint32_t kOrientationUnitsPerTurn = 16384u;
static_assert(kOrientationMask + 1u == kOrientationUnitsPerTurn);
static_assert(kOrientationUnknown > kOrientationMask);

// Bit flags shared between NpcEntry, PlayerEntry and LocalPlayer.
inline constexpr uint8_t kFlagMoving = 1u << 0;
// PlayerEntry only (v24): the client's name was longer than the 15 bytes
// PlayerEntry::name holds, so name is a prefix. RS3 display names are at most
// 12 bytes, so a set bit means something unusual, not a long name.
inline constexpr uint8_t kFlagNameTruncated = 1u << 1;
// All three rows (v26): the kind of the followingIndex target. Exactly one is
// set when followingIndex != -1, and neither when it is -1. A consumer derives
// "npc" / "player" / none from these two bits and nothing else.
inline constexpr uint8_t kFlagFollowingNpc    = 1u << 2;
inline constexpr uint8_t kFlagFollowingPlayer = 1u << 3;
// Capacity of PlayerEntry::name including the terminating NUL.
inline constexpr uint32_t kPlayerNameCap = 16;

// LocationEntry::flags bits. The combined-section bit lets consumers tell
// a top-level scenery object apart from a sub-tile of a multi-tile combined
// scenery: a direct LOCATION and a section can share a tile and even a base
// id (interactId on the direct row, typeId on the section) but not the bit. `deleted` is reported for direct LOCATIONs only — sections share
// their parent's lifetime, so the section path always reports deleted=0.
inline constexpr uint8_t kLocFlagHidden           = 1u << 0;
inline constexpr uint8_t kLocFlagCombinedSection  = 1u << 1;
inline constexpr uint8_t kLocFlagDeleted          = 1u << 2;

struct NpcEntry {
    int32_t  serverIndex;     // 0  server-assigned entity slot index
    int32_t  typeId;          // 4  -1 if the type didn't resolve
    int16_t  tileX;           // 8  absolute world tile X; -1 if the entity has no position yet
    int16_t  tileY;           // 10 absolute world tile Y
    int8_t   plane;           // 12 0..3
    uint8_t  flags;           // 13 kFlagMoving, kFlagFollowing* etc.
    uint16_t orientation;     // 14 v21 facing (v26: moved from 36); see kOrientationUnknown
    int32_t  animationId;     // 16 -1 if not playing
    int32_t  stanceId;        // 20
    int32_t  hp;              // 24 current hitpoints
    int32_t  maxHp;           // 28 maximum hitpoints
    int32_t  spotAnimId;      // 32 first active spot anim (graphic) id; -1 if none
    int32_t  followingIndex;  // 36 v26 i32 (was i16 @14): server index of the
                              //    follow target, 0..65535 for an NPC; -1 if
                              //    none or the source value was out of range.
                              //    Kind in flags (kFlagFollowing*).
    int32_t  activeTypeId;    // 40 v24 morph-resolved NpcType id; -1 when the
                              //    morph resolves to nothing (NPC hidden). Equal
                              //    to typeId for an NPC with no morph.
    int32_t  combatLevel;     // 44 v24 per-instance combat level the client shows
};
static_assert(offsetof(NpcEntry, flags) == 13, "NpcEntry flags offset");
static_assert(offsetof(NpcEntry, orientation) == 14, "v26 NpcEntry orientation offset");
static_assert(offsetof(NpcEntry, animationId) == 16, "NpcEntry animationId offset");
static_assert(offsetof(NpcEntry, spotAnimId) == 32, "NpcEntry spotAnimId offset");
static_assert(offsetof(NpcEntry, followingIndex) == 36, "v26 NpcEntry followingIndex offset");
static_assert(sizeof(NpcEntry::followingIndex) == 4, "v26 followingIndex is i32");
static_assert(offsetof(NpcEntry, activeTypeId) == 40, "NpcEntry activeTypeId offset");
static_assert(offsetof(NpcEntry, combatLevel) == 44, "NpcEntry combatLevel offset");
static_assert(sizeof(NpcEntry) == 48);
static_assert(alignof(NpcEntry) == 4);

struct PlayerEntry {
    int32_t  serverIndex;     // 0
    int16_t  tileX;           // 4
    int16_t  tileY;           // 6
    int8_t   plane;           // 8
    uint8_t  flags;           // 9  kFlagMoving, kFlagNameTruncated, kFlagFollowing*
    uint16_t orientation;     // 10  v21 facing (v26: moved from 28); see
                              //     kOrientationUnknown. The row for ownIndex
                              //     is a copy of self.orientation.
    int32_t  animationId;     // 12
    int32_t  stanceId;        // 16
    int32_t  combatLevel;     // 20  0 if the client has not resolved it yet
    int32_t  spotAnimId;      // 24  first active spot anim (graphic) id; -1 if none
    int32_t  followingIndex;  // 28  v26 i32 (was i16 @10); -1 if none. Kind in
                              //     flags (kFlagFollowing*).
    char     name[kPlayerNameCap]; // 32 v24 UTF-8 display name, always
                              //     NUL-terminated; "" until the client has
                              //     decoded the player's appearance. See
                              //     kFlagNameTruncated.
    // v25 server tile: where the server has told the client the entity is going.
    // These lead tileX/tileY/plane during a walk and normally equal them when
    // idle, but not always: forced movement can move them first. -1 in all three
    // when unavailable.
    int16_t  serverTileX;     // 48
    int16_t  serverTileY;     // 50
    int8_t   serverPlane;     // 52
    uint8_t  _serverTilePad[3]; // 53 zero; keeps the row a multiple of 8
};
static_assert(offsetof(PlayerEntry, flags) == 9, "PlayerEntry flags offset");
static_assert(offsetof(PlayerEntry, orientation) == 10, "v26 PlayerEntry orientation offset");
static_assert(offsetof(PlayerEntry, animationId) == 12, "PlayerEntry animationId offset");
static_assert(offsetof(PlayerEntry, spotAnimId) == 24, "PlayerEntry spotAnimId offset");
static_assert(offsetof(PlayerEntry, followingIndex) == 28, "v26 PlayerEntry followingIndex offset");
static_assert(sizeof(PlayerEntry::followingIndex) == 4, "v26 followingIndex is i32");
static_assert(offsetof(PlayerEntry, name) == 32, "PlayerEntry name offset");
static_assert(offsetof(PlayerEntry, serverTileX) == 48, "PlayerEntry serverTileX offset");
static_assert(offsetof(PlayerEntry, serverTileY) == 50, "PlayerEntry serverTileY offset");
static_assert(offsetof(PlayerEntry, serverPlane) == 52, "PlayerEntry serverPlane offset");
static_assert(sizeof(PlayerEntry) == 56);
static_assert(alignof(PlayerEntry) == 4);

// Per-skill snapshot: experience, the true level (max attainable, e.g. 99), and
// the boosted/drained current display. typeId identifies the skill (0..26 in
// RS3, with some reserved). Caller reads skillCount and walks
// skills[0..skillCount).
struct SkillEntry {
    int32_t  typeId;          // 0
    int32_t  experience;      // 4
    int32_t  actualLevel;     // 8   true level
    int32_t  boostedLevel;    // 12  current including buffs/drains
};
static_assert(sizeof(SkillEntry) == 16);
static_assert(alignof(SkillEntry) == 4);

// Self-state block. Valid only when Snapshot::ownIndex >= 0, which the
// producer sets only in the world (gameState == 30 with a resolved logged-in
// player). Otherwise the block is zero-filled except where a zero would read as
// a real value: serverIndex, followingIndex (v26) and
// serverTileX/serverTileY/serverPlane hold -1 and orientation holds
// kOrientationUnknown (0xFFFF). tileX/tileY/plane and flags read 0, so
// ownIndex remains the validity test. In the world, a self whose scene entity
// has not resolved yet reports tileX/tileY/plane == -1 and orientation == 0xFFFF.
struct LocalPlayer {
    int32_t  serverIndex;     // 0   matches Snapshot::ownIndex when in-world
    int32_t  combatLevel;     // 4
    int16_t  tileX;           // 8
    int16_t  tileY;           // 10
    int8_t   plane;           // 12
    uint8_t  flags;           // 13  kFlagMoving, kFlagFollowing* etc.
    uint16_t orientation;     // 14  v21 facing (v26: moved from 32); see
                              //     kOrientationUnknown. Authoritative for the
                              //     local player; the players[] row for
                              //     ownIndex copies it.
    int32_t  animationId;     // 16
    int32_t  stanceId;        // 20
    int16_t  targetIndex;     // 24
    int8_t   targetType;      // 26
    uint8_t  isMember;        // 27

    int32_t  spotAnimId;      // 28  first active spot anim (graphic) id; -1 if none
    // Keep sizeof(LocalPlayer) a multiple of 8. `self` is followed much further
    // down Snapshot by ProducerState (alignof 8); if any per-entity record's
    // size shifts the running offset off an 8-boundary, the compiler inserts
    // implicit padding before producer that the Java side cannot see by formula
    // (it reads every downstream offset arithmetically). spotAnimId alone would
    // make this 548 (4 mod 8); the 4 bytes at 32..35 restore 552. Through v20
    // they were one u32 pad; v21 gave the first two to orientation and kept the
    // last two as _orientationPad. v26 moves orientation into the i16 slot at 14
    // that followingIndex left, and 32..35 become the i32 followingIndex, so
    // sizeof is unchanged. Same rationale as Snapshot::_reserved0 /
    // _padAfterLocations. NpcEntry (48) and PlayerEntry (56) are themselves
    // multiples of 8, so their arrays need no such pad.
    int32_t  followingIndex;  // 32  v26 i32 (was i16 @14); -1 if none or when
                              //     the scene entity is unresolved. Kind in
                              //     flags (kFlagFollowing*).
    uint32_t   skillCount;    // 36
    SkillEntry skills[kSkillCap];  // 40; 32 * 16 = 512 → ends at 552
    // v24. Appended after skills[] so every older offset is unmoved; two i32s
    // keep the block a multiple of 8. Zero outside the world.
    int32_t  runEnergy;       // 552 run energy, 0..100, as the run orb shows it
    int32_t  runWeight;       // 556 weight in kg. Not confirmed correct by a
                              //     live check; see docs/PUBLIC_PROTOCOL.md.
    // v25 server tile, same meaning and -1 rule as PlayerEntry. Appended so every
    // older offset is unmoved. -1 outside the world, where 0 would read as a tile.
    int16_t  serverTileX;     // 560
    int16_t  serverTileY;     // 562
    int8_t   serverPlane;     // 564
    uint8_t  _serverTilePad[3]; // 565 zero; keeps the block a multiple of 8
};
static_assert(offsetof(LocalPlayer, flags) == 13, "LocalPlayer flags offset");
static_assert(offsetof(LocalPlayer, orientation) == 14, "v26 LocalPlayer orientation offset");
static_assert(offsetof(LocalPlayer, animationId) == 16, "LocalPlayer animationId offset");
static_assert(offsetof(LocalPlayer, spotAnimId) == 28, "LocalPlayer spotAnimId offset");
static_assert(offsetof(LocalPlayer, followingIndex) == 32, "v26 LocalPlayer followingIndex offset");
static_assert(sizeof(LocalPlayer::followingIndex) == 4, "v26 followingIndex is i32");
static_assert(offsetof(LocalPlayer, skillCount) == 36, "LocalPlayer skillCount offset");
static_assert(offsetof(LocalPlayer, skills) == 40, "skills offset");
static_assert(offsetof(LocalPlayer, runEnergy) == 552, "LocalPlayer runEnergy offset");
static_assert(offsetof(LocalPlayer, runWeight) == 556, "LocalPlayer runWeight offset");
static_assert(offsetof(LocalPlayer, serverTileX) == 560, "LocalPlayer serverTileX offset");
static_assert(offsetof(LocalPlayer, serverTileY) == 562, "LocalPlayer serverTileY offset");
static_assert(offsetof(LocalPlayer, serverPlane) == 564, "LocalPlayer serverPlane offset");
static_assert(sizeof(LocalPlayer) == 568 && sizeof(LocalPlayer) % 8 == 0,
              "LocalPlayer size moved; v26 is 568 and must stay a multiple of 8");
static_assert(sizeof(LocalPlayer) == 56 + sizeof(SkillEntry) * kSkillCap,
              "LocalPlayer has unexpected trailing padding");

// Single item slot. itemId == -1 indicates an empty slot (the game stores
// these for inventories with reserved positions, e.g. equipment). quantity
// is the stack size; for non-stackable items it's 1.
struct InventoryItem {
    int32_t itemId;
    int32_t quantity;
};
static_assert(sizeof(InventoryItem) == 8);
static_assert(alignof(InventoryItem) == 4);

// Per-inventory descriptor. slotCount is the number of slots published for the
// inventory this tick; firstItemIdx is the offset into Snapshot::invItems
// where this inventory's slots start. Items occupy a contiguous slice
// [firstItemIdx, firstItemIdx + slotCount).
struct InventoryHeader {
    int32_t  invId;          // game inventory ID (e.g. 93 = backpack, 95 = equipment, 94 = bank)
    uint16_t slotCount;
    uint16_t firstItemIdx;
};
static_assert(sizeof(InventoryHeader) == 8);
static_assert(alignof(InventoryHeader) == 4);

// One snapshot row per scene Location — a piece of scenery. A location is
// either a direct one or a section of a multi-tile "combined" object; the
// producer emits both, tagging sections with kLocFlagCombinedSection so
// consumers can filter for the role they care about. No row is emitted for the
// combined object as a whole. A direct LOCATION and a section can share
// a tile and a base id (interactId on the direct row, typeId on the section),
// so that flag is the way to tell them apart. interactId is meaningful for direct locations only — sections share
// their parent's type and have no independent runtime id, reported as -1.
//
// Host-side vocabulary note: this is a "SceneObject" to script authors.
struct LocationEntry {
    int32_t typeId;        // 0   sections: cache config type id; -1 if unresolved.
                           //     Direct locations: a count, not an id; -1 if
                           //     unavailable. Use interactId / resolvedId there.
    int32_t interactId;    // 4   runtime interaction id; -1 for sections
    int32_t animationId;   // 8   -1 if not animating
    int16_t tileX;         // 12  absolute world tile X
    int16_t tileY;         // 14  absolute world tile Y
    int8_t  plane;         // 16  0..3; 0 if unknown
    uint8_t shape;         // 17  scenery shape code
    uint8_t rotation;      // 18  0..3
    uint8_t flags;         // 19  kLocFlagHidden | kLocFlagCombinedSection | kLocFlagDeleted
    // v20. The loc id a name / option lookup must use for this row, with the
    // morphvarp ("multiloc") transform already applied by the producer.
    //
    // The base id stays authoritative for identity and for the action the row
    // takes: it is what the server sent, what scripts hardcode and what
    // interaction is addressed by, and it is unchanged in typeId (section) /
    // interactId (direct LOCATION).
    // This field is the *appearance* id — the definition that actually carries
    // the name and the options the player sees. A Range published as base
    // 125195 has no name and no options at all; resolved it is 125205 "Range"
    // with "Cook-at".
    //
    // Has no sentinel of its own: it equals the row's base id when the loc is
    // not a multiloc, when the producer could not resolve it, and when the morph
    // resolves to nothing (unlike NpcEntry::activeTypeId, which is -1 then). So
    // it is -1 only on a row whose base id is -1. No second lookup is needed.
    int32_t resolvedId;    // 20
};
static_assert(sizeof(LocationEntry) == 24);
static_assert(alignof(LocationEntry) == 4);
static_assert(offsetof(LocationEntry, resolvedId) == 20, "resolvedId offset");

// One snapshot row per alive ground-item stack. The producer sweeps the
// loaded-scene tile bounds and emits a row per alive stack with itemId >= 0. No
// center/radius filter — consumers spatially filter on the immutable
// snapshot. itemId is the cache item type; quantity is the stack size
// (1 for non-stackables). Layout mirrors the field order of the retired
// RPC GroundItemRow so the producer fill is a direct copy.
struct GroundItemEntry {
    int32_t itemId;        // 0
    int32_t quantity;      // 4
    int16_t tileX;         // 8   absolute world tile X
    int16_t tileY;         // 10  absolute world tile Y
    int8_t  plane;         // 12  0..3
    uint8_t _pad[3];       // 13..15 keep stride at 16 for 4-byte alignment
};
static_assert(sizeof(GroundItemEntry) == 16);
static_assert(alignof(GroundItemEntry) == 4);

// One snapshot row per in-flight projectile (v17+).
// sourceIndex/targetIndex are the server indices of
// the originating / receiving entity (-1 when that endpoint is a fixed tile
// rather than an entity); sourceType/targetType are the entity-type
// tags passed through raw (interpret consumer-side). Tile coords are absolute
// world tiles. startCycle/endCycle are the game-cycle
// stamps bracketing the flight — consumers diff against the live game cycle to
// compute flight progress.
struct ProjectileEntry {
    int32_t projectileId;  // 0   graphic (spot-anim) id of the projectile
    int32_t startCycle;    // 4   game cycle the projectile was launched
    int32_t endCycle;      // 8   game cycle it lands
    int16_t sourceIndex;   // 12  server index of source entity; -1 if tile-anchored
    int16_t sourceType;    // 14  source entity-type tag (raw passthrough)
    int16_t targetIndex;   // 16  server index of target entity; -1 if tile target
    int16_t targetType;    // 18  target entity-type tag (raw passthrough)
    int16_t startTileX;    // 20  absolute world tile X of the launch point
    int16_t startTileY;    // 22  absolute world tile Y of the launch point
    int16_t endTileX;      // 24  absolute world tile X of the target point
    int16_t endTileY;      // 26  absolute world tile Y of the target point
    int8_t  plane;         // 28  0..3; ALWAYS equals the local player's plane —
                           //     the server only transmits projectiles on the
                           //     player's own plane. Consumers can
                           //     rely on this rather than filtering by plane.
    uint8_t _pad[3];       // 29..31 keep stride at 32 for 4-byte alignment
};
static_assert(sizeof(ProjectileEntry) == 32);
static_assert(alignof(ProjectileEntry) == 4);

// Producer-side state surfaced for diagnostics. The RPC handlers are the
// canonical access path for scripts; this block is a passive read-through
// so probes / monitoring hosts can see queue depth and break status without
// a round-trip. breakUntilMs == 0 means "not on break".
struct ProducerState {
    uint32_t actionQueueSize;
    uint8_t  actionsBlocked;
    uint8_t  onBreak;
    uint8_t  _pad[2];
    uint64_t lastActionTimeMs;
    uint64_t breakUntilMs;
    // Monotonic scene-load counter. The producer increments it whenever the
    // set of loaded map squares changes (a different region streamed in), so
    // consumers can invalidate per-scene caches without
    // diffing the full locations array. Was 8 bytes of _reserved in v11;
    // taking 4 here for sceneVersion plus 4 of explicit pad keeps the
    // struct at 32 bytes — no downstream static_assert cascade.
    uint32_t sceneVersion;
    uint32_t _pad4;
};
static_assert(sizeof(ProducerState) == 32);
static_assert(offsetof(ProducerState, actionQueueSize)  == 0);
static_assert(offsetof(ProducerState, actionsBlocked)   == 4);
static_assert(offsetof(ProducerState, onBreak)          == 5);
static_assert(offsetof(ProducerState, lastActionTimeMs) == 8);
static_assert(offsetof(ProducerState, breakUntilMs)     == 16);
static_assert(offsetof(ProducerState, sceneVersion)     == 24);

// Scene-level scalars for the dynamic-region (instance) block (v19+).
//
// UNITS TRAP: originMapX/Y and maxMapX/Y are MAPSQUARE indices (64 tiles each);
// gridW/gridH are CHUNK counts (8 tiles each). The x8 conversion between them
// is the consumer's, and it is the easiest thing on this block to get wrong —
// forgetting it yields a plausible-looking answer 8 tiles from correct.
//
// isInstance is the authoritative flag: 1 whenever the loaded scene is an
// instance, including one whose grid was unusable (see truncated).
// sceneMode is the raw engine value and is carried
// for diagnostics only (it is also the only way anyone will ever measure the
// unobserved size classes) — branch on isInstance, not on sceneMode.
struct DynamicRegion {
    uint8_t isInstance;      // 0  1 when the scene is a dynamic region
    uint8_t truncated;       // 1  1 when the grid was unusable (two causes,
                             //    see contract point 2 on Snapshot::dynChunks)
    uint8_t _pad0[2];        // 2
    int32_t sceneMode;       // 4  3 = static, 4..7 = dynamic size classes
    int32_t originMapX;      // 8  min loaded mapsquare X (grid index origin)
    int32_t originMapY;      // 12
    int32_t maxMapX;         // 16 inclusive max loaded mapsquare X
    int32_t maxMapY;         // 20
    int32_t gridW;           // 24 descriptor width in chunks; 0 when static
                             //    or when no grid was read
    int32_t gridH;           // 28 descriptor height in chunks; ditto
    // 4 * gridW * gridH — the entry count the grid actually needed,
    // saturating at INT32_MAX. Written whenever the grid was read, including
    // when it exceeds the cap, so a cap overflow is diagnosable ("80x80 grid
    // needs 25600, cap 16384") instead of merely flagged. 0 when no grid was
    // read (no scene, static scene, or a descriptor that did not read back
    // as a grid).
    int32_t requiredChunks;  // 32
};
static_assert(sizeof(DynamicRegion)  == 36);
static_assert(alignof(DynamicRegion) == 4);
static_assert(offsetof(DynamicRegion, isInstance)     == 0);
static_assert(offsetof(DynamicRegion, truncated)      == 1);
static_assert(offsetof(DynamicRegion, sceneMode)      == 4);
static_assert(offsetof(DynamicRegion, originMapX)     == 8);
static_assert(offsetof(DynamicRegion, originMapY)     == 12);
static_assert(offsetof(DynamicRegion, maxMapX)        == 16);
static_assert(offsetof(DynamicRegion, maxMapY)        == 20);
static_assert(offsetof(DynamicRegion, gridW)          == 24);
static_assert(offsetof(DynamicRegion, gridH)          == 28);
static_assert(offsetof(DynamicRegion, requiredChunks) == 32);

// Per-tick snapshot. The producer writes the back buffer once per client
// logic step, then publishes by flipping SharedHeader::frontIdx. Readers in any process
// load frontIdx with acquire and read buffers[frontIdx]; the writer never
// touches the front buffer, so the read is race-free as long as the reader
// completes before the *next* publish overruns the back-becomes-front swap.
// At 60 Hz publish and ~80 KB snapshot, a memcpy reader finishes in microseconds.
struct Snapshot {
    // This producer's publish counter: +1 per client logic step (~20ms), even
    // when not in-game, starting at 1 at the first publish (0 before it). It is NOT a
    // server tick and NOT the client's cycle counter — read serverTick or
    // gameCycle below for those. Useful only as a "did the snapshot advance"
    // liveness signal; two agents attached to the same client disagree on it.
    uint64_t publishSeq;

    int32_t  gameState;    // 10 = login, 20 = lobby, 30 = in-game
    int32_t  ownIndex;     // -1 unless gameState == 30; matches self.serverIndex when in-world
    int32_t  rootIfaceId;  // active root interface (e.g. 1477 in resizable HUD mode); -1 if none
    // Server-tick counter (600ms). This is the clock scripts pace against —
    // respawn timers, cooldowns and drop cadence are all denominated in it. -1
    // when no tick value is available yet.
    // Occupies what was _reserved0 in v11..v17: ProducerState below
    // is 8-byte aligned and the count fields between here and there add an odd
    // number of u32s, so this slot has to exist regardless — v18 just gave the
    // padding a job. Both sides still agree on every downstream offset.
    int32_t  serverTick;

    LocalPlayer self;      // own-player block; reset when not in-world (see LocalPlayer)

    uint32_t    npcCount;
    NpcEntry    npcs[kNpcCap];

    uint32_t    playerCount;
    PlayerEntry players[kPlayerCap];

    // Scene Locations block. locationCount entries in locations[]; producer
    // truncates silently at kLocationCap. Direct LOCATIONs and combined-
    // location sections are both emitted as LocationEntry rows, tagged by
    // kLocFlagCombinedSection in flags.
    uint32_t      locationCount;
    LocationEntry locations[kLocationCap];
    // 4-byte explicit pad. locationCount (u32) + locations (kLocationCap*24)
    // is 196612 bytes, which lands at 4 mod 8. Without this pad the compiler
    // inserts implicit padding before ProducerState (alignof 8) and the Java
    // side cannot see the gap by formula. Same pattern as Snapshot::_reserved0.
    uint32_t      _padAfterLocations;

    // Inventories block. inventoryCount entries in inventories[]; each
    // points into invItems[] via firstItemIdx. invItemCount is the total
    // number of items used across all inventories — it never exceeds
    // kInventoryItemCap. Empty inventories produce a header with
    // slotCount == 0 and firstItemIdx unspecified.
    uint32_t        inventoryCount;
    InventoryHeader inventories[kInventoryCap];
    uint32_t        invItemCount;
    InventoryItem   invItems[kInventoryItemCap];

    ProducerState   producer;

    // Open sub-interfaces (v14+). Snapshot of every sub-interface the client
    // had open this tick. Membership in
    // this array is the canonical "is X open" signal — scripts scan it
    // locally instead of paying the per-tick RPC round-trip.
    // openIfaceCount is the live entry count (0..kOpenIfaceCap); entries
    // beyond that index are stale and must not be read.
    //
    // openIfaceTotal (v22+) is the full number of open sub-interfaces, sampled
    // in the same pass that fills openIfaces, or 0 when it was unavailable
    // this tick. openIfaceCount < openIfaceTotal means the list is
    // incomplete: either the cap truncated it, or an open sub-interface could
    // not be read. Either way an id missing from openIfaces is then
    // NOT proof that the interface is closed.
    uint32_t        openIfaceCount;
    uint32_t        openIfaceTotal;
    int32_t         openIfaces[kOpenIfaceCap];
    // openIfaceFlags (v23+) is index-parallel to openIfaces: openIfaceFlags[i]
    // describes openIfaces[i], and the two are always written together.
    // Only [0, openIfaceCount) is meaningful, the same contract
    // as the ids; bytes past it are stale. Bit layout on kOpenIfaceTypeMask.
    uint8_t         openIfaceFlags[kOpenIfaceCap];
    // count(4) + total(4) + kOpenIfaceCap*4 + kOpenIfaceCap*1 starts and ends at
    // 0 mod 8 (kOpenIfaceCap is a multiple of 8, asserted below). This pad
    // puts the block's end back at 4 mod 8, where the v14..v21 block ended, so
    // the ground-items / projectiles / gameCycle / dynRegion chain below keeps
    // the exact alignment reasoning it was written against.
    uint32_t        _padAfterOpenIfaces;

    // Ground items block (v15+). groundItemCount entries in groundItems[];
    // producer truncates silently at kGroundItemCap. One row per live ground
    // item stack with itemId >= 0.
    // Replaces the retired query_ground_items RPC. The block lands the
    // running offset at 0 mod 8 (the open-ifaces block ends at 4 mod 8, then
    // count(4) + 16384 bytes of data) — no trailing pad needed for the
    // alignof-8 Snapshot. The v14 _padTail is gone.
    uint32_t        groundItemCount;
    GroundItemEntry groundItems[kGroundItemCap];

    // Projectiles block (v17+). projectileCount entries in projectiles[];
    // producer truncates silently at kProjectileCap. One row per active
    // in-flight projectile. The preceding groundItems block lands the running
    // offset at 0 mod 8, so projectileCount(4) + projectiles (kProjectileCap*32)
    // ends at 4 mod 8 — the gameCycle field below restores the alignof-8
    // Snapshot to an exact size both sides compute by formula (it was the
    // anonymous _padAfterProjectiles slot through v17).
    uint32_t        projectileCount;
    ProjectileEntry projectiles[kProjectileCap];

    // The client's own game-cycle counter, advancing once per 20ms. This
    // is the number the projectiles block above is denominated in: diff a row's
    // startCycle/endCycle against this to get flight progress. Reads 0 only
    // until a value is available; verified
    // live 2026-07-30 to be already running in the lobby (gameState 20), so
    // do NOT treat 0 as meaning "not in a world" — serverTick == -1 is that
    // signal. Distinct from publishSeq, which
    // shares the cadence but not the number space. Doubles as the tail pad that
    // keeps sizeof(Snapshot) 8-aligned, so v18 costs zero bytes over v17.
    int32_t         gameCycle;

    // Dynamic-region (instance) block (v19+). See the DynamicRegion comment
    // above for what the scalars mean and for the mapsquare-vs-chunk units trap.
    //
    // dynChunks is the instance's chunk-descriptor grid, flattened PLANE-MAJOR:
    //
    //     index = ((plane * gridW) + gx) * gridH + gy
    //     gx    = (tileX >> 3) - (originMapX << 3)
    //     gy    = (tileY >> 3) - (originMapY << 3)
    //
    // Each entry is the game's own packed 26-bit descriptor, copied verbatim
    // rather than decoded — it is half the bytes for identical information, and
    // the producer fill becomes a straight copy:
    //
    //     negative (-1)  no source chunk (a hole in the instance)
    //     bits 24-25     source plane
    //     bits 14-23     source chunk X (10 bits)
    //     bits  3-13     source chunk Y (11 bits)
    //     bits  1-2      rotation, 0..3
    //
    // Source mapsquare is srcChunk >> 3; source tile origin is srcChunk * 8.
    // Rotation maps a dest-local (x, y) inside the 8x8 chunk to source-local:
    // r0 (x,y), r1 (y,7-x), r2 (7-x,7-y), r3 (7-y,x). Loc rotations compose as
    // (locRot + chunkRot) & 3, and directional/wall collision bits must be
    // rotated by the same amount.
    //
    // TWO CONTRACT POINTS CONSUMERS DEPEND ON:
    //  1. In a static scene the producer publishes dynChunkCount == 0 and
    //     leaves these bytes STALE — it deliberately does not memset 64 KB per
    //     tick for nothing. Never read past dynChunkCount.
    //  2. When truncated is set, dynChunkCount is 0 (a partly filled
    //     plane-major array cannot be indexed). It has two causes:
    //       - cap overflow (need > kDynChunkCap; exactly kDynChunkCap fits):
    //         gridW/gridH are populated and requiredChunks > kDynChunkCap, so
    //         a consumer can report the size it would have needed;
    //       - the descriptor did not read back as a grid: gridW, gridH and
    //         requiredChunks are all 0.
    //     requiredChunks == 0 tells them apart.
    //
    // The preceding gameCycle lands the running offset at 0 mod 8, and
    // DynamicRegion(36) + dynChunkCount(4) + kDynChunkCap*4 keeps it there, so
    // sizeof(Snapshot) stays exact with no trailing pad.
    DynamicRegion   dynRegion;
    uint32_t        dynChunkCount;
    uint32_t        dynChunks[kDynChunkCap];
};

static_assert(offsetof(Snapshot, publishSeq)     == 0,                                         "publishSeq offset");
static_assert(offsetof(Snapshot, gameState)      == 8,                                         "gameState offset");
static_assert(offsetof(Snapshot, ownIndex)       == 12,                                        "ownIndex offset");
static_assert(offsetof(Snapshot, rootIfaceId)    == 16,                                        "rootIfaceId offset");
static_assert(offsetof(Snapshot, serverTick)     == 20,                                        "serverTick offset");
static_assert(offsetof(Snapshot, self)           == 24,                                        "self offset");
static_assert(offsetof(Snapshot, npcCount)       == 24 + sizeof(LocalPlayer),                  "npcCount offset");
static_assert(offsetof(Snapshot, npcs)           == 28 + sizeof(LocalPlayer),                  "npcs offset");
static_assert(offsetof(Snapshot, playerCount)    == 28 + sizeof(LocalPlayer)
                                                      + sizeof(NpcEntry) * kNpcCap,            "playerCount offset");
static_assert(offsetof(Snapshot, players)        == 32 + sizeof(LocalPlayer)
                                                      + sizeof(NpcEntry) * kNpcCap,            "players offset");
static_assert(offsetof(Snapshot, locationCount)  == 32 + sizeof(LocalPlayer)
                                                      + sizeof(NpcEntry)    * kNpcCap
                                                      + sizeof(PlayerEntry) * kPlayerCap,      "locationCount offset");
static_assert(offsetof(Snapshot, locations)      == 36 + sizeof(LocalPlayer)
                                                      + sizeof(NpcEntry)    * kNpcCap
                                                      + sizeof(PlayerEntry) * kPlayerCap,      "locations offset");
static_assert(offsetof(Snapshot, inventoryCount) == 40 + sizeof(LocalPlayer)
                                                      + sizeof(NpcEntry)     * kNpcCap
                                                      + sizeof(PlayerEntry)  * kPlayerCap
                                                      + sizeof(LocationEntry)* kLocationCap,   "inventoryCount offset");
static_assert(offsetof(Snapshot, inventories)    == 44 + sizeof(LocalPlayer)
                                                      + sizeof(NpcEntry)     * kNpcCap
                                                      + sizeof(PlayerEntry)  * kPlayerCap
                                                      + sizeof(LocationEntry)* kLocationCap,   "inventories offset");
static_assert(offsetof(Snapshot, producer)       == 48 + sizeof(LocalPlayer)
                                                      + sizeof(NpcEntry)        * kNpcCap
                                                      + sizeof(PlayerEntry)     * kPlayerCap
                                                      + sizeof(LocationEntry)   * kLocationCap
                                                      + sizeof(InventoryHeader) * kInventoryCap
                                                      + sizeof(InventoryItem)   * kInventoryItemCap,
                                                                                                "producer offset");
static_assert(offsetof(Snapshot, openIfaceCount) == 48 + sizeof(LocalPlayer)
                                                      + sizeof(NpcEntry)        * kNpcCap
                                                      + sizeof(PlayerEntry)     * kPlayerCap
                                                      + sizeof(LocationEntry)   * kLocationCap
                                                      + sizeof(InventoryHeader) * kInventoryCap
                                                      + sizeof(InventoryItem)   * kInventoryItemCap
                                                      + sizeof(ProducerState),                  "openIfaceCount offset");
static_assert(offsetof(Snapshot, openIfaceTotal) == 52 + sizeof(LocalPlayer)
                                                      + sizeof(NpcEntry)        * kNpcCap
                                                      + sizeof(PlayerEntry)     * kPlayerCap
                                                      + sizeof(LocationEntry)   * kLocationCap
                                                      + sizeof(InventoryHeader) * kInventoryCap
                                                      + sizeof(InventoryItem)   * kInventoryItemCap
                                                      + sizeof(ProducerState),                  "openIfaceTotal offset");
static_assert(offsetof(Snapshot, openIfaces)     == 56 + sizeof(LocalPlayer)
                                                      + sizeof(NpcEntry)        * kNpcCap
                                                      + sizeof(PlayerEntry)     * kPlayerCap
                                                      + sizeof(LocationEntry)   * kLocationCap
                                                      + sizeof(InventoryHeader) * kInventoryCap
                                                      + sizeof(InventoryItem)   * kInventoryItemCap
                                                      + sizeof(ProducerState),                  "openIfaces offset");
static_assert(offsetof(Snapshot, openIfaceFlags) == 56 + sizeof(LocalPlayer)
                                                      + sizeof(NpcEntry)        * kNpcCap
                                                      + sizeof(PlayerEntry)     * kPlayerCap
                                                      + sizeof(LocationEntry)   * kLocationCap
                                                      + sizeof(InventoryHeader) * kInventoryCap
                                                      + sizeof(InventoryItem)   * kInventoryItemCap
                                                      + sizeof(ProducerState)
                                                      + sizeof(int32_t)         * kOpenIfaceCap, "openIfaceFlags offset");
static_assert(sizeof(Snapshot::openIfaceFlags) == kOpenIfaceCap,
              "openIfaceFlags must stay index-parallel to openIfaces");
static_assert((sizeof(uint8_t) * kOpenIfaceCap) % 8 == 0,
              "openIfaceFlags must not change the tail's mod-8 alignment; a cap that is not a "
              "multiple of 8 needs its own pad");
static_assert(offsetof(Snapshot, _padAfterOpenIfaces)
                                                 == 56 + sizeof(LocalPlayer)
                                                      + sizeof(NpcEntry)        * kNpcCap
                                                      + sizeof(PlayerEntry)     * kPlayerCap
                                                      + sizeof(LocationEntry)   * kLocationCap
                                                      + sizeof(InventoryHeader) * kInventoryCap
                                                      + sizeof(InventoryItem)   * kInventoryItemCap
                                                      + sizeof(ProducerState)
                                                      + sizeof(int32_t)         * kOpenIfaceCap
                                                      + sizeof(uint8_t)         * kOpenIfaceCap, "_padAfterOpenIfaces offset");
static_assert(offsetof(Snapshot, groundItemCount) % 8 == 4,
              "open-ifaces block must end at 4 mod 8; the tail's alignment reasoning depends on it");
static_assert(offsetof(Snapshot, groundItemCount)
                                                 == 60 + sizeof(LocalPlayer)
                                                      + sizeof(NpcEntry)        * kNpcCap
                                                      + sizeof(PlayerEntry)     * kPlayerCap
                                                      + sizeof(LocationEntry)   * kLocationCap
                                                      + sizeof(InventoryHeader) * kInventoryCap
                                                      + sizeof(InventoryItem)   * kInventoryItemCap
                                                      + sizeof(ProducerState)
                                                      + sizeof(int32_t)         * kOpenIfaceCap
                                                      + sizeof(uint8_t)         * kOpenIfaceCap, "groundItemCount offset");
static_assert(offsetof(Snapshot, groundItems)
                                                 == 64 + sizeof(LocalPlayer)
                                                      + sizeof(NpcEntry)        * kNpcCap
                                                      + sizeof(PlayerEntry)     * kPlayerCap
                                                      + sizeof(LocationEntry)   * kLocationCap
                                                      + sizeof(InventoryHeader) * kInventoryCap
                                                      + sizeof(InventoryItem)   * kInventoryItemCap
                                                      + sizeof(ProducerState)
                                                      + sizeof(int32_t)         * kOpenIfaceCap
                                                      + sizeof(uint8_t)         * kOpenIfaceCap, "groundItems offset");
static_assert(offsetof(Snapshot, projectileCount)
                                                 == 64 + sizeof(LocalPlayer)
                                                      + sizeof(NpcEntry)        * kNpcCap
                                                      + sizeof(PlayerEntry)     * kPlayerCap
                                                      + sizeof(LocationEntry)   * kLocationCap
                                                      + sizeof(InventoryHeader) * kInventoryCap
                                                      + sizeof(InventoryItem)   * kInventoryItemCap
                                                      + sizeof(ProducerState)
                                                      + sizeof(int32_t)         * kOpenIfaceCap
                                                      + sizeof(uint8_t)         * kOpenIfaceCap
                                                      + sizeof(GroundItemEntry) * kGroundItemCap, "projectileCount offset");
static_assert(offsetof(Snapshot, projectiles)
                                                 == 68 + sizeof(LocalPlayer)
                                                      + sizeof(NpcEntry)        * kNpcCap
                                                      + sizeof(PlayerEntry)     * kPlayerCap
                                                      + sizeof(LocationEntry)   * kLocationCap
                                                      + sizeof(InventoryHeader) * kInventoryCap
                                                      + sizeof(InventoryItem)   * kInventoryItemCap
                                                      + sizeof(ProducerState)
                                                      + sizeof(int32_t)         * kOpenIfaceCap
                                                      + sizeof(uint8_t)         * kOpenIfaceCap
                                                      + sizeof(GroundItemEntry) * kGroundItemCap, "projectiles offset");
// Tail field — was the anonymous _padAfterProjectiles slot through v17, so this
// assert is what pins v18's reuse of it to the exact bytes the old pad occupied.
static_assert(offsetof(Snapshot, gameCycle)
                                                 == 68 + sizeof(LocalPlayer)
                                                      + sizeof(NpcEntry)        * kNpcCap
                                                      + sizeof(PlayerEntry)     * kPlayerCap
                                                      + sizeof(LocationEntry)   * kLocationCap
                                                      + sizeof(InventoryHeader) * kInventoryCap
                                                      + sizeof(InventoryItem)   * kInventoryItemCap
                                                      + sizeof(ProducerState)
                                                      + sizeof(int32_t)         * kOpenIfaceCap
                                                      + sizeof(uint8_t)         * kOpenIfaceCap
                                                      + sizeof(GroundItemEntry) * kGroundItemCap
                                                      + sizeof(ProjectileEntry) * kProjectileCap,
                                                                                                "gameCycle offset");
static_assert(offsetof(Snapshot, dynRegion)
                                                 == 72 + sizeof(LocalPlayer)
                                                      + sizeof(NpcEntry)        * kNpcCap
                                                      + sizeof(PlayerEntry)     * kPlayerCap
                                                      + sizeof(LocationEntry)   * kLocationCap
                                                      + sizeof(InventoryHeader) * kInventoryCap
                                                      + sizeof(InventoryItem)   * kInventoryItemCap
                                                      + sizeof(ProducerState)
                                                      + sizeof(int32_t)         * kOpenIfaceCap
                                                      + sizeof(uint8_t)         * kOpenIfaceCap
                                                      + sizeof(GroundItemEntry) * kGroundItemCap
                                                      + sizeof(ProjectileEntry) * kProjectileCap,
                                                                                                "dynRegion offset");
static_assert(offsetof(Snapshot, dynChunkCount)
                                                 == 72 + sizeof(DynamicRegion)
                                                      + sizeof(LocalPlayer)
                                                      + sizeof(NpcEntry)        * kNpcCap
                                                      + sizeof(PlayerEntry)     * kPlayerCap
                                                      + sizeof(LocationEntry)   * kLocationCap
                                                      + sizeof(InventoryHeader) * kInventoryCap
                                                      + sizeof(InventoryItem)   * kInventoryItemCap
                                                      + sizeof(ProducerState)
                                                      + sizeof(int32_t)         * kOpenIfaceCap
                                                      + sizeof(uint8_t)         * kOpenIfaceCap
                                                      + sizeof(GroundItemEntry) * kGroundItemCap
                                                      + sizeof(ProjectileEntry) * kProjectileCap,
                                                                                                "dynChunkCount offset");
static_assert(offsetof(Snapshot, dynChunks)
                                                 == 76 + sizeof(DynamicRegion)
                                                      + sizeof(LocalPlayer)
                                                      + sizeof(NpcEntry)        * kNpcCap
                                                      + sizeof(PlayerEntry)     * kPlayerCap
                                                      + sizeof(LocationEntry)   * kLocationCap
                                                      + sizeof(InventoryHeader) * kInventoryCap
                                                      + sizeof(InventoryItem)   * kInventoryItemCap
                                                      + sizeof(ProducerState)
                                                      + sizeof(int32_t)         * kOpenIfaceCap
                                                      + sizeof(uint8_t)         * kOpenIfaceCap
                                                      + sizeof(GroundItemEntry) * kGroundItemCap
                                                      + sizeof(ProjectileEntry) * kProjectileCap,
                                                                                                "dynChunks offset");
static_assert(sizeof(Snapshot) == 76 + sizeof(DynamicRegion)
                                + sizeof(LocalPlayer)
                                + sizeof(NpcEntry)        * kNpcCap
                                + sizeof(PlayerEntry)     * kPlayerCap
                                + sizeof(LocationEntry)   * kLocationCap
                                + sizeof(InventoryHeader) * kInventoryCap
                                + sizeof(InventoryItem)   * kInventoryItemCap
                                + sizeof(ProducerState)
                                + sizeof(int32_t)         * kOpenIfaceCap
                                + sizeof(uint8_t)         * kOpenIfaceCap
                                + sizeof(GroundItemEntry) * kGroundItemCap
                                + sizeof(ProjectileEntry) * kProjectileCap
                                + sizeof(uint32_t)        * kDynChunkCap,
              "Snapshot has unexpected trailing padding");

// Absolute pins on the v26 layout. Every other assert above is expressed
// relatively, which means two simultaneous cap edits could cancel out and still
// pass the whole chain. These cannot — update them deliberately, never
// mechanically, and only when the wire genuinely moved.
//
// v26: fields moved only inside NpcEntry, PlayerEntry and LocalPlayer (see the
// row asserts); no row size changed, so every value below equals v25's.
//
// v25: self grows 8 and players[] 8 * kPlayerCap, so players moves by 8 and
// every field from locationCount on moves by 16392. players was 49744,
// openIfaceCount 361344, groundItemCount 362636, dynRegion 387224 and
// sizeof(Snapshot) 452800 in v24.
//
// v24: self grows 8, npcs[] 8 * kNpcCap and players[] 16 * kPlayerCap, so
// players moves by 8 + 8192 and every field from locationCount on moves by
// 40968. players was 41544, openIfaceCount 320376, groundItemCount 321668,
// dynRegion 346256 and sizeof(Snapshot) 411832 in v23.
//
// v23: everything up to and including openIfaces is unmoved from v22.
// openIfaceFlags takes v22's _padAfterOpenIfaces slot, and every field from
// the pad on moves by 256 = 1 * kOpenIfaceCap. groundItemCount was 321412,
// dynRegion 346000 and sizeof(Snapshot) 411576 in v22.
//
// v22 moved every field from groundItemCount on by 776 = 4 (openIfaceTotal) +
// 4 * (256 - 64) (the cap raise) + 4 (_padAfterOpenIfaces). dynRegion was
// 345224 and sizeof(Snapshot) 410800 in v21; v21 itself moved both by
// 4 * (kNpcCap + kPlayerCap) = 12288 for the orientation field (332936 /
// 398512 in v20, and 300168 / 365744 in v19).
static_assert(offsetof(Snapshot, players) == 49752, "v26 players offset drifted");
static_assert(offsetof(Snapshot, openIfaceCount) == 377736, "v26 openIfaceCount offset drifted");
static_assert(offsetof(Snapshot, openIfaceTotal) == 377740, "v26 openIfaceTotal offset drifted");
static_assert(offsetof(Snapshot, openIfaces) == 377744, "v26 openIfaces offset drifted");
static_assert(offsetof(Snapshot, openIfaceFlags) == 378768, "v26 openIfaceFlags offset drifted");
static_assert(offsetof(Snapshot, groundItemCount) == 379028, "v26 groundItemCount offset drifted");
static_assert(offsetof(Snapshot, dynRegion) == 403616, "v26 dynRegion offset drifted");
// Literal, deliberately NOT written as `403656 + sizeof(uint32_t) * kDynChunkCap`
// — that form is parameterised on the cap and would keep passing through a cap
// change, which is exactly the drift this assert exists to catch.
static_assert(sizeof(Snapshot) == 469192, "v26 Snapshot size drifted");
static_assert(sizeof(Snapshot) % 8 == 0, "Snapshot must stay 8-aligned end-to-end");

// Header sits at offset 0. 64-byte aligned so it sits on a single cache line.
// Field order is chosen so all natural alignments are satisfied without any
// internal padding — keeps the wire layout regular and easy for the consumer
// to bind. frontIdx is the only field readers and writers race on; a single
// volatile int32 (manipulated via InterlockedExchange on the writer side and
// acquire-load on the reader side) is sufficient because the writer never
// touches the buffer indicated by the *current* value of frontIdx.
struct SharedHeader {
    uint8_t  magic[4];        // 'N','X','T','S' — read as kMagic in u32 LE
    uint32_t version;         // == kProtocolVersion
    uint32_t headerSize;      // == sizeof(SharedHeader)
    uint32_t layoutId;        // reserved; always published as 0

    uint32_t snapshotSize;    // == sizeof(Snapshot)
    uint32_t snapshotOff0;    // byte offset of Snapshot[0] within mapping
    uint32_t snapshotOff1;    // byte offset of Snapshot[1] within mapping

    uint32_t ringOff;         // == kRingOff: byte offset of the EventRing, after Snapshot[1]
    uint32_t ringSize;        // == sizeof(EventRing) (the mapping pads it to kRingStride)

    int32_t  frontIdx;        // 0 or 1; written via InterlockedExchange
    uint64_t targetPid;       // RS3 process pid (== GetCurrentProcessId() inside the DLL)

    uint32_t _reserved[3];    // pad to 64; future use
};

static_assert(offsetof(SharedHeader, magic)        == 0,  "magic offset");
static_assert(offsetof(SharedHeader, version)      == 4,  "version offset");
static_assert(offsetof(SharedHeader, headerSize)   == 8,  "headerSize offset");
static_assert(offsetof(SharedHeader, layoutId)     == 12, "layoutId offset");
static_assert(offsetof(SharedHeader, snapshotSize) == 16, "snapshotSize offset");
static_assert(offsetof(SharedHeader, snapshotOff0) == 20, "snapshotOff0 offset");
static_assert(offsetof(SharedHeader, snapshotOff1) == 24, "snapshotOff1 offset");
static_assert(offsetof(SharedHeader, ringOff)      == 28, "ringOff offset");
static_assert(offsetof(SharedHeader, ringSize)     == 32, "ringSize offset");
static_assert(offsetof(SharedHeader, frontIdx)     == 36, "frontIdx offset");
static_assert(offsetof(SharedHeader, targetPid)    == 40, "targetPid offset");
static_assert(sizeof(SharedHeader) == 64);

// Stride between snapshot buffers, padded up to a 64-byte boundary so each
// buffer starts on a fresh cache line — avoids false sharing between the
// writer (back buffer) and any reader still finishing the front buffer.
inline constexpr uint32_t kSnapshotStride = (sizeof(Snapshot) + 63u) & ~63u;
inline constexpr uint32_t kSnapshotOff0   = sizeof(SharedHeader);
inline constexpr uint32_t kSnapshotOff1   = sizeof(SharedHeader) + kSnapshotStride;

// ---------------------------------------------------------------------------
// Event ring
//
// Lock-free SPMC ring (single-producer-multi-consumer for now; the algorithm
// works with multi-producer if writers go through InterlockedIncrement on
// `head`, which our PushEvent does). Each slot carries its own seq, so a
// reader can detect overrun by comparing slot.seq to the seq it expected.
//
// Writer:
//   1. seq = InterlockedIncrement64(&head) - 1   // claim a slot
//   2. write slot.type, slot.bodyLen, slot.body
//   3. write slot.seq = seq                       // commit (release on x64)
//
// Reader:
//   hd = head with acquire load
//   for seq = lastSeq; seq < hd; ++seq:
//     slot = slots[seq & slotMask]
//     s = slot.seq with acquire load
//     if s == seq:                process(slot); ++lastSeq
//     elif s > seq:                missed += (s - seq); lastSeq = seq = s
//     else:                        // writer hasn't finished slot — break, retry next tick
//
// At 60 Hz with 1024 slots, a reader has ~17 seconds to drain before the
// writer wraps. droppedCount is a coarse counter the writer increments when
// the slot it's about to overwrite still holds an unread event (consumer
// far behind) — informational only; readers detect drops via seq mismatch.
// ---------------------------------------------------------------------------

inline constexpr uint32_t kEventRingSlots = 1024;       // power of two
inline constexpr uint32_t kEventBodyMax   = 112;        // 128B slot - 16B header
inline constexpr uint32_t kEventSlotSize  = 128;

struct EventSlot {
    uint64_t seq;       // matches the head value at write time; stale slots show smaller seq
    uint32_t type;      // ipc::EventType discriminator (see Events.h)
    uint32_t bodyLen;   // 0..kEventBodyMax
    uint8_t  body[kEventBodyMax];
};
static_assert(sizeof(EventSlot) == kEventSlotSize);
static_assert(alignof(EventSlot) == 8);

struct EventRing {
    uint64_t  head;             // monotonic; only the InterlockedIncrement on this races
    uint32_t  slotCount;        // == kEventRingSlots
    uint32_t  slotMask;         // == slotCount - 1
    uint32_t  droppedCount;     // writer-side counter for slots overwritten with unread data
    uint32_t  _reserved[3];     // pad header to 32B so slots[] starts cache-aligned
    EventSlot slots[kEventRingSlots];
};
static_assert(offsetof(EventRing, slots) == 32, "EventRing header must be 32 bytes");
static_assert(sizeof(EventRing) == 32 + kEventSlotSize * kEventRingSlots);

inline constexpr uint32_t kRingStride = (sizeof(EventRing) + 63u) & ~63u;
inline constexpr uint32_t kRingOff    = sizeof(SharedHeader) + 2 * kSnapshotStride;
inline constexpr uint32_t kRegionSize = kRingOff + kRingStride;

// Mapping name format: Local\nxt_snapshot_<pid>. Local\ scopes the kernel
// object to the current logon session, which is what we want — the consumer
// runs as the same user as the injected client. Decimal pid (max 10 digits
// for u32) keeps the name human-readable in WinObj / handle dumps.
inline constexpr size_t kMaxMappingNameChars = 32;  // L"Local\\nxt_snapshot_" (19) + 10 digits + NUL

}
