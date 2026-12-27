#ifndef VMAP_QTSCENEGRAPH_H
#define VMAP_QTSCENEGRAPH_H

#include <SceneGraph/ISceneGraph.h>
#include "PlotChanges.h"
#include "SceneNodeLifetime.h"
#include <atomic>
#include <cstdint>

class QQuickItem;

class QtWindow;
class QtRender;
class CMapImpl;
class CPlot;
class CTool;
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
    void Run() override;

    static void RequestRender(ISceneGraph* scene);
    // Publish after the effective business edges change, under the edge lock.
    static void StructureChanged(const ISceneGraph* scene)
    {
        if(auto* graph = dynamic_cast<const QtSceneGraph*>(scene))
            graph->m_structureRevision.fetch_add(1, std::memory_order_release);
    }
    std::uint64_t StructureRevision() const { return m_structureRevision.load(std::memory_order_acquire); }
    SceneTree::PlotChanges& PlotChanges() { return m_plotChanges; }
    SceneNodeLifetime& NodeLifetime() { return m_nodeLifetime; }

    QtWindow* mainQtWindow() const { return m_mainWindow; }
    QtRender* render() const { return m_render; }
    CMapImpl* mapImpl() const { return m_map; }
    CSceneGroupImpl* userRoot() const { return m_userRoot; }
    bool InitializeGraphics();

private:
    SceneNodeLifetime m_nodeLifetime;
    SceneTree::PlotChanges m_plotChanges;
    mutable std::atomic<std::uint64_t> m_structureRevision{1};
    QtWindow* m_mainWindow{};
    QtRender* m_render{};
    CMapImpl* m_map{};
    CPlot* m_plotImpl{};
    CTool* m_toolImpl{};
    CSceneGroupImpl* m_userRoot{};
    QQuickItem* m_quickItem{};
};

#endif
