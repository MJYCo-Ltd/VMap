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

    QQmlApplicationEngine engine;
    const QUrl url = QUrl::fromLocalFile(QStringLiteral("LoadQmlMap.qml"));
    QObject::connect(&engine, &QQmlApplicationEngine::objectCreated, &app,
                     [url](QObject* obj, const QUrl& objUrl)
                     {
                         if(!obj && url == objUrl)
                         {
                             QCoreApplication::exit(-1);
                         }
                     }, Qt::QueuedConnection);
    engine.load(QUrl::fromLocalFile(QCoreApplication::applicationDirPath() + "/LoadQmlMap.qml"));
    return app.exec();
}
