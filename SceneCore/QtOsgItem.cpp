#include <Qml/QtOsgItem.h>
#include "QtSceneGraph.h"
#include "QtWindow.h"
#include "SceneGraphManager.h"
#include "SceneCore.h"
#include <QQuickWindow>
#include <QVariant>
#include <SceneGraph/ISceneGraphManager.h>
#include <ISceneCore.h>

QtOsgItem::QtOsgItem(QQuickItem* parent):
    QQuickItem(parent)
{
    setFlag(ItemHasContents, false);
    setAcceptedMouseButtons(Qt::AllButtons);
}

QtOsgItem::~QtOsgItem()
{
    if(m_pSceneGraph)
    {
        if(auto* core = ExistingSceneCore())
        {
            if(auto* manager = core->GetSceneGraphManager())
            {
                manager->DeleteSceneGraph(m_pSceneGraph);
            }
        }
        m_pSceneGraph = nullptr;
    }
}

void QtOsgItem::setType(ItemType type)
{
    m_emType = type;
}

void QtOsgItem::setFrameRate(int nFrameRate)
{
    m_nFrameRate = nFrameRate > 0 ? nFrameRate : 60;
    if(auto* qtScene = dynamic_cast<QtSceneGraph*>(m_pSceneGraph))
    {
        if(auto* qtWindow = qtScene->mainQtWindow()) qtWindow->SetFrameRate(m_nFrameRate);
    }
}

void QtOsgItem::geometryChange(const QRectF& newGeometry, const QRectF& oldGeometry)
{
    QQuickItem::geometryChange(newGeometry, oldGeometry);
    SyncWindow();
}

void QtOsgItem::itemChange(ItemChange change, const ItemChangeData& value)
{
    QQuickItem::itemChange(change, value);
    if(change == ItemSceneChange || change == ItemVisibleHasChanged)
    {
        EnsureScene();
        SyncWindow();
    }
}

void QtOsgItem::EnsureScene()
{
    if(m_pSceneGraph || !window() || property("_vmapSceneReleased").toBool())
    {
        return;
    }
    auto* core = GetSceneCore();
    auto* manager = core ? core->GetSceneGraphManager() : nullptr;
    if(!manager)
    {
        return;
    }
    ISceneGraph::SceneGraphType type = ISceneGraph::SCENEGRAPH_3D;
    if(m_emType == Item_2DMAP)
    {
        type = ISceneGraph::SCENEGRAPH_2D;
    }
    else if(m_emType == Item_User)
    {
        type = ISceneGraph::SCENEGRAPH_USER;
    }
    m_pSceneGraph = manager->CreateSceneGraph(type);
    if(!m_pSceneGraph)
    {
        return;
    }
    m_pSceneGraph->SetQuickItem(this);
    if(auto* owner = dynamic_cast<CSceneGraphManager*>(manager))
    {
        connect(owner, &CSceneGraphManager::SceneGraphRemoved, this, [this](ISceneGraph* scene)
        {
            if(scene == m_pSceneGraph)
            {
                m_pSceneGraph = nullptr;
                // Manager-driven teardown is terminal for this item. Geometry
                // events during window destruction must not create a new core.
                setProperty("_vmapSceneReleased", true);
            }
        });
    }
    if(auto* qtScene = dynamic_cast<QtSceneGraph*>(m_pSceneGraph))
    {
        if(auto* qtWindow = qtScene->mainQtWindow())
        {
            qtWindow->SetFrameRate(m_nFrameRate);
            if(auto* native = qtWindow->ToWindow())
            {
                native->setParent(window());
                native->show();
            }
        }
        m_pSceneGraph->Run();
    }
}

void QtOsgItem::SyncWindow()
{
    EnsureScene();
    auto* qtScene = dynamic_cast<QtSceneGraph*>(m_pSceneGraph);
    if(!qtScene || !qtScene->mainQtWindow() || !window())
    {
        return;
    }
    if(auto* native = qtScene->mainQtWindow()->ToWindow())
    {
        const QPointF scenePos = mapToScene(QPointF(0.0, 0.0));
        native->setGeometry(static_cast<int>(scenePos.x()),
                            static_cast<int>(scenePos.y()),
                            std::max(1, static_cast<int>(width())),
                            std::max(1, static_cast<int>(height())));
        native->setVisible(isVisible());
    }
}
