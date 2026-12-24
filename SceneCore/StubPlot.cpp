#include "StubPlot.h"
#include "SceneGroupImpl.h"

CStubPlot::CStubPlot(ISceneGraph* scene):
    IPlot(scene)
{
}

ISceneGroup* CStubPlot::CreateSceneGroup(SCENE_GROUP_TYPE)
{
    auto* group = new CSceneGroupImpl(m_pSceneGraph);
    m_groups.push_back(group);
    return group;
}
