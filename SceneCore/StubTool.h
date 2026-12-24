#ifndef VMAP_STUBTOOL_H
#define VMAP_STUBTOOL_H

#include <Tool/ITool.h>

class CStubTool : public ITool
{
public:
    explicit CStubTool(ISceneGraph* scene);
    void RegisterTool() override {}
    std::vector<std::string> AllTool() const override { return {}; }
    bool SelecteTool(const std::string&) override { return false; }
    void UnSelecteTool() override {}
    const std::string& CurrentTool() override { return m_current; }
    void SubPickMessage(PickMessage*) override {}
    void UnSubPickMessage(PickMessage*) override {}

private:
    std::string m_current;
};

#endif
