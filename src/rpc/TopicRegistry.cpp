#include "TopicRegistry.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace nxtdbg::rpc
{

ListenerId TopicRegistry::Add(std::string_view topic, TopicCallback cb, bool &outIsFirst)
{
    auto listener = std::make_shared<Listener>();
    listener->cb  = std::move(cb);

    std::lock_guard lock(mx_);
    listener->id = ++lastId_;
    auto it      = std::ranges::find(topics_, topic, &Topic::name);
    outIsFirst   = it == topics_.end();
    if (outIsFirst)
    {
        topics_.push_back({});
        it       = std::prev(topics_.end());
        it->name = topic;
    }
    it->listeners.push_back(listener);
    return listener->id;
}

// Taking callMx waits for a call that is already running.
void TopicRegistry::Retire(Listener &listener)
{
    std::lock_guard lock(listener.callMx);
    listener.isRemoved = true;
}

void TopicRegistry::Remove(ListenerId id, std::string &outLastTopic)
{
    outLastTopic.clear();
    std::shared_ptr<Listener> removed;
    {
        std::lock_guard lock(mx_);
        for (auto topic = topics_.begin(); topic != topics_.end(); ++topic)
        {
            const auto it = std::ranges::find_if(topic->listeners,
                [id](const auto &l) { return l->id == id; });
            if (it == topic->listeners.end())
            {
                continue;
            }
            removed = *it;
            topic->listeners.erase(it);
            if (topic->listeners.empty())
            {
                outLastTopic = topic->name;
                topics_.erase(topic);
            }
            break;
        }
    }
    if (removed)
    {
        Retire(*removed);
    }
}

void TopicRegistry::Clear()
{
    std::vector<Topic> removed;
    {
        std::lock_guard lock(mx_);
        removed.swap(topics_);
    }
    for (const Topic &topic : removed)
    {
        for (const auto &listener : topic.listeners)
        {
            Retire(*listener);
        }
    }
}

void TopicRegistry::NoteRequest(std::string_view topic, int64_t requestId)
{
    std::lock_guard lock(mx_);
    const auto it = std::ranges::find(topics_, topic, &Topic::name);
    if (it != topics_.end())
    {
        it->requestId = requestId;
    }
}

void TopicRegistry::NoteReply(int64_t requestId, bool isAccepted)
{
    std::lock_guard lock(mx_);
    const auto it = std::ranges::find(topics_, requestId, &Topic::requestId);
    if (it != topics_.end())
    {
        it->state = isAccepted ? SubscriptionState::Active : SubscriptionState::Refused;
    }
}

SubscriptionState TopicRegistry::StateOf(ListenerId id) const
{
    std::lock_guard lock(mx_);
    for (const Topic &topic : topics_)
    {
        if (std::ranges::any_of(topic.listeners, [id](const auto &l) { return l->id == id; }))
        {
            return topic.state;
        }
    }
    return SubscriptionState::None;
}

bool TopicRegistry::IsEmpty() const
{
    std::lock_guard lock(mx_);
    return topics_.empty();
}

void TopicRegistry::Dispatch(std::string_view topic, const uint8_t *data, uint32_t dataLen)
{
    // Called outside mx_, so a slow callback never holds up the UI thread's
    // StateOf. The copies keep a listener alive that is removed meanwhile.
    std::vector<std::shared_ptr<Listener>> targets;
    {
        std::lock_guard lock(mx_);
        const auto it = std::ranges::find(topics_, topic, &Topic::name);
        if (it == topics_.end())
        {
            return;
        }
        targets = it->listeners;
    }
    for (const auto &listener : targets)
    {
        std::lock_guard lock(listener->callMx);
        if (!listener->isRemoved && listener->cb)
        {
            listener->cb(data, dataLen);
        }
    }
}

}
