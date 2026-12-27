#pragma once

#include <Inner/IOsgSceneNode.h>
#include <memory>
#include <mutex>
#include <vector>

// A render callback may request collection itself. Never wait for a reader:
// transfer retired ownership until the last already-started frame leaves.
class SceneNodeLifetime
{
public:
    using Owners = std::vector<std::unique_ptr<IOsgSceneNode>>;
    class Frame
    {
    public:
        explicit Frame(SceneNodeLifetime& owner): m_owner(owner)
        {
            std::lock_guard lock(m_owner.m_mutex);
            ++m_owner.m_readers;
        }
        Frame(const Frame&) = delete;
        Frame& operator=(const Frame&) = delete;
        ~Frame()
        {
            Owners released;
            {
                std::lock_guard lock(m_owner.m_mutex);
                if(--m_owner.m_readers == 0) released.swap(m_owner.m_retired);
            }
        }
    private:
        SceneNodeLifetime& m_owner;
    };

    void Retire(Owners owners)
    {
        std::lock_guard lock(m_mutex);
        if(m_readers)
            for(auto& owner : owners) m_retired.push_back(std::move(owner));
    }

private:
    std::mutex m_mutex;
    unsigned m_readers{};
    Owners m_retired;
};
