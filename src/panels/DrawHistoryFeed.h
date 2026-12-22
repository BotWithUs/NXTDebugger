#pragma once

#include "panels/DrawHistory.h"
#include "rpc/RpcClient.h"
#include "rpc/TapClient.h"

#include <Windows.h>
#include <cstdint>

// Connects a DrawHistory to the shared tap. Apart from the panel because the
// subscription follows whether the panel is OPEN, and its draw function does
// not run while it is closed and returns early while it is collapsed.
namespace nxtdbg::panels
{

struct DrawHistoryFeed
{
    DrawHistory            history;
    rpc::ListenerId        listener = rpc::kNoListener;
    uint32_t               pid      = 0;
    rpc::SubscriptionState state    = rpc::SubscriptionState::None;   // as of the last update
};

TimeStamp TimeNow();
FILETIME  FileTimeFromUnixMs(uint64_t unixMs);

// Once per frame, after TapClient::Maintain and before anything draws. `pid` is
// the attached client, 0 for none. `ioFeed` must stay where it is and outlive
// its use by `tap`: the listener keeps a pointer to its history.
void UpdateDrawHistoryFeed(DrawHistoryFeed &ioFeed, rpc::TapClient &tap, uint32_t pid,
                           bool isPanelOpen);

// Lets the history recognise the calls `client` sends as this debugger's own.
void ObserveOwnCalls(DrawHistory &history, rpc::RpcClient &client);

}
