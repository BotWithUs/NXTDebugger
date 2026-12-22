#include "DrawHistoryFeed.h"

namespace nxtdbg::panels
{

// FILETIME counts 100 ns steps from 1601.
constexpr uint64_t kUnixEpochIn100ns = 116444736000000000ull;

TimeStamp TimeNow()
{
    FILETIME ft{};
    GetSystemTimeAsFileTime(&ft);
    const uint64_t since1601 = (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
    return {GetTickCount64(), (since1601 - kUnixEpochIn100ns) / 10000};
}

FILETIME FileTimeFromUnixMs(uint64_t unixMs)
{
    const uint64_t since1601 = unixMs * 10000 + kUnixEpochIn100ns;
    return {static_cast<DWORD>(since1601), static_cast<DWORD>(since1601 >> 32)};
}

void UpdateDrawHistoryFeed(DrawHistoryFeed &ioFeed, rpc::TapClient &tap, uint32_t pid,
                           bool isPanelOpen)
{
    using rpc::SubscriptionState;

    if (!isPanelOpen || pid != ioFeed.pid)
    {
        tap.Unsubscribe(ioFeed.listener);
        ioFeed.listener = rpc::kNoListener;
    }
    if (pid != ioFeed.pid)
    {
        ioFeed.history.Reset();
        ioFeed.pid = pid;
    }

    const uint64_t wallMs = TimeNow().wallMs;
    ioFeed.state = tap.StateOf(ioFeed.listener);
    if (ioFeed.state == SubscriptionState::None)
    {
        ioFeed.history.NoteListening(0, wallMs);
        if (isPanelOpen && pid != 0)
        {
            ioFeed.listener = tap.Subscribe("rpc.tap",
                [&history = ioFeed.history](const uint8_t *data, uint32_t len)
                {
                    history.OnTap(data, len, TimeNow());
                });
            ioFeed.state = tap.StateOf(ioFeed.listener);
        }
    }
    ioFeed.history.NoteListening(
        (ioFeed.state == SubscriptionState::Active) ? ioFeed.listener : 0, wallMs);
}

void ObserveOwnCalls(DrawHistory &history, rpc::RpcClient &client)
{
    client.SetSendObserver(
        [&history](const char *method, int64_t id, const uint8_t *params, uint32_t paramsLen)
        {
            history.NoteSent(method, id, params, paramsLen, TimeNow().tickMs);
        });
}

}
