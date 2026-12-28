#pragma once

namespace nxtdbg::app
{

struct App;

// Bring App::rpc in line with the attached session: clear the layers of an
// outgoing connection while it still exists, then drop it and connect to the new
// client. Call it after every change to App::session, before anything else can use
// App::rpc: the rest of that frame would otherwise reach the previous client. When
// one step closes and opens again, call it once, after the open, so that attaching
// to the same client keeps the connection and its layers.
void FollowSession(App &a);

// The part of App::Update that talks to the agent, once per frame: FollowSession,
// which also retries a connection that failed or was lost, then refresh the layers.
// It is ImGui-free so the tests run this function rather than a copy of it.
void UpdateAgentFrame(App &a);

// Whether App::rpc and App::interfaceView belong to the attached client. False
// when detached, and between a change to App::session and the FollowSession after
// it. A failed RPC connect does not make it false.
bool IsAgentFrameCurrent(const App &a);

}
