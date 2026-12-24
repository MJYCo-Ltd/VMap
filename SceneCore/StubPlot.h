#ifndef VMAP_STUBPLOT_H
#define VMAP_STUBPLOT_H

#include <Plot/IPlot.h>
#include <map>
#include <vector>

class CStubPlot : public IPlot
{
public:
    explicit CStubPlot(ISceneGraph* scene);
    void RegisterPlotType() override {}
    ISceneGroup* CreateSceneGroup(SCENE_GROUP_TYPE) override;
    ISceneNode* CreateSceneNode(const std::string&) override { return nullptr; }
    ISceneNode* LoadSceneNode(const std::string&, bool) override { return nullptr; }
    ISceneNode* FindNodeByID(unsigned int) override { return nullptr; }
    void FreeNoUseSceneNode() override {}

private:
    std::vector<ISceneGroup*> m_groups;
};

#endif
