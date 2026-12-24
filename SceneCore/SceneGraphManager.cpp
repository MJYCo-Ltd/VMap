#include "SceneGraphManager.h"
#include "QtSceneGraph.h"
#include "QtWindow.h"
#include <algorithm>

ISceneGraph* CSceneGraphManager::CreateSceneGraph(ISceneGraph::SceneGraphType type)
{
    auto* scene = new QtSceneGraph(type);
    m_scenes.push_back(scene);
    return scene;
}

ISceneGraph* CSceneGraphManager::FindSceneGraph(IWindow* window)
{
    for(auto* scene : m_scenes)
    {
        if(scene->ContainWindow(window))
        {
            return scene;
        }
    }
    return nullptr;
}

ISceneGraph* CSceneGraphManager::FindSceneGraph(QQuickItem* item)
{
    for(auto* scene : m_scenes)
    {
        if(scene->IsQuickItem(item))
        {
            return scene;
        }
    }
    return nullptr;
}

bool CSceneGraphManager::DeleteSceneGraph(ISceneGraph*& scene)
{
    auto* qtScene = dynamic_cast<QtSceneGraph*>(scene);
    if(qtScene == nullptr)
    {
        return false;
    }
    m_scenes.erase(std::remove(m_scenes.begin(), m_scenes.end(), qtScene), m_scenes.end());
    delete qtScene;
    scene = nullptr;
    return true;
}
