#include "DrawHistoryTab.h"

#include "app/App.h"
#include "app/Theme.h"
#include "panels/DrawHistoryFeed.h"

#include "imgui.h"

#include <Windows.h>
#include <cstdio>
#include <string>

namespace nxtdbg::panels
{

namespace
{

struct TabState
{
    HistoryView view;
    bool        isOwnShown = false;
};

std::string LocalTimeText(uint64_t wallMs, bool hasMillis)
{
    const FILETIME ft = FileTimeFromUnixMs(wallMs);
    SYSTEMTIME     utc{};
    SYSTEMTIME     local{};
    if (!FileTimeToSystemTime(&ft, &utc) || !SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local))
    {
        return "?";
    }
    char buf[48];
    if (hasMillis)
    {
        std::snprintf(buf, sizeof(buf), "%02u:%02u:%02u.%03u", local.wHour, local.wMinute,
                      local.wSecond, local.wMilliseconds);
    }
    else
    {
        std::snprintf(buf, sizeof(buf), "%02u:%02u:%02u", local.wHour, local.wMinute,
                      local.wSecond);
    }
    return buf;
}

void ColoredText(ImU32 color, const std::string &text)
{
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(color));
    ImGui::TextUnformatted(text.c_str());
    ImGui::PopStyleColor();
}

void WrappedText(ImU32 color, const std::string &text)
{
    ImGui::PushTextWrapPos(0.0f);
    ColoredText(color, text);
    ImGui::PopTextWrapPos();
}

struct StatusLine
{
    ImU32       color;
    std::string text;
};

StatusLine DescribeSubscription(const app::App &a, const HistoryView &view)
{
    if (a.tapConnectedPid == 0)
    {
        return {theme::kTextDim, "Not subscribed: no client attached."};
    }
    switch (a.drawHistory.state)
    {
    case rpc::SubscriptionState::Active:
        return {theme::kGood, "Subscribed since " + LocalTimeText(view.listeningSince, false)};
    case rpc::SubscriptionState::Pending:
        return {theme::kInfo, "Not subscribed yet: waiting for the agent to confirm."};
    case rpc::SubscriptionState::Refused:
        return {theme::kBad, "Not subscribed: the agent refused."};
    case rpc::SubscriptionState::None:
        break;
    }
    return {theme::kWarn, "Not subscribed: no tap connection, retrying."};
}

void DrawStatus(const app::App &a, const HistoryView &view)
{
    const StatusLine status = DescribeSubscription(a, view);
    theme::StatusDot(status.color, a.drawHistory.state == rpc::SubscriptionState::Active,
                     a.dotPhase);
    ImGui::SameLine();
    ColoredText(status.color, status.text);
    WrappedText(theme::kTextDim,
                "Not a complete record. Missing without notice: calls made while not subscribed, "
                "calls too large for the tap (64 KB), bursts that overflow its queue, and "
                "malformed or unanswerable requests. A drawing also disappears without any call "
                "when its ttl_ms runs out or its client disconnects.");
}

void DrawControls(DrawHistory &history, TabState &st)
{
    // The count changes, the widget's identity (after ###) must not.
    char label[96];
    std::snprintf(label, sizeof(label),
                  "show this debugger's own calls (best match, %zu kept)###ddown",
                  st.view.ownCount);
    ImGui::Checkbox(label, &st.isOwnShown);
    if (ImGui::IsItemHovered())
    {
        ImGui::SetTooltip("The tap does not say which client made a call. One counts as ours when\n"
                          "its id, method and parameters match a call this debugger sent in the\n"
                          "last 10 seconds, while subscribed. Anything uncertain is listed as\n"
                          "another client's.");
    }
    ImGui::SameLine(0.0f, ImGui::GetFontSize());
    if (ImGui::Button("Clear history"))
    {
        history.Clear(TimeNow().wallMs);
    }

    const HistoryView &view    = st.view;
    const uint64_t     evicted = view.othersEvicted + (view.isOwnIncluded ? view.ownEvicted : 0);
    char counts[128];
    std::snprintf(counts, sizeof(counts), "%zu listed, %llu older evicted, %llu unreadable",
                  view.calls.size(), static_cast<unsigned long long>(evicted),
                  static_cast<unsigned long long>(view.unreadable));
    ColoredText((evicted + view.unreadable > 0) ? theme::kWarn : theme::kTextDim, counts);
}

