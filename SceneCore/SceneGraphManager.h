#ifndef VMAP_SCENEGRAPHMANAGER_H
#define VMAP_SCENEGRAPHMANAGER_H

#include <SceneGraph/ISceneGraphManager.h>
#include <QObject>
#include <memory>
#include <vector>

class QtSceneGraph;

class CSceneGraphManager : public QObject, public ISceneGraphManager
{
    Q_OBJECT
public:
    CSceneGraphManager();
    ~CSceneGraphManager() override;
    ISceneGraph* CreateSceneGraph(ISceneGraph::SceneGraphType type) override;
    ISceneGraph* FindSceneGraph(IWindow* window) override;
    ISceneGraph* FindSceneGraph(QQuickItem* item) override;
    bool DeleteSceneGraph(ISceneGraph*& scene) override;

signals:
    void SceneGraphRemoved(ISceneGraph* scene);

private:
    std::vector<std::unique_ptr<QtSceneGraph>> m_scenes;
};

#endif
