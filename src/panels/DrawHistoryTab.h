#pragma once

namespace nxtdbg::app { struct App; }

namespace nxtdbg::panels
{

// The Debug Draw panel's History tab. Draws only: the subscription is kept by
// UpdateDrawHistoryFeed, whether or not this tab is showing.
void DrawHistoryTab(app::App &a);

}
