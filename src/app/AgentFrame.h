#pragma once

namespace nxtdbg::app
{

struct App;

// The part of App::Update that talks to the agent, once per frame: clear the
// layers of an outgoing connection, bring App::rpc in line with the attached
// session, then refresh the layers. The order matters, and it is ImGui-free so
// the tests run this function rather than a copy of it.
void UpdateAgentFrame(App &a);

// Whether App::rpc and App::interfaceView belong to the attached client. False
// when detached, and from an attach made later in a frame (by the control pipe or
// the Attach panel) until the next UpdateAgentFrame. A failed RPC connect does not
// make it false.
bool IsAgentFrameCurrent(const App &a);

}
