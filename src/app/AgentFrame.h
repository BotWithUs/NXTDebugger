#pragma once

namespace nxtdbg::app
{

struct App;

// The part of App::Update that talks to the agent, once per frame: clear the
// layers of an outgoing connection, bring App::rpc in line with the attached
// session, then refresh the layers. The order matters, and it is ImGui-free so
// the tests run this function rather than a copy of it.
void UpdateAgentFrame(App &a);

}
