#pragma once

#include <vsg/all.h>
#include <QDebug>
#include <QtGlobal>
#include <algorithm>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <unordered_set>

// One fact source per logical device. Weak observations include resources kept
// alive by GpuFrames without prolonging their lifetime. The fallback measures
// compiled terrain ranges/images and reflection pages, not total GPU use.
class SharedGpuBudget
{
public:
    static std::shared_ptr<SharedGpuBudget> For(vsg::Device* device)
    {
        static std::mutex registryMutex;
        static std::map<vsg::Device*,std::weak_ptr<SharedGpuBudget>> registry;
        std::lock_guard lock(registryMutex);
        std::erase_if(registry,[](const auto& entry) {return entry.second.expired();});
        auto& entry=registry[device];
        if(auto existing=entry.lock()) return existing;
        auto budget=std::shared_ptr<SharedGpuBudget>(new SharedGpuBudget(device));
        entry=budget;
        return budget;
    }

    // The maximum viewer frame is a device-wide monotonic test clock.
    void Tick(uint64_t frame)
    {
        std::lock_guard lock(mutex);
        ++ticks;
        currentFrame=std::max(currentFrame,frame);
        const bool test=testBytes && currentFrame>=firstFrame && currentFrame<lastFrame;
        if(sampled && ticks<sampleTick+30 && test==testActive) return;
        sampled=true;sampleTick=ticks;testActive=test;
        uint64_t managed=0;
        for(auto it=resources.begin();it!=resources.end();)
        {
            if(!it->second.owner.ref_ptr()) it=resources.erase(it);
            else {managed+=it->second.bytes;++it;}
        }
        const uint64_t cap=test?testBytes:fallbackBytes;
        bool next=pressure?managed>cap-cap/4:managed>cap;
        uint64_t heapUsed=0,heapBudget=0;
        if(memoryProperties)
        {
            VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
            VkPhysicalDeviceMemoryProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2};
            properties.pNext=&budget;
            memoryProperties(*device->getPhysicalDevice(),&properties);
            for(uint32_t i=0;i<properties.memoryProperties.memoryHeapCount;++i)
            {
                if(!(properties.memoryProperties.memoryHeaps[i].flags&VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) || !budget.heapBudget[i]) continue;
                heapUsed+=budget.heapUsage[i];heapBudget+=budget.heapBudget[i];
                // Driver usage already includes our allocations: never add the
                // managed estimate to it. Check each heap independently.
                next|=budget.heapUsage[i]>budget.heapBudget[i]*(pressure?80:90)/100;
            }
        }
        if(!logged || next!=pressure || test!=loggedTest)
        {
            qInfo()<<"Scene GPU budget:"<<"device"<<device->deviceID<<"frame"<<currentFrame
                   <<"pressure"<<int(next)<<"managed estimate"<<managed<<"cap"<<cap
                   <<"driver usage"<<heapUsed<<"driver budget"<<heapBudget
                   <<"source"<<(memoryProperties?"VK_EXT_memory_budget + managed cap":"managed estimate / heap quarter")
                   <<"test"<<int(test);
            logged=true;loggedTest=test;
        }
        pressure=next;
    }
    bool Pressured() const {std::lock_guard lock(mutex);return pressure;}
    uint64_t Frame() const {std::lock_guard lock(mutex);return currentFrame;}
    uint64_t Sequence() const {std::lock_guard lock(mutex);return ticks;}
    void Observe(vsg::Object* owner,const void* allocation,uint64_t offset,uint64_t bytes)
    {
        if(!owner || !bytes) return;
        std::lock_guard lock(mutex);
        resources[{reinterpret_cast<uintptr_t>(allocation),offset}]={vsg::observer_ptr<vsg::Object>(owner),bytes};
    }

    // Visit only local terrain and deduplicate compiled ranges/images across
    // current, pending, history and viewers. Uncompiled CPU staging is excluded.
    class TerrainVisitor : public vsg::Visitor
    {
    public:
        explicit TerrainVisitor(SharedGpuBudget& owner):budget(owner) {}
        void apply(vsg::Object& object) override
        {if(seen.insert(&object).second) object.traverse(*this);}
        void apply(vsg::VertexIndexDraw& draw) override
        {
            for(const auto& info:draw.arrays) Buffer(info);
            Buffer(draw.indices);
        }
        void apply(vsg::DescriptorBuffer& descriptor) override
        {for(const auto& info:descriptor.bufferInfoList) Buffer(info);}
        void apply(vsg::DescriptorImage& descriptor) override
        {
            for(const auto& info:descriptor.imageInfoList)
            {
                auto image=info && info->imageView?info->imageView->image:vsg::ref_ptr<vsg::Image>{};
                if(image && seen.insert(image.get()).second && image->getDeviceMemory(budget.device->deviceID))
                    budget.Observe(image.get(),image.get(),UINT64_MAX,image->getMemoryRequirements(budget.device->deviceID).size);
            }
        }
    private:
        void Buffer(const vsg::ref_ptr<vsg::BufferInfo>& info)
        {
            if(info && seen.insert(info.get()).second && info->buffer && info->buffer->getDeviceMemory(budget.device->deviceID))
                budget.Observe(info.get(),info->buffer.get(),info->offset,info->range);
        }
        SharedGpuBudget& budget;
        std::unordered_set<const vsg::Object*> seen;
    };

private:
    explicit SharedGpuBudget(vsg::Device* gpu):device(gpu)
    {
        VkPhysicalDeviceMemoryProperties properties{};
        vkGetPhysicalDeviceMemoryProperties(*gpu->getPhysicalDevice(),&properties);
        uint64_t largest=0;
        for(uint32_t i=0;i<properties.memoryHeapCount;++i)
            if(properties.memoryHeaps[i].flags&VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
                largest=std::max(largest,properties.memoryHeaps[i].size);
        fallbackBytes=largest?largest/4:256ull*1024*1024;
        if(gpu->getPhysicalDevice()->supportsDeviceExtension(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME))
        {
            auto instance=gpu->getInstance();
            if(instance->apiVersion>=VK_API_VERSION_1_1)
                instance->getProcAddr(memoryProperties,"vkGetPhysicalDeviceMemoryProperties2");
            else instance->getProcAddr(memoryProperties,"vkGetPhysicalDeviceMemoryProperties2KHR");
        }
        bool valid=false;
        const auto megabytes=qEnvironmentVariable("VMAP_TEST_GPU_BUDGET_MB").toULongLong(&valid);
        if(valid && megabytes>0 && megabytes<=UINT64_MAX/(1024*1024)) testBytes=megabytes*1024*1024;
        const auto first=qEnvironmentVariable("VMAP_TEST_GPU_BUDGET_FIRST_FRAME").toULongLong(&valid);
        if(valid) firstFrame=first;
        const auto last=qEnvironmentVariable("VMAP_TEST_GPU_BUDGET_LAST_FRAME").toULongLong(&valid);
        if(valid) lastFrame=last;
    }
    struct Resource {vsg::observer_ptr<vsg::Object> owner;uint64_t bytes;};
    vsg::ref_ptr<vsg::Device> device;
    mutable std::mutex mutex;
    std::map<std::pair<uintptr_t,uint64_t>,Resource> resources;
    PFN_vkGetPhysicalDeviceMemoryProperties2 memoryProperties{};
    uint64_t fallbackBytes{},testBytes{},firstFrame{},lastFrame{UINT64_MAX};
    uint64_t currentFrame{},ticks{},sampleTick{};
    bool pressure{},sampled{},testActive{},logged{},loggedTest{};
};
