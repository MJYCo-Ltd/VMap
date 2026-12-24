#include "AppGlobal.h"
#include "PlotMap.h"
#include <ISceneCore.h>
#include <Qml/QtOsgItem.h>
#include <QQuickItem>
#include <SceneGraph/ISceneGraphManager.h>

QAppGlobal::QAppGlobal(QObject* parent):
    QObject(parent)
{
    m_pPlotMap = new CPlotMap;
}

QAppGlobal::~QAppGlobal()
{
    delete m_pPlotMap;
}

void QAppGlobal::setOsgItem(QQuickItem* item)
{
    m_pOsgItem = item;
    plotALine();
}

void QAppGlobal::plotALine()
{
    auto* item = m_pOsgItem.data();
    auto* core = item ? GetSceneCore() : nullptr;
    auto* manager = core ? core->GetSceneGraphManager() : nullptr;
    ISceneGraph* scene = manager ? manager->FindSceneGraph(item) : nullptr;
    if(!scene)
    {
        if(auto* osgItem = qobject_cast<QtOsgItem*>(item))
        {
            scene = osgItem->sceneGraph();
        }
    }
    m_pPlotMap->SetSceneGraph(scene);
}

void QAppGlobal::clearPlot()
{
    m_pPlotMap->ClearLayer();
}
