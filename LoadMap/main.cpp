#include <QApplication>
#include <QDebug>
#include <ISceneCore.h>
#include <SceneGraph/ISceneGraph.h>
#include <SceneGraph/IWindow.h>
#include "mainwindow.h"

int main(int argc, char* argv[])
{
    if(!CheckPC(argv))
    {
        return -1;
    }

    QApplication app(argc, argv);
    MainWindow window;
    window.show();

    auto* scene = GetSceneCore()->GetSceneGraphManager()->CreateSceneGraph(ISceneGraph::SCENEGRAPH_3D);
    if(!scene)
    {
        qCritical() << "场景初始化失败";
        CloseSceneCore();
        return -1;
    }

    window.SetSecenGraph(scene);
    if(QWidget* widget = scene->GetMainWindow()->ToWidget())
    {
        window.setCentralWidget(widget);
    }
    scene->Run();

    const int result = app.exec();
    window.SetSecenGraph(nullptr);
    CloseSceneCore();
    return result;
}
