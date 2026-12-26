#ifndef INCLUDE_HEADER_SCENERENDER_H
#define INCLUDE_HEADER_SCENERENDER_H

#include <vsg/threading/OperationThreads.h>
#include <vsg/app/Viewer.h>
#include <Inner/ThreadSafety/SafetyUniqueList.h>
#include <cstddef>
#include <memory>
#include <mutex>

class RenderQueue;

struct RenderCall
{
private:
    struct Registration
    {
        explicit Registration(RenderCall* owner):call(owner){}
        std::mutex mutex;
        RenderCall* call;
        unsigned executing{0};
    };

    const std::shared_ptr<Registration> m_registration;
    friend class RenderQueue;

public:
    RenderCall():m_registration(std::make_shared<Registration>(this)){}
    RenderCall(const RenderCall& other):
        m_registration(std::make_shared<Registration>(this)),
        m_bCallOne(other.m_bCallOne){}
    RenderCall& operator=(const RenderCall& other)
    {
        m_bCallOne = other.m_bCallOne;
        return *this;
    }
    virtual ~RenderCall() { Retire(); }

    bool m_bCallOne{true};

    bool Retire()
    {
        std::lock_guard<std::mutex> lock(m_registration->mutex);
        m_registration->call = nullptr;
        return m_registration->executing == 0;
    }

    virtual void FrameCall(){}
};

class RenderQueue
{
public:
    void Add(RenderCall* call)
    {
        if(call == nullptr)
        {
            return;
        }
        const auto registration = call->m_registration;
        std::lock_guard<std::mutex> lock(m_mutex);
        std::lock_guard<std::mutex> registered(registration->mutex);
        if(!m_closed && registration->call != nullptr)
        {
            m_pending.Add(registration);
        }
    }

    std::size_t Dispatch()
    {
        std::list<std::shared_ptr<RenderCall::Registration>> batch;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if(m_closed || m_dispatching)
            {
                return 0;
            }
            m_pending.TakeAll(batch);
            m_dispatching = true;
        }

        struct DispatchScope
        {
            explicit DispatchScope(RenderQueue& owner):queue(owner){}
            ~DispatchScope()
            {
                std::lock_guard<std::mutex> lock(queue.m_mutex);
                queue.m_dispatching = false;
            }
            RenderQueue& queue;
        } dispatchScope(*this);

        std::size_t executions = 0;
        for(const auto& registration : batch)
        {
            RenderCall* call;
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                std::lock_guard<std::mutex> registered(registration->mutex);
                if(m_closed || registration->call == nullptr)
                {
                    continue;
                }
                call = registration->call;
                ++registration->executing;
            }

            struct ExecutionScope
            {
                explicit ExecutionScope(
                    const std::shared_ptr<RenderCall::Registration>& value):
                    registration(value){}
                ~ExecutionScope()
                {
                    std::lock_guard<std::mutex> lock(registration->mutex);
                    --registration->executing;
                }
                std::shared_ptr<RenderCall::Registration> registration;
            } executionScope(registration);

            ++executions;
            call->FrameCall();
            if(!call->m_bCallOne)
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                std::lock_guard<std::mutex> registered(registration->mutex);
                if(!m_closed && registration->call != nullptr)
                {
                    m_pending.Add(registration);
                }
            }
        }
        return executions;
    }

    void Close()
    {
        std::list<std::shared_ptr<RenderCall::Registration>> discarded;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_closed = true;
            m_pending.TakeAll(discarded);
        }
    }

    // Called only after the previous render worker has joined. Pending calls
    // from the stopped generation were discarded by Close().
    void Open()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_closed = false;
    }

    bool Empty() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        std::vector<std::shared_ptr<RenderCall::Registration>> pending;
        m_pending.Get(pending);
        for(const auto& registration : pending)
        {
            std::lock_guard<std::mutex> registered(registration->mutex);
            if(registration->call != nullptr)
            {
                return false;
            }
        }
        return true;
    }

    bool Contains(const RenderCall* call) const
    {
        if(call == nullptr)
        {
            return false;
        }
        const auto target = call->m_registration;
        std::lock_guard<std::mutex> lock(m_mutex);
        std::vector<std::shared_ptr<RenderCall::Registration>> pending;
        m_pending.Get(pending);
        for(const auto& registration : pending)
        {
            if(registration == target)
            {
                std::lock_guard<std::mutex> registered(registration->mutex);
                return registration->call != nullptr;
            }
        }
        return false;
    }

private:
    mutable std::mutex m_mutex;
    CSafetyUniqueList<std::shared_ptr<RenderCall::Registration>> m_pending;
    bool m_closed{false};
    bool m_dispatching{false};
};

class IRender
{
public:
    virtual void AddUpdateOperation(vsg::ref_ptr<vsg::Operation> pUpdate)=0;
    virtual void ResetupThread()=0;
    virtual void SubMessage(RenderCall*)=0;
    virtual void UpdateRender()=0;
    virtual void RequestRender() {}
protected:
    virtual ~IRender(){}
};

#endif
