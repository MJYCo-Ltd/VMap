#pragma once

#include <algorithm>
#include <memory>
#include <mutex>
#include <unordered_set>
#include <vector>

namespace SceneTree
{
// Each renderer owns its inbox. Publications only carry identity keys, never
// business ownership; consumers resolve them against their current topology.
class PlotChanges
{
public:
    class Inbox
    {
        friend class PlotChanges;
        std::mutex m_mutex;
        std::unordered_set<const void*> m_pending;
    public:
        auto Take()
        {
            std::unordered_set<const void*> changes;
            std::lock_guard lock(m_mutex);
            changes.swap(m_pending);
            return changes;
        }
    };

    std::shared_ptr<Inbox> Subscribe()
    {
        auto inbox = std::make_shared<Inbox>();
        std::lock_guard lock(m_mutex);
        std::erase_if(m_inboxes, [](const auto& value) { return value.expired(); });
        m_inboxes.push_back(inbox);
        return inbox;
    }
    void Publish(const void* node)
    {
        std::lock_guard lock(m_mutex);
        std::erase_if(m_inboxes, [node](const auto& value)
        {
            auto inbox = value.lock();
            if(!inbox) return true;
            std::lock_guard pending(inbox->m_mutex);
            inbox->m_pending.insert(node);
            return false;
        });
    }
private:
    std::mutex m_mutex;
    std::vector<std::weak_ptr<Inbox>> m_inboxes;
};
}
