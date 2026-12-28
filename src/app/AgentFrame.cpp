#include "AgentFrame.h"

#include "App.h"

namespace nxtdbg::app
{

namespace
{

// Match the shared synchronous RPC client to the current SHM attach. Mirrors
// UpdateTapConnection, but for the request/reply pipe used by the Interfaces,
// Var Watcher, Obj Vars, Action History and Session Health panels — they all
// share this one connection so the debugger uses a single pipe slot for every
// round-trip RPC, leaving headroom under kPipeMaxInstances.
void UpdateRpcConnection(App &a)
{
    DWORD pid = a.session.IsOpen() ? a.session.Pid() : 0;
    if (pid == a.rpcConnectedPid && (pid == 0 || a.rpc.IsConnected()))
    {
        return;
    }
    if (pid != a.rpcConnectedPid)
    {
        a.rpc.Disconnect();
        a.rpcConnectedPid = pid;
        // Another client's boxes and layout size. The Interfaces panel rewrites
        // the view only while it is drawn, so a hidden panel would leave them.
        a.interfaceView = {};
    }
    if (pid != 0 && !a.rpc.IsConnected())
    {
        a.rpc.Connect(pid);
    }
}

}

void FollowSession(App &a)
{
    // Clear what the layers drew while the outgoing connection still exists.
    overlay::ReleaseLayersOnDetach(a);
    UpdateRpcConnection(a);
}

void UpdateAgentFrame(App &a)
{
    FollowSession(a);
    overlay::UpdateLayers(a);
}

bool IsAgentFrameCurrent(const App &a)
{
    return a.session.IsOpen() && a.session.Pid() == a.rpcConnectedPid;
}

}
