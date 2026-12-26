#ifndef VMAP_TERRAIN_SHADER_PREPARE_H
#define VMAP_TERRAIN_SHADER_PREPARE_H
#include <vsg/core/compare.h>
#include <vsg/state/GraphicsPipeline.h>
#include <vsg/state/ShaderCompileSettings.h>
#include <vsg/state/ShaderStage.h>
#include <vsg/utils/ShaderCompiler.h>
#include <algorithm>
#include <chrono>
#include <deque>
#include <future>
#include <memory>
#include <mutex>

namespace MapRendererDetail
{
// CPU-only copies of Builder's actual final variant, including its defines.
// Warm never accesses the original SPIR-V; Prepare writes it only on the
// renderer thread before VSG compiles any Vulkan objects for that variant.
class TerrainShaderPrepare
{
    struct Job
    {
        vsg::ShaderStages copies;
        std::shared_future<bool> work;
        double milliseconds{};
    };
    struct Cache
    {
        std::mutex mutex;
        std::shared_ptr<std::mutex> compilerGate=std::make_shared<std::mutex>();
        std::deque<std::shared_ptr<Job>> jobs;
    };
    static Cache& cache() {static Cache value;return value;}
    static bool complete(const Job& job)
    {return job.work.wait_for(std::chrono::seconds(0))==std::future_status::ready;}
    static std::shared_ptr<Job> request(const vsg::ShaderStages& stages)
    {
        auto& storage=cache();
        std::lock_guard<std::mutex> lock(storage.mutex);
        for(const auto& job:storage.jobs)
        {
            if(job->copies.size()!=stages.size()) continue;
            bool same=true;
            for(size_t i=0;i<stages.size();++i)
            {
                const auto& a=stages[i];const auto& b=job->copies[i];
                if(a->stage!=b->stage || a->entryPointName!=b->entryPointName || bool(a->module)!=bool(b->module)
                    || (a->module && (a->module->source!=b->module->source
                        || vsg::compare_pointer(a->module->hints,b->module->hints)!=0))) {same=false;break;}
            }
            if(same) return job;
        }
        // Completed CPU variants can be evicted without retaining any Vulkan
        // resources or waiting for active work. Normal terrain uses two variants.
        if(storage.jobs.size()>=8)
        {
            const auto old=std::find_if(storage.jobs.begin(),storage.jobs.end(),[](const auto& job){return complete(*job);});
            if(old==storage.jobs.end()) return {};
            storage.jobs.erase(old);
        }
        auto job=std::make_shared<Job>();
        for(const auto& stage:stages)
        {
            vsg::ref_ptr<vsg::ShaderModule> module;
            if(stage->module)
            {
                auto hints=stage->module->hints?vsg::ShaderCompileSettings::create(*stage->module->hints):vsg::ref_ptr<vsg::ShaderCompileSettings>();
                module=vsg::ShaderModule::create(stage->module->source,hints);
            }
            job->copies.push_back(vsg::ShaderStage::create(stage->stage,stage->entryPointName,module));
        }
        // The cache owns this private job until its future is complete. The
        // short task never accesses cache/static/renderer state or Vulkan.
        try {job->work=std::async(std::launch::async,[target=job.get(),gate=storage.compilerGate]
        {
            std::lock_guard<std::mutex> compilerLock(*gate);
            const auto start=std::chrono::steady_clock::now();
            bool success=false;
            try
            {
                auto compiler=vsg::ShaderCompiler::create();
                success=compiler->supported() && compiler->compile(target->copies);
                for(const auto& stage:target->copies)
                    if(stage->module && !stage->module->source.empty() && stage->module->code.empty()) success=false;
            }
            catch(...) {success=false;} // Preserve VSG's original compilation fallback.
            target->milliseconds=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
            return success;
        }).share();}
        catch(...)
        {
            std::promise<bool> failed;failed.set_value(false);job->work=failed.get_future().share();
        }
        storage.jobs.push_back(job);
        return job;
    }
public:
    struct Result {bool ready{true},fallback{};double milliseconds{};};
    static void Warm(const vsg::ShaderStages& stages)
    {
        try
        {
            for(;;)
            {
                if(auto job=request(stages)) {job->work.wait();return;}
                std::shared_future<bool> pending;
                {auto& storage=cache();std::lock_guard<std::mutex> lock(storage.mutex);if(!storage.jobs.empty()) pending=storage.jobs.front()->work;}
                if(!pending.valid()) return;
                pending.wait();
            }
        }
        catch(...) {} // Warming failure leaves the native load/compile path intact.
    }
    static Result Prepare(const vsg::ShaderStages& stages)
    {
        const auto job=request(stages);
        auto& storage=cache();std::lock_guard<std::mutex> lock(storage.mutex);
        bool required=false;
        for(const auto& stage:stages)
            if(stage->module && stage->module->code.empty() && !stage->module->source.empty()) required=true;
        if(!required) return {};
        if(!job || !complete(*job)) return {false,false,0.0};
        const bool success=job->work.get();
        if(success)
            for(size_t i=0;i<stages.size();++i)
                if(stages[i]->module && stages[i]->module->code.empty()) stages[i]->module->code=job->copies[i]->module->code;
        return {true,!success,job->milliseconds};
    }
    // Normal RenderLoop teardown calls this while SceneCore is still loaded.
    // Other windows may continue warming/preparing; their cached results stay.
    static void Drain()
    {
        std::deque<std::shared_ptr<Job>> jobs;
        {auto& storage=cache();std::lock_guard<std::mutex> lock(storage.mutex);jobs=storage.jobs;}
        for(const auto& job:jobs) job->work.wait();
    }
};
}
#endif
