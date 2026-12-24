#ifndef VMAP_TOOL_H
#define VMAP_TOOL_H

#include <Tool/ITool.h>
#include <Inner/ThreadSafety/ObserverList.h>
#include <mutex>
#include <string>
#include <vector>

class CTool : public ITool
{
public:
    explicit CTool(ISceneGraph* scene);
    ~CTool() override;
    void RegisterTool() override {}
    std::vector<std::string> AllTool() const override;
    bool SelecteTool(const std::string& sToolID) override;
    void UnSelecteTool() override;
    const std::string& CurrentTool() override;
    void SubPickMessage(PickMessage* pSub) override;
    void UnSubPickMessage(PickMessage* pSub) override;
    void HandlePick(int x, int y, unsigned int eventType);

private:
    unsigned int HitNode(int x, int y) const;

    mutable std::mutex m_mutex;
    std::string m_current;
    ObserverList<PickMessage> m_observers;
};

#endif
