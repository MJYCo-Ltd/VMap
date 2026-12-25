#include "QtSceneGraph.h"
#include "QtWindow.h"
#include "QtRender.h"
#include "MapImpl.h"
#include "PlotNodes.h"
#include "Tool.h"
#include "ResourceLod.h"
#include "SceneGroupImpl.h"
#include <ISceneCore.h>

QtSceneGraph::QtSceneGraph(SceneGraphType type):
    ISceneGraph(type)
{
    m_loader = new CResourceLod;
    m_loader->InitPath(GetDataPath());
    m_userRoot = new CSceneGroupImpl(this);
    m_plotImpl = new CPlot(this);
    m_toolImpl = new CTool(this);
    m_pPlot = m_plotImpl;
    m_pTool = m_toolImpl;
    m_mainWindow = new QtWindow(this);
    m_render = new QtRender(this);

    if(type == SCENEGRAPH_3D || type == SCENEGRAPH_2D || type == SCENEGRAPH_USER_EARTH)
    {
        const MapType mapType = (type == SCENEGRAPH_2D) ? MAP_2D : MAP_3D;
        m_map = new CMapImpl(this, this, mapType);
        m_userRoot->AddSceneNode(m_map);
    }
}

QtSceneGraph::~QtSceneGraph()
{
    if(m_render)
    {
        m_render->Stop();
    }
    delete m_render;
    delete m_mainWindow;
    delete m_map;
    Relase();
    delete m_userRoot;
    delete m_loader;
}

IWindow* QtSceneGraph::GetMainWindow()
{
    return m_mainWindow;
}

IWindow* QtSceneGraph::CreateNewWindow()
{
    return m_mainWindow;
}

bool QtSceneGraph::DeleteWindow(IWindow*&)
{
    return false;
}

bool QtSceneGraph::ContainWindow(IWindow* window) const
{
    return window == m_mainWindow;
}

void QtSceneGraph::SetQuickItem(QQuickItem* item)
{
    m_quickItem = item;
    m_bUnderQml = item != nullptr;
}

bool QtSceneGraph::IsQuickItem(QQuickItem* item) const
{
    return item != nullptr && item == m_quickItem;
}

IMap* QtSceneGraph::GetMap()
{
    return m_map;
}

ISceneGroup* QtSceneGraph::GetRoot()
{
    return m_map ? static_cast<ISceneGroup*>(m_map) : static_cast<ISceneGroup*>(m_userRoot);
}

void QtSceneGraph::RequestRender(ISceneGraph* scene)
{
    auto* graph = dynamic_cast<QtSceneGraph*>(scene);
    if(graph && graph->m_render)
    {
        graph->m_render->RequestRender();
    }
}

bool QtSceneGraph::InitializeGraphics()
{
    if(m_mainWindow)
    {
        m_mainWindow->EnsureVsgWindow();
    }
    return m_mainWindow && m_mainWindow->graphicsWindow();
}

void QtSceneGraph::Run()
{
    if(m_mainWindow)
    {
        if(m_bUnderQml)
        {
            m_mainWindow->ToWindow();
        }
        else
        {
            m_mainWindow->ToWidget();
        }
    }
    if(m_render)
    {
        m_render->Start();
    }
    m_running = true;
}
