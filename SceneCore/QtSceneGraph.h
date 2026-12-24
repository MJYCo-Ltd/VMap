#ifndef VMAP_QTSCENEGRAPH_H
#define VMAP_QTSCENEGRAPH_H

#include <SceneGraph/ISceneGraph.h>
#include <vsg/nodes/Group.h>
#include <memory>

class QQuickItem;

class QtWindow;
class QtRender;
class CMapImpl;
class CPlot;
class CTool;
class CResourceLod;
class CSceneGroupImpl;

class QtSceneGraph : public ISceneGraph
{
public:
    explicit QtSceneGraph(SceneGraphType type);
    ~QtSceneGraph() override;

    IWindow* GetMainWindow() override;
    IWindow* CreateNewWindow() override;
    bool DeleteWindow(IWindow*& window) override;
    bool ContainWindow(IWindow* window) const override;
    void SetQuickItem(QQuickItem* item) override;
    bool IsQuickItem(QQuickItem* item) const override;
    IMap* GetMap() override;
    ISceneGroup* GetRoot() override;
    ILoadResouce* ResouceLoader() const override;
    IRender* SceneGraphRender() override;
    void Run() override;

    QtWindow* mainQtWindow() const { return m_mainWindow; }
    QtRender* render() const { return m_render; }
    CMapImpl* mapImpl() const { return m_map; }
    CSceneGroupImpl* userRoot() const { return m_userRoot; }
    bool InitializeGraphics();

private:
    QtWindow* m_mainWindow{};
    QtRender* m_render{};
    CMapImpl* m_map{};
    CPlot* m_plotImpl{};
    CTool* m_toolImpl{};
    CResourceLod* m_loader{};
    CSceneGroupImpl* m_userRoot{};
    QQuickItem* m_quickItem{};
    bool m_running{false};
};

#endif
