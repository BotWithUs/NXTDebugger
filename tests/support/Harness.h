#pragma once
#include "Check.h"
#include "FakeAgent.h"

#include "app/App.h"
#include "ipc/SharedLayout.h"
#include "overlay/LayerSync.h"

#include <Windows.h>

#include <cstdio>
#include <cstring>
#include <memory>

// A real app::App attached to this process's own pid: the snapshot section and
// the agent pipe it opens are both hosted by the test.
namespace test
{

using nxt::ipc::Snapshot;
using nxtdbg::overlay::LayerId;
using nxtdbg::overlay::LayerRuntime;
using nxtdbg::overlay::LayerSettings;

constexpr const char *kNpcKey    = "dbg:npc:11";
constexpr const char *kPlayerKey = "dbg:player:8";

// The player at 3200,3200 with one npc, one other player and one projectile
// close by. On the heap: a Snapshot is too big for the stack.
inline std::unique_ptr<Snapshot> MakeSnapshot()
{
    auto snap = std::make_unique<Snapshot>();
    std::memset(snap.get(), 0, sizeof(Snapshot));
    snap->gameState        = 30;
    snap->ownIndex         = 7;
    snap->self.serverIndex = 7;
    snap->self.tileX       = 3200;
    snap->self.tileY       = 3200;

    nxt::ipc::NpcEntry &npc = snap->npcs[snap->npcCount++];
    npc.serverIndex  = 11;
    npc.typeId       = 3000;
    npc.activeTypeId = -1;
    npc.tileX        = 3202;
    npc.tileY        = 3200;

    nxt::ipc::PlayerEntry &player = snap->players[snap->playerCount++];
    player.serverIndex = 8;
    player.tileX       = 3201;
    player.tileY       = 3201;

    nxt::ipc::ProjectileEntry &proj = snap->projectiles[snap->projectileCount++];
    proj.projectileId = 77;
    proj.startCycle   = 5;
    proj.endCycle     = 7;
    proj.sourceIndex  = -1;
    proj.targetIndex  = -1;
    proj.startTileX   = 3200;
    proj.startTileY   = 3200;
    proj.endTileX     = 3204;
    proj.endTileY     = 3200;
    return snap;
}

// Publishes `snap` the way the agent does, in the section named for our pid.
inline OwnedHandle PublishSection(const Snapshot &snap)
{
    wchar_t name[64];
    std::swprintf(name, 64, L"Local\\nxt_snapshot_%lu", GetCurrentProcessId());
    OwnedHandle mapping(CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                           static_cast<DWORD>(nxt::ipc::kRegionSize), name));
    void *view = mapping.IsValid() ? MapViewOfFile(mapping.Get(), FILE_MAP_WRITE, 0, 0, 0)
                                   : nullptr;
    if (view == nullptr)
    {
        return OwnedHandle();
    }
    auto *header = static_cast<nxt::ipc::SharedHeader *>(view);
    std::memcpy(header->magic, "NXTS", 4);
    header->version      = nxt::ipc::kProtocolVersion;
    header->headerSize   = sizeof(nxt::ipc::SharedHeader);
    header->snapshotSize = sizeof(Snapshot);
    header->snapshotOff0 = nxt::ipc::kSnapshotOff0;
    header->snapshotOff1 = nxt::ipc::kSnapshotOff1;
    header->ringOff      = nxt::ipc::kRingOff;
    header->ringSize     = sizeof(nxt::ipc::EventRing);
    header->frontIdx     = 0;
    header->targetPid    = GetCurrentProcessId();
    std::memcpy(static_cast<uint8_t *>(view) + nxt::ipc::kSnapshotOff0, &snap, sizeof(Snapshot));
    UnmapViewOfFile(view);
    return mapping;
}

struct Harness
{
    OwnedHandle     section;
    FakeAgent       agent;
    nxtdbg::app::App a;   // last: its pipes close before the agent stops

    // Attached and connected, with refresh timers far too long to come due on
    // their own: a refresh happens only when a test asks for one.
    bool Setup()
    {
        a.layers.config.refreshMs     = 10000;
        a.layers.config.fastRefreshMs = 2000;
        section = PublishSection(*MakeSnapshot());
        const bool isUp = section.IsValid() && agent.Start()
                       && a.session.Open(GetCurrentProcessId());
        if (isUp)
        {
            FollowSession();
        }
        CheckTrue("  attached and connected", isUp && a.rpc.IsConnected());
        return isUp && a.rpc.IsConnected();
    }

    LayerSettings &Layer(LayerId id) { return a.layers.config.layers[static_cast<int>(id)]; }
    LayerRuntime  &Sent(LayerId id) { return a.layers.runtime[static_cast<int>(id)]; }

    // App.cpp's UpdateRpcConnection. App.cpp draws, so it is not linked here
    // and the test owns the connection the same way.
    void FollowSession()
    {
        const DWORD pid = a.session.IsOpen() ? a.session.Pid() : 0;
        if (pid == a.rpcConnectedPid && (pid == 0 || a.rpc.IsConnected()))
        {
            return;
        }
        if (pid != a.rpcConnectedPid)
        {
            a.rpc.Disconnect();
            a.rpcConnectedPid = pid;
        }
        if (pid != 0 && !a.rpc.IsConnected())
        {
            a.rpc.Connect(pid);
        }
    }

    // The part of App::Update that concerns the layers, in its order.
    void Frame()
    {
        nxtdbg::overlay::ReleaseLayersOnDetach(a);
        FollowSession();
        nxtdbg::overlay::UpdateLayers(a);
    }

    // One frame in which exactly one of the two refresh groups is due.
    void RefreshFrame(bool isFast)
    {
        const uint64_t now = GetTickCount64();
        a.layers.lastRefreshMs       = now;
        a.layers.lastFastRefreshMs   = now;
        a.layers.isRefreshForced     = !isFast;
        a.layers.isFastRefreshForced = isFast;
        Frame();
    }
};

}