// An empty list only says that the tap delivered nothing.
void DrawEmptyNote(const HistoryView &view)
{
    std::string text = "No calls recorded";
    if (view.clearedAt != 0)
    {
        text += " since the list was cleared at " + LocalTimeText(view.clearedAt, false);
    }
    text += ". This does not mean nothing was drawn: see the note above.";
    if (!view.isOwnIncluded && view.ownCount > 0)
    {
        text += " This debugger's own calls are hidden.";
    }
    WrappedText(theme::kText, text);
}

StatusLine DescribeOutcome(const DrawCall &call)
{
    switch (call.outcome)
    {
    case DrawOutcome::Ok:      return {theme::kGood, "ok"};
    case DrawOutcome::Partial: return {theme::kWarn, "partial"};
    case DrawOutcome::Error:   return {theme::kBad, "error"};
    case DrawOutcome::Unknown: return {theme::kTextDim, "no readable reply"};
    case DrawOutcome::Gap:     break;
    }
    return {theme::kWarn, ""};
}

void CellText(ImU32 color, const std::string &text)
{
    ColoredText(color, text);
    if (!text.empty() && ImGui::IsItemHovered())
    {
        ImGui::BeginTooltip();
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 45.0f);
        ImGui::TextUnformatted(text.c_str());
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

void DrawCallRow(const DrawCall &call)
{
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);
    ColoredText(theme::kTextDim, LocalTimeText(call.wallMs, true));
    if (call.outcome == DrawOutcome::Gap)
    {
        ImGui::TableSetColumnIndex(1);
        CellText(theme::kWarn, "subscription ended");
        ImGui::TableSetColumnIndex(2);
        CellText(theme::kWarn, "calls made before it resumed are missing");
        return;
    }
    ImGui::TableSetColumnIndex(1);
    CellText(call.isOwn ? theme::kTextDim : theme::kTextHi,
             call.isOwn ? call.method + " (ours?)" : call.method);
    ImGui::TableSetColumnIndex(2);
    CellText(theme::kText, call.target);
    ImGui::TableSetColumnIndex(3);
    const StatusLine outcome = DescribeOutcome(call);
    CellText(outcome.color, call.detail.empty() ? outcome.text : outcome.text + ": " + call.detail);
    ImGui::TableSetColumnIndex(4);
    ImGui::Text("%.2f ms", static_cast<double>(call.durationUs) / 1000.0);
}

void DrawCallTable(const HistoryView &view)
{
    constexpr ImGuiTableFlags kFlags = ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders
                                     | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable;
    if (!ImGui::BeginTable("##ddcalls", 5, kFlags))
    {
        return;
    }
    const float em = ImGui::GetFontSize();
    ImGui::TableSetupColumn("received", ImGuiTableColumnFlags_WidthFixed, em * 6.5f);
    ImGui::TableSetupColumn("method",   ImGuiTableColumnFlags_WidthFixed, em * 10);
    ImGui::TableSetupColumn("key / target", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("result",   ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("took",     ImGuiTableColumnFlags_WidthFixed, em * 4.5f);
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableHeadersRow();

    const bool isAtBottom = ImGui::GetScrollY() >= ImGui::GetScrollMaxY();
    ImGuiListClipper clipper;
    clipper.Begin(static_cast<int>(view.calls.size()));
    while (clipper.Step())
    {
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
        {
            DrawCallRow(*view.calls[static_cast<size_t>(i)]);
        }
    }
    if (isAtBottom)
    {
        ImGui::SetScrollHereY(1.0f);
    }
    ImGui::EndTable();
}

}   // namespace

void DrawHistoryTab(app::App &a)
{
    static TabState st;
    DrawHistory &history = a.drawHistory.history;
    history.Refresh(st.view, st.isOwnShown);

    DrawStatus(a, st.view);
    ImGui::Spacing();
    DrawControls(history, st);
    ImGui::Spacing();
    if (st.view.calls.empty())
    {
        DrawEmptyNote(st.view);
        return;
    }
    DrawCallTable(st.view);
}

}
