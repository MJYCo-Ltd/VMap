#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <ISceneCore.h>
#include "AppGlobal.h"
#include "Qml/QtOsgItem.h"

int main(int argc, char* argv[])
{
    QGuiApplication app(argc, argv);
    if(!CheckPC(argv))
    {
        return -1;
    }
    qmlRegisterType<QAppGlobal>("MyItem", 1, 0, "AppGlobal");
    qmlRegisterType<QtOsgItem>("MyItem", 1, 0, "OsgItem");

    int result = -1;
    {
        QQmlApplicationEngine engine;
        const QUrl url = QUrl::fromLocalFile(QCoreApplication::applicationDirPath() + "/LoadQmlMap.qml");
        QObject::connect(&engine, &QQmlApplicationEngine::objectCreated, &app,
                         [url](QObject* obj, const QUrl& objUrl)
                         {
                             if(!obj && url == objUrl)
                             {
                                 QCoreApplication::exit(-1);
                             }
                         }, Qt::QueuedConnection);
        engine.load(url);
        result = app.exec();
    } // QML items release their scenes while the manager still exists.
    CloseSceneCore();
    return result;
}
