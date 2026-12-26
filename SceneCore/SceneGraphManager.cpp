#include "SceneGraphManager.h"
#include "QtSceneGraph.h"
#include "QtWindow.h"
#include <algorithm>

CSceneGraphManager::CSceneGraphManager() = default;

CSceneGraphManager::~CSceneGraphManager()
{
    for(const auto& scene : m_scenes) emit SceneGraphRemoved(scene.get());
    m_scenes.clear();
}

ISceneGraph* CSceneGraphManager::CreateSceneGraph(ISceneGraph::SceneGraphType type)
{
    auto scene = std::make_unique<QtSceneGraph>(type);
    auto* result = scene.get();
    m_scenes.push_back(std::move(scene));
    return result;
}

ISceneGraph* CSceneGraphManager::FindSceneGraph(IWindow* window)
{
    for(const auto& scene : m_scenes)
    {
        if(scene->ContainWindow(window))
        {
            return scene.get();
        }
    }
    return nullptr;
}

ISceneGraph* CSceneGraphManager::FindSceneGraph(QQuickItem* item)
{
    for(const auto& scene : m_scenes)
    {
        if(scene->IsQuickItem(item))
        {
            return scene.get();
        }
    }
    return nullptr;
}

bool CSceneGraphManager::DeleteSceneGraph(ISceneGraph*& scene)
{
    // Compare identities before dereferencing: callers may hold a stale or
    // foreign borrowed pointer, which this manager must never delete.
    auto it = std::find_if(m_scenes.begin(), m_scenes.end(), [scene](const auto& owned)
    {
        return static_cast<ISceneGraph*>(owned.get()) == scene;
    });
    if(it == m_scenes.end())
    {
        return false;
    }
    emit SceneGraphRemoved(scene);
    m_scenes.erase(it);
    scene = nullptr;
    return true;
}
