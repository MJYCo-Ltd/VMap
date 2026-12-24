#ifndef VMAP_SCENEGRAPHMANAGER_H
#define VMAP_SCENEGRAPHMANAGER_H

#include <SceneGraph/ISceneGraphManager.h>
#include <QObject>
#include <vector>

class QtSceneGraph;

class CSceneGraphManager : public QObject, public ISceneGraphManager
{
    Q_OBJECT
public:
    ISceneGraph* CreateSceneGraph(ISceneGraph::SceneGraphType type) override;
    ISceneGraph* FindSceneGraph(IWindow* window) override;
    ISceneGraph* FindSceneGraph(QQuickItem* item) override;
    bool DeleteSceneGraph(ISceneGraph*& scene) override;

private:
    std::vector<QtSceneGraph*> m_scenes;
};

#endif
